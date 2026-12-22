import asyncio
import json
import struct
import threading
import time
import wave
import zlib
from types import SimpleNamespace

import pytest

from app.audio_group_commit import GroupCapture
from app.audio_wav import AudioChunkError
from app.config import Settings
from app.database import Database
from app.mqtt_service import MqttService
from app.v3_protocol import ACK_REQUIRED, AUDIO_CHUNK, AUDIO_END, Frame, PCM_S16_BE, encode_frame, decode_frame, decode_ack


def test_out_of_order_duplicate_conflict_and_recovery(tmp_path):
    g = GroupCapture(tmp_path / 'group', 3, 10, 4)
    acks = []
    g.stage(2, b'ij', lambda t: acks.append(2))
    g.stage(0, b'abcd', lambda t: acks.append(0))
    g.stage(0, b'abcd', lambda t: acks.append(0))
    assert not acks
    with pytest.raises(AudioChunkError, match='conflicting'):
        g.stage(0, b'zzzz', lambda t: acks.append(-1))
    g.flush()
    assert acks == [2, 0, 0]
    g.stage(1, b'xxxx', lambda t: acks.append(-1))
    g.close()  # Simulate a crash: dirty bytes may reach disk, receive bits do not.
    g = GroupCapture(tmp_path / 'group', 3, 10, 4)
    assert set(g.durable) == {0, 2}
    assert g.export(tmp_path / 'chunks') == 1
    g.stage(1, b'efgh', lambda t: acks.append(1))
    g.flush()
    assert g.export(tmp_path / 'chunks') is None
    assert g.path.read_bytes() == b'abcdefghij'
    assert g.path.stat().st_size == 10
    g.close()


@pytest.mark.parametrize('failure_call', [1, 2])
def test_fsync_failure_never_acknowledges(tmp_path, monkeypatch, failure_call):
    import app.audio_group_commit as mod
    g = GroupCapture(tmp_path / 'group', 2, 8, 4)
    acks = []
    g.stage(0, b'abcd', lambda t: acks.append(0))
    g.stage(1, b'efgh', lambda t: acks.append(1))
    real = mod.os.fsync
    calls = []
    def fail(fd):
        calls.append(fd)
        if len(calls) == failure_call:
            raise OSError('injected fsync failure')
        return real(fd)
    monkeypatch.setattr(mod.os, 'fsync', fail)
    with pytest.raises(OSError):
        g.flush()
    assert acks == [] and g.durable == {}
    assert not g.meta.exists()
    g.close()


def service(tmp_path, group):
    settings = Settings(data_dir=tmp_path, audio_dir=tmp_path / 'audio', database_path=tmp_path / 'db.sqlite',
                        audio_group_commit=group)
    db = Database(settings.database_path)
    db.initialize()
    db.create_audio_capture(capture_id='123', device_id='F407_1', duration_sec=1)
    async def broadcast(event):
        await asyncio.sleep(0)
    svc = MqttService(settings, db, broadcast)
    class Client:
        def __init__(self): self.published = []
        def publish(self, topic, payload, **kw):
            self.published.append(bytes(payload))
            return SimpleNamespace(rc=0)
    svc._client = Client()
    svc.state.connected = True
    return svc


def chunk(seq, pcm, total):
    data = pcm[seq * 400:(seq + 1) * 400]
    payload = struct.pack('>IHHHBBH', 123, seq, total, 16000, PCM_S16_BE, 1, len(data) // 2) + data
    return encode_frame(Frame(ACK_REQUIRED, 1, seq + 1, AUDIO_CHUNK, payload))


def end(pcm, total, seq=200):
    return encode_frame(Frame(ACK_REQUIRED, 1, seq, AUDIO_END,
        struct.pack('>IIIII', 123, total, len(pcm) // 2, len(pcm), zlib.crc32(pcm) & 0xffffffff)))


def test_group_and_legacy_wav_identical_crc_and_duplicate_end(tmp_path, caplog):
    pcm = b''.join(struct.pack('>h', (i % 16000) - 8000) for i in range(16000))
    paths = []
    for grouped in [False, True]:
        svc = service(tmp_path / str(grouped), grouped)
        total = 80
        # Out-of-order delivery, including the final packet before packet zero.
        for seq in reversed(range(total)):
            svc._handle_v3_frame('F407_1', chunk(seq, pcm, total))
        if grouped:
            assert not svc._client.published
        event = svc._handle_v3_frame('F407_1', end(pcm, total))
        assert event['payload']['status'] == 'READY'
        path = event['payload']['wav_path']
        with wave.open(path, 'rb') as f:
            assert f.getnframes() == 16000
        paths.append(open(path, 'rb').read())
        before = len(svc._client.published)
        assert svc._handle_v3_frame('F407_1', end(pcm, total))['payload']['status'] == 'READY'
        assert len(svc._client.published) == before + 1
        assert decode_ack(decode_frame(svc._client.published[-1]).payload)['result_code'] == 1
        svc._handle_v3_frame('F407_1', chunk(0, pcm, total))
        assert svc.database.get_audio_capture('123')['status'] == 'READY'
        bad = b'\x01\x02' + pcm[2:]
        before = len(svc._client.published)
        with pytest.raises(AudioChunkError, match='conflicting'):
            svc._handle_v3_frame('F407_1', chunk(0, bad, total))
        assert len(svc._client.published) == before
        svc._audio_writer.close()
    assert paths[0] == paths[1]


def test_writer_time_flush_does_not_block_mqtt_and_preserves_restart(tmp_path, monkeypatch):
    svc = service(tmp_path, True)
    svc.settings.audio_group_delay_ms = 20
    svc.settings.audio_group_flush_on_idle = False
    pcm = b'\x00\x01' * 16000
    entered, release = threading.Event(), threading.Event()
    original = GroupCapture.flush
    def blocked(group):
        entered.set()
        assert release.wait(3)
        return original(group)
    monkeypatch.setattr(GroupCapture, 'flush', blocked)
    svc._on_message(None, None, SimpleNamespace(topic='gateway/F407_1/up', payload=chunk(0, pcm, 80)))
    assert entered.wait(3)
    assert not svc._client.published
    release.set()
    deadline = time.monotonic() + 3
    while not svc._client.published and time.monotonic() < deadline:
        time.sleep(.01)
    assert len(svc._client.published) == 1
    svc._audio_writer.close()
    g = GroupCapture(tmp_path / 'audio/F407_1_123_group', 80, 32000, 400)
    assert list(g.durable) == [0]
    g.close()


def test_sidecar_atomic_replace_failure_is_not_acked(tmp_path, monkeypatch):
    import app.audio_group_commit as mod
    g = GroupCapture(tmp_path / 'group', 1, 4, 4)
    acks = []
    g.stage(0, b'abcd', lambda t: acks.append(0))
    monkeypatch.setattr(mod.os, 'replace', lambda *a: (_ for _ in ()).throw(OSError('replace failed')))
    with pytest.raises(OSError):
        g.flush()
    assert not acks
    g.close()


def test_eight_packets_trigger_flush_before_long_timer(tmp_path):
    svc = service(tmp_path, True)
    svc.settings.audio_group_delay_ms = 10000
    svc.settings.audio_group_flush_on_idle = False
    pcm = b'\x00\x01' * 16000
    try:
        for seq in range(8):
            svc._on_message(None, None, SimpleNamespace(topic='gateway/F407_1/up', payload=chunk(seq, pcm, 80)))
        svc._audio_writer.jobs.join()
        assert len(svc._client.published) == 8
        meta = json.loads((tmp_path / 'audio/F407_1_123_group/received.json').read_text())
        assert len(meta['received']) == 8
    finally:
        svc._audio_writer.close()


@pytest.mark.parametrize('idle_enabled', [True, False])
def test_sparse_queue_commit_and_legacy_timer_switch(tmp_path, monkeypatch, idle_enabled):
    svc = service(tmp_path, True)
    svc.settings.audio_group_flush_on_idle = idle_enabled
    svc.settings.audio_group_delay_ms = 10000
    pcm = b'\x00\x01' * 16000
    group = svc._audio_writer.capture('F407_1', '123', 80, 32000, 0, pcm[:400])
    acks = []
    group.stage(0, pcm[:400], lambda stamp: acks.append(stamp))
    # No timer has expired; only the queue-idle policy can commit this packet.
    monkeypatch.setattr('app.audio_group_commit.time.monotonic', lambda: group.started)
    svc._audio_writer.flush_due(idle=True)
    assert bool(acks) == idle_enabled
    assert (0 in group.durable) == idle_enabled
    svc._audio_writer.flush_due(force=True)
    assert len(acks) == 1
    group.close()


def test_idle_policy_batches_queued_window_and_keeps_ack_after_fsync(tmp_path, monkeypatch):
    svc = service(tmp_path, True)
    svc.settings.audio_group_flush_on_idle = True
    svc.settings.audio_group_delay_ms = 10000
    pcm = b'\x00\x01' * 16000
    batches = []
    entered, release = threading.Event(), threading.Event()
    original = GroupCapture.flush
    def blocked(group):
        batches.append(len(group.pending))
        entered.set()
        assert release.wait(3)
        return original(group)
    monkeypatch.setattr(GroupCapture, 'flush', blocked)
    try:
        # Hold the writer out while four frames arrive, like an already queued window.
        with svc.database.history_gate.lock:
            for seq in range(4):
                svc._on_message(None, None, SimpleNamespace(topic='gateway/F407_1/up',
                                                          payload=chunk(seq, pcm, 80)))
        assert entered.wait(3)
        assert not svc._client.published
        release.set()
        svc._audio_writer.jobs.join()
        assert batches == [4]
        assert len(svc._client.published) == 4
        meta = json.loads((tmp_path / 'audio/F407_1_123_group/received.json').read_text())
        assert len(meta['received']) == 4
    finally:
        release.set()
        svc._audio_writer.close()


def test_idle_fsync_failure_withholds_ack_in_writer(tmp_path, monkeypatch):
    svc = service(tmp_path, True)
    svc.settings.audio_group_flush_on_idle = True
    pcm = b'\x00\x01' * 16000
    def fail(fd):
        raise OSError('injected idle flush failure')
    monkeypatch.setattr('app.audio_group_commit.os.fsync', fail)
    try:
        svc._on_message(None, None, SimpleNamespace(topic='gateway/F407_1/up',
                                                  payload=chunk(0, pcm, 80)))
        svc._audio_writer.jobs.join()
        assert not svc._client.published
        assert svc.database.get_audio_capture('123')['status'] == 'FAILED'
    finally:
        svc._audio_writer.close()
