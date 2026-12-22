"""Single-owner PCM file and durable receive bitmap for V3 group commit."""
from __future__ import annotations

import json
import os
import queue
import re
import threading
import time
import zlib
from pathlib import Path

from .audio_wav import AudioChunkError


class GroupCapture:
    def __init__(self, directory: Path, total: int, size: int, stride: int):
        directory.mkdir(parents=True, exist_ok=True)
        self.directory = directory
        self.path = directory / 'capture.pcm'
        self.meta = directory / 'received.json'
        self.total, self.size, self.stride = total, size, stride
        self.durable = {}
        self.pending = {}
        self.started = None
        if self.meta.exists():
            obj = json.loads(self.meta.read_text(encoding='utf-8'))
            if (obj['total'], obj['size'], obj['stride']) != (total, size, stride):
                raise AudioChunkError('group capture geometry conflict')
            self.durable = {int(k): v for k, v in obj['received'].items()}
            bits = bytes.fromhex(obj['bitmap'])
            if len(bits) != (total + 7) // 8 or any(
                    bool(bits[i // 8] & (1 << (i % 8))) != (i in self.durable) for i in range(total)):
                raise AudioChunkError('durable bitmap/CRC index mismatch')
            if not self.path.exists() or self.path.stat().st_size != size:
                raise AudioChunkError('durable PCM file missing or truncated')
        # Uncommitted bytes left by a crash have no receive bits and will be overwritten.
        if not self.path.exists():
            with self.path.open('wb') as stream:
                stream.truncate(size)
        self.stream = self.path.open('r+b')
        try:
            for seq, info in self.durable.items():
                if not 0 <= seq < total or info[0] != self.length(seq):
                    raise AudioChunkError('invalid durable receive bitmap')
                self.stream.seek(seq * stride)
                if zlib.crc32(self.stream.read(info[0])) & 0xffffffff != info[1]:
                    raise AudioChunkError('durable PCM CRC mismatch')
        except Exception:
            self.stream.close()
            raise

    def length(self, seq):
        return min(self.stride, self.size - seq * self.stride)

    def stage(self, seq, data, committed):
        if not 0 <= seq < self.total or len(data) != self.length(seq):
            raise AudioChunkError('invalid group PCM offset or length')
        info = [len(data), zlib.crc32(data) & 0xffffffff]
        old = self.durable.get(seq) or (self.pending[seq][0] if seq in self.pending else None)
        if old is not None:
            self.stream.seek(seq * self.stride)
            if old != info or self.stream.read(len(data)) != data:
                raise AudioChunkError(f'conflicting duplicate chunk {seq}')
            if seq in self.durable:
                committed(time.perf_counter())
            else:
                self.pending[seq][1].append(committed)
            return
        self.stream.seek(seq * self.stride)
        self.stream.write(data)
        self.pending[seq] = (info, [committed])
        if self.started is None:
            self.started = time.monotonic()

    def flush(self):
        if not self.pending:
            return
        self.stream.flush()
        os.fsync(self.stream.fileno())
        received = dict(self.durable)
        received.update({seq: value[0] for seq, value in self.pending.items()})
        bitmap = bytearray((self.total + 7) // 8)
        for seq in received:
            bitmap[seq // 8] |= 1 << (seq % 8)
        temporary = self.meta.with_suffix('.tmp')
        with temporary.open('w', encoding='utf-8', newline='\n') as stream:
            json.dump({'total': self.total, 'size': self.size, 'stride': self.stride,
                       'bitmap': bitmap.hex(), 'received': received}, stream, separators=(',', ':'))
            stream.flush()
            os.fsync(stream.fileno())
        os.replace(temporary, self.meta)
        # POSIX requires syncing the directory entry as well. Windows has no portable dir fsync.
        if os.name != 'nt':
            fd = os.open(self.directory, os.O_RDONLY)
            try:
                os.fsync(fd)
            finally:
                os.close(fd)
        persisted = time.perf_counter()
        pending, self.pending = self.pending, {}
        self.durable = received
        self.started = None
        for _, callbacks in pending.values():
            for callback in callbacks:
                callback(persisted)

    def export(self, chunk_dir):
        self.flush()
        missing = next((i for i in range(self.total) if i not in self.durable), None)
        if missing is not None:
            return missing
        chunk_dir.mkdir(parents=True, exist_ok=True)
        for seq in range(self.total):
            self.stream.seek(seq * self.stride)
            (chunk_dir / f'{seq:06d}.pcm').write_bytes(self.stream.read(self.length(seq)))
        return None

    def close(self):
        self.stream.close()


class AudioWriter:
    """One writer thread, bounded ingress, time/count based durability batches."""
    def __init__(self, service):
        self.service = service
        self.captures = {}
        self.jobs = queue.Queue(maxsize=2048)
        self.thread = None
        self.lock = threading.Lock()
        self.stopping = False

    def submit(self, callback, *args):
        with self.lock:
            if self.stopping:
                raise RuntimeError('audio writer is stopping')
            if self.thread is None:
                self.thread = threading.Thread(target=self._run, name='audio-writer', daemon=True)
                self.thread.start()
            self.jobs.put_nowait((callback, args))

    def capture(self, device, capture, total, size, seq, data):
        if not re.fullmatch(r'[A-Za-z0-9_-]+', device) or not capture.isdecimal():
            raise AudioChunkError('invalid audio capture path key')
        key = (device, capture)
        stride = len(data) if seq < total - 1 or total == 1 else (size - len(data)) // (total - 1)
        if stride <= 0 or (total - 1) * stride >= size or total * stride < size:
            raise AudioChunkError('invalid group capture geometry')
        existing = self.captures.get(key)
        if existing is None:
            directory = self.service.settings.audio_dir / f'{device}_{capture}_group'
            existing = GroupCapture(directory, total, size, stride)
            self.captures[key] = existing
        elif (existing.total, existing.size, existing.stride) != (total, size, stride):
            raise AudioChunkError('group capture geometry conflict')
        return existing

    def flush_due(self, force=False, idle=False):
        for key, capture in list(self.captures.items()):
            if not capture.directory.exists():
                # History cleanup has removed this capture under the same HistoryGate lock.
                capture.close()
                del self.captures[key]
                continue
            # 稀疏串行上行无需等待凑批；已有积压仍按包数或最老包期限提交。
            idle_commit = idle and self.service.settings.audio_group_flush_on_idle
            if capture.pending and (force or idle_commit or len(capture.pending) >= self.service.settings.audio_group_packets or
                    time.monotonic() - capture.started >= self.service.settings.audio_group_delay_ms / 1000):
                try:
                    capture.flush()
                except Exception:
                    self.service._log.exception('audio group commit failed device=%s capture=%s', *key)
                    self.service.state.last_error = 'audio group commit failed; packet ACK withheld'
                    self.service.database.update_audio_capture_status(key[1], status='FAILED',
                        error_message='音频落盘失败，未确认的分包需重传')
                    self.service._audio_metrics.finish(key, 'FAILED')
                    capture.close()
                    del self.captures[key]

    def _run(self):
        while True:
            delay = self.service.settings.audio_group_delay_ms / 1000
            deadlines = [g.started + delay for g in self.captures.values() if g.started is not None]
            timeout = max(.001, min(delay, min(deadlines) - time.monotonic())) if deadlines else delay
            try:
                job = self.jobs.get(timeout=timeout)
            except queue.Empty:
                job = None
            try:
                with self.service.database.history_gate.lock:
                    if job is not None:
                        callback, args = job
                        callback(*args)
                    self.flush_due(idle=self.jobs.empty())
            except Exception:
                self.service._log.exception('audio writer job failed')
            finally:
                if job is not None:
                    self.jobs.task_done()
            if self.stopping and self.jobs.empty():
                with self.service.database.history_gate.lock:
                    self.flush_due(force=True)
                    for capture in self.captures.values():
                        capture.close()
                    self.captures.clear()
                return

    def close(self):
        with self.lock:
            self.stopping = True
            thread = self.thread
            if thread is not None:
                try:
                    self.jobs.put_nowait((lambda: None, ()))
                except queue.Full:
                    pass
        if thread is not None:
            thread.join()
