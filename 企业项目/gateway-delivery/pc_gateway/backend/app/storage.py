"""Explicit, authenticated server history maintenance. No firmware or device writes."""
from __future__ import annotations

import hashlib
import csv
import json
import logging
import os
import re
import threading
import time
import uuid
import wave
import zlib
from pathlib import Path

from .database import utc_now
from .v3_protocol import (
    ALARM, AUDIO_CHUNK, AUDIO_END, CAN_DATA, HISTORY_DATA, VIBRATION_CHUNK, VIBRATION_END,
    VIBRATION_END_STRUCT, V3ProtocolError, decode_alarm, decode_audio_chunk, decode_audio_end,
    decode_history_data, decode_vibration_chunk, decode_vibration_end,
    encode_alarm, encode_history_data, encode_vibration_chunk,
)

HISTORY_COMMANDS = (VIBRATION_CHUNK, VIBRATION_END, HISTORY_DATA, ALARM, CAN_DATA)
COMMAND_SQL = ','.join(str(value) for value in HISTORY_COMMANDS)
log = logging.getLogger("gateway.storage")


class StorageConflict(RuntimeError):
    pass


def cleared_receipt_ack(db, device_id, frame):
    decoders = {AUDIO_CHUNK: decode_audio_chunk, AUDIO_END: decode_audio_end,
                VIBRATION_CHUNK: decode_vibration_chunk, VIBRATION_END: decode_vibration_end,
                HISTORY_DATA: decode_history_data, ALARM: decode_alarm}
    if frame.command not in decoders:
        return None
    values = decoders[frame.command](frame.payload)
    object_id = values.get("capture_id", values.get("record_id", values.get("alarm_id")))
    packet_seq = int(values.get("packet_seq", 0))
    command = AUDIO_END if frame.command == AUDIO_CHUNK else frame.command
    with db.connect() as conn:
        receipt = conn.execute(
            "SELECT * FROM cleared_transfer_receipts WHERE device_id=? AND command=? AND object_id=? AND packet_seq=?",
            (device_id, command, str(object_id), 0 if frame.command == AUDIO_CHUNK else packet_seq),
        ).fetchone()
    if receipt is None:
        return None
    if command == AUDIO_END:
        meta = json.loads(receipt["metadata_json"])
        if frame.command == AUDIO_END:
            if (int(values["pcm_bytes"]) != meta["pcm_bytes"] or
                    int(values["total_samples"]) * 2 != meta["pcm_bytes"] or
                    int(values['total_packets']) not in {len(item['hashes']) for item in meta.get('chunks', [])} or
                    int(values['pcm_crc32']) != meta.get('pcm_crc32')):
                raise V3ProtocolError("conflicting cleared audio receipt")
        else:
            matched = False
            for geometry in meta.get('chunks', []):
                hashes = geometry['hashes']
                if (int(values['total_packets']) == len(hashes) and 0 <= packet_seq < len(hashes) and
                        values['sample_rate_hz'] == meta['sample_rate_hz'] and values['sample_format'] == 1 and
                        values['channels'] == 1 and hashlib.sha256(values['pcm_be']).hexdigest() == hashes[packet_seq]):
                    matched = True
                    break
            if not matched:
                raise V3ProtocolError('conflicting cleared audio chunk')
    elif hashlib.sha256(frame.payload).hexdigest() != receipt["digest"]:
        if frame.command != VIBRATION_END:
            raise V3ProtocolError("conflicting cleared history receipt")
        # Older receipts were computed with the packet and sample counts swapped.
        legacy_payload = VIBRATION_END_STRUCT.pack(
            values["capture_id"], values["total_samples"], values["total_packets"],
            values["data_bytes"], values["data_crc32"],
        )
        if hashlib.sha256(legacy_payload).hexdigest() != receipt["digest"]:
            raise V3ProtocolError("conflicting cleared history receipt")
    is_chunk = frame.command in {AUDIO_CHUNK, VIBRATION_CHUNK}
    return {"object_id": int(object_id), "packet_seq": packet_seq if is_chunk else int(values.get("total_packets", 0)),
            "ack_type": 1 if is_chunk else 0}


class HistoryStorage:
    def __init__(self, settings, database, active_check=None):
        self.settings = settings
        self.db = database
        self.active_check = active_check or (lambda: False)
        self._mutex = threading.Lock()

    def _paths(self):
        data = self.settings.data_dir.absolute()
        audio = self.settings.audio_dir.absolute()
        if audio != data / 'audio' or data == self.settings.project_root.absolute():
            raise ValueError("历史目录配置不安全，audio_dir 必须为 data_dir/audio")
        project = self.settings.project_root.resolve()
        if data.resolve().is_relative_to(project) and data.resolve() != project / 'pc_gateway' / 'data':
            raise ValueError('项目内历史数据只能位于 pc_gateway/data，禁止清理源码目录')
        for path in (data, audio, *audio.parents):
            if path.is_symlink() or getattr(path, 'is_junction', lambda: False)():
                raise ValueError(f"历史路径禁止符号链接或目录联接: {path}")
        root = audio.resolve()
        for protected in (self.db.path.resolve(), self.settings.database_path.resolve(), self.settings.firmware_dir.resolve(),
                          self.settings.project_root.resolve()):
            if protected == root or root in protected.parents:
                raise ValueError("历史目录与受保护数据重叠")
        return root

    @staticmethod
    def _check(path, root):
        if not path.is_relative_to(root) or path == root:
            raise ValueError("历史文件越界")
        for part in (path, *path.parents):
            if part == root.parent:
                break
            if part.is_symlink() or getattr(part, 'is_junction', lambda: False)():
                raise ValueError(f"历史文件禁止链接: {part}")
        if not path.resolve().is_relative_to(root):
            raise ValueError("历史文件解析路径越界")

    def _entries(self, root):
        if not root.exists():
            return []
        result = []
        for path in root.iterdir():
            if path.name == '.history-trash':
                continue
            self._check(path, root)
            if path.is_dir() and re.fullmatch(r'[A-Za-z0-9_-]+_chunks', path.name):
                children = list(path.iterdir())
                if any(not re.fullmatch(r'\d+\.(pcm|tmp)', child.name) for child in children):
                    raise ValueError(f"音频目录存在非采集文件: {path.name}")
                for child in children:
                    self._check(child, root)
                    if not child.is_file():
                        raise ValueError("音频分包路径不是普通文件")
            elif path.is_file() and re.fullmatch(r'\.?[A-Za-z0-9_-]+\.(wav|pcm)(\.tmp)?', path.name):
                children = [path]
            elif path.is_file() and re.fullmatch(r'[A-Za-z0-9_-]+_rms\.csv', path.name):
                with path.open(encoding='utf-8-sig', newline='') as source:
                    header = next(csv.reader(source), [])
                if not {'server_ts', 'device_uptime_ms', 'audio_rms_dbfs'}.issubset(header):
                    raise ValueError('RMS CSV 不符合历史采集格式')
                children = [path]
            else:
                raise ValueError(f"拒绝清理未知历史文件: {path.name}")
            result.append((path, children))
        return result

    def stats(self):
        root = self._paths()
        entries = self._entries(root)
        files = [file for _, children in entries for file in children]
        trash = root / '.history-trash'
        if trash.exists():
            self._check(trash, root)
            for directory, dirs, names in os.walk(trash, followlinks=False):
                for name in dirs + names:
                    self._check(Path(directory) / name, root)
                files.extend(Path(directory) / name for name in names)
        audio_bytes = sum(file.stat().st_size for file in files)
        db_bytes = sum(path.stat().st_size for path in [self.db.path, Path(str(self.db.path) + '-wal'),
                                                      Path(str(self.db.path) + '-shm')] if path.exists())
        with self.db.connect() as conn:
            counts = {name: conn.execute(f'SELECT COUNT(*) FROM {name}').fetchone()[0]
                      for name in ('telemetry', 'audio_captures')}
            counts['v3_records'] = conn.execute(f'SELECT COUNT(*) FROM v3_records WHERE command IN ({COMMAND_SQL})').fetchone()[0]
            page_size = conn.execute('PRAGMA page_size').fetchone()[0]
            free_pages = conn.execute('PRAGMA freelist_count').fetchone()[0]
        return {"used_bytes": db_bytes + audio_bytes, "database_bytes": db_bytes,
                "audio_bytes": audio_bytes, "audio_files": sum(file.suffix != '.csv' for file in files),
                "history_files": len(files), "records": counts,
                "reference_bytes": max(1, self.settings.history_reference_bytes),
                "sqlite_free_page_bytes": free_pages * page_size,
                "includes_shared_database": True, "reclaimable_bytes": None,
                "admin_enabled": len(self.settings.history_admin_token) >= 6,
                "clearing": self._mutex.locked(), "queued_messages": self.db.history_gate.pending}

    def _restore_or_purge(self, root, progress=None):
        with self.db.connect() as conn:
            jobs = conn.execute("SELECT * FROM storage_cleanup_jobs WHERE state IN ('PREPARED','COMMITTED')").fetchall()
        released = count = 0
        for job in jobs:
            if not re.fullmatch(r'[a-f0-9]{32}', job['id']):
                raise ValueError('非法清理任务编号')
            directory = root / '.history-trash' / job['id']
            self._check(directory, root)
            for name in json.loads(job['manifest']):
                if Path(name).name != name or name in {'.', '..'}:
                    raise ValueError('非法清理清单')
                source, target = directory / name, root / name
                self._check(source, root)
                self._check(target, root)
                if not source.exists():
                    continue
                if job['state'] == 'PREPARED':
                    if target.exists():
                        raise RuntimeError(f'恢复目标已存在，保留隔离数据: {name}')
                    source.rename(target)
                else:
                    children = list(source.iterdir()) if source.is_dir() else [source]
                    for file in children:
                        self._check(file, root)
                        if not file.is_file():
                            raise ValueError('隔离区包含非普通文件')
                        size = file.stat().st_size
                        file.unlink()
                        released += size
                        count += 1
                        if progress is not None:
                            progress['deleted_history_files'] += 1
                            progress['deleted_audio_files' if file.suffix != '.csv' else 'deleted_other_files'] += 1
                            progress['released_file_bytes'] += size
                    if source.is_dir():
                        source.rmdir()
            if directory.exists():
                directory.rmdir()
            with self.db.connect() as conn:
                conn.execute("UPDATE storage_cleanup_jobs SET state=? WHERE id=?",
                             ('RESTORED' if job['state'] == 'PREPARED' else 'PURGED', job['id']))
        return count, released

    def recover(self):
        # Startup runs before MQTT, so uncommitted moves cannot race a new upload.
        with self.db.history_gate.lock:
            try:
                return self._restore_or_purge(self._paths())
            except Exception:
                with self.db.connect() as conn:
                    uncommitted = conn.execute("SELECT 1 FROM storage_cleanup_jobs WHERE state='PREPARED'").fetchone()
                if uncommitted:
                    raise
                # A sharing violation on committed trash must not prevent normal ingestion.
                log.exception('Committed history trash remains; retry an authenticated cleanup later')
                return 0, 0

    def _guard_active(self, conn):
        if conn.execute("SELECT 1 FROM audio_captures WHERE status NOT IN ('READY','FAILED','CANCELLED') LIMIT 1").fetchone():
            raise StorageConflict('有正在采集或上传的音频，请完成后再清理')
        if conn.execute("SELECT 1 FROM ota_jobs WHERE phase NOT IN ('SUCCESS','FAILED','CANCELLED') LIMIT 1").fetchone():
            raise StorageConflict('OTA 任务未结束，请完成或取消后再清理')
        if conn.execute('''SELECT 1 FROM v3_records c WHERE c.command=? AND NOT EXISTS
                (SELECT 1 FROM v3_records e WHERE e.command=? AND e.device_id=c.device_id AND e.object_id=c.object_id) LIMIT 1''',
                        (VIBRATION_CHUNK, VIBRATION_END)).fetchone() or self.active_check():
            raise StorageConflict('振动采集任务未完成，请完成后再清理')

    @staticmethod
    def _receipts(conn):
        for row in conn.execute(f'SELECT * FROM v3_records WHERE command IN ({COMMAND_SQL})'):
            meta = json.loads(row['metadata_json'])
            command, object_id = row['command'], row['object_id']
            if command == VIBRATION_CHUNK:
                payload = encode_vibration_chunk(object_id, row['packet_seq'], meta['total_packets'], bytes(row['payload']), row['flags'])
            elif command == VIBRATION_END:
                payload = VIBRATION_END_STRUCT.pack(*(meta[key] for key in ('capture_id', 'total_packets', 'total_samples', 'data_bytes', 'data_crc32')))
            elif command == HISTORY_DATA:
                payload = encode_history_data(object_id, row['device_timestamp_ms'], row['record_type'], row['flags'], bytes(row['payload']))
            elif command == ALARM:
                payload = encode_alarm(**meta)
            else:
                continue
            conn.execute('INSERT OR REPLACE INTO cleared_transfer_receipts VALUES(?,?,?,?,?,?)',
                         (row['device_id'], command, str(object_id), row['packet_seq'], hashlib.sha256(payload).hexdigest(),
                          json.dumps({'record_type': row['record_type']})))

    def _audio_receipts(self, conn, directory, root):
        for row in conn.execute("SELECT * FROM audio_captures WHERE status='READY'"):
            capture_id = row['capture_id']
            if not re.fullmatch(r'\d+', capture_id):
                continue  # Legacy HTTP capture IDs are not V3 numeric transfer IDs.
            path = directory / f'{capture_id}.wav'
            self._check(path, root)
            meta = {'pcm_bytes': row['pcm_bytes'], 'chunks': []}
            if path.exists():
                with wave.open(str(path), 'rb') as wav:
                    if wav.getsampwidth() != 2 or wav.getnchannels() != 1 or wav.getnframes() > 48000 * 60:
                        raise ValueError('历史 WAV 格式异常，无法留存可靠上传确认')
                    raw = bytearray(wav.readframes(wav.getnframes()))
                    meta['sample_rate_hz'] = wav.getframerate()
                raw[0::2], raw[1::2] = raw[1::2], raw[0::2]
                if len(raw) != row['pcm_bytes']:
                    raise ValueError('历史 WAV 长度与数据库不一致')
                meta['pcm_crc32'] = zlib.crc32(raw) & 0xFFFFFFFF
                # Current and previous firmware geometries. Keep hashes, never audio samples.
                for size in (400, 480):
                    meta['chunks'].append({'hashes': [hashlib.sha256(raw[i:i + size]).hexdigest()
                                                    for i in range(0, len(raw), size)]})
            conn.execute('INSERT OR REPLACE INTO cleared_transfer_receipts VALUES(?,?,?,?,?,?)',
                         (row['device_id'], AUDIO_END, capture_id, 0, '', json.dumps(meta)))

    def clear(self):
        if not self._mutex.acquire(blocking=False):
            raise StorageConflict('已有历史清理任务正在执行')
        result = {'status': 'failed', 'deleted_records': {}, 'deleted_audio_files': 0,
                  'deleted_other_files': 0, 'deleted_history_files': 0,
                  'released_file_bytes': 0, 'released_database_bytes': 0, 'errors': [], 'committed': False}
        gate = self.db.history_gate
        gate.maintenance.set()
        try:
            with gate.lock:
                root = self._paths()
                with self.db.connect() as conn:
                    self._guard_active(conn)
                self._restore_or_purge(root, result)
                before = self.stats()['database_bytes']
                entries = self._entries(root)
                job_id = uuid.uuid4().hex
                directory = root / '.history-trash' / job_id
                self._check(directory, root)
                directory.mkdir(parents=True, exist_ok=False)
                with self.db.connect() as conn:
                    conn.execute('PRAGMA busy_timeout=250')
                    conn.execute('INSERT INTO storage_cleanup_jobs(id,state,manifest,created_at) VALUES(?,?,?,?)',
                                 (job_id, 'PREPARED', json.dumps([path.name for path, _ in entries]), utc_now()))
                try:
                    for path, _ in entries:
                        self._check(path, root)
                        path.rename(directory / path.name)
                    with self.db.connect() as conn:
                        conn.execute('PRAGMA busy_timeout=250')
                        deadline = time.monotonic() + self.settings.history_maintenance_seconds
                        conn.set_progress_handler(lambda: int(time.monotonic() > deadline), 1000)
                        conn.execute('BEGIN IMMEDIATE')
                        self._receipts(conn)
                        self._audio_receipts(conn, directory, root)
                        for table in ('telemetry', 'audio_captures', 'v3_records'):
                            where = f' WHERE command IN ({COMMAND_SQL})' if table == 'v3_records' else ''
                            result['deleted_records'][table] = conn.execute(f'DELETE FROM {table}{where}').rowcount
                        conn.execute("UPDATE storage_cleanup_jobs SET state='COMMITTED' WHERE id=?", (job_id,))
                    result['committed'] = True
                except Exception:
                    result['deleted_records'] = {}
                    self._restore_or_purge(root)
                    raise
                # File removal is outside the SQL transaction. COMMITTED journal survives
                # Windows sharing violations, process crashes and retries.
                self._restore_or_purge(root, result)
                try:
                    with self.db.connect() as conn:
                        conn.execute('PRAGMA busy_timeout=250')
                        deadline = time.monotonic() + self.settings.history_maintenance_seconds
                        conn.set_progress_handler(lambda: int(time.monotonic() > deadline), 1000)
                        if conn.execute('PRAGMA wal_checkpoint(TRUNCATE)').fetchone()[0]:
                            raise RuntimeError('WAL checkpoint 被其他读取连接占用')
                        conn.execute('VACUUM')
                        if conn.execute('PRAGMA wal_checkpoint(TRUNCATE)').fetchone()[0]:
                            raise RuntimeError('清理后的 WAL checkpoint 被占用')
                except Exception as exc:
                    result['errors'].append(f'数据库空间回收未完成，可再次清理重试: {exc}')
                result['released_database_bytes'] = max(0, before - self.stats()['database_bytes'])
                result['status'] = 'partial' if result['errors'] else 'success'
        except StorageConflict:
            raise
        except Exception as exc:
            result['errors'].append(str(exc))
            result['status'] = 'partial' if result['committed'] else 'failed'
        finally:
            gate.maintenance.clear()
            self._mutex.release()
            log.warning('history_cleanup %s', json.dumps(result, ensure_ascii=False))
        return result
