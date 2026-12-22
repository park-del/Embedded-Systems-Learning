from __future__ import annotations

import json
import sqlite3
import struct
import threading
import time
import wave
import zlib
from pathlib import Path
from types import SimpleNamespace

import pytest
from fastapi.testclient import TestClient

from app import main
from app.config import Settings
from app.database import Database, utc_now
from app.mqtt_service import MqttService
from app.storage import HistoryStorage, StorageConflict
from app.v3_protocol import (ACK_REQUIRED, AUDIO_CHUNK, AUDIO_END, HISTORY_DATA, Frame,
                             V3ProtocolError, encode_frame, encode_history_data)
from test_v3_extended_flow import _Client


@pytest.fixture
def env(tmp_path):
    data = tmp_path / 'data'
    settings = Settings(project_root=tmp_path / 'source', data_dir=data, audio_dir=data / 'audio',
                        firmware_dir=data / 'firmware', database_path=data / 'test.sqlite3',
                        history_admin_token='123456')
    settings.audio_dir.mkdir(parents=True)
    settings.firmware_dir.mkdir()
    settings.project_root.mkdir()
    (settings.project_root / 'keep.py').write_text('source', encoding='utf-8')
    db = Database(settings.database_path)
    db.initialize()
    db.upsert_device('F407_1', firmware_version='1.3.2', online=True)
    db.insert_telemetry({'device_id': 'F407_1', 'uptime_ms': 1, 'temperature_c': 22})
    firmware = settings.firmware_dir / 'keep.bin'
    firmware.write_bytes(b'firmware')
    fw = db.insert_firmware(version='1.3.2', target='STM32', size=8, sha256='test', path=firmware)
    db.create_ota_job(request_id='keep', device_id='F407_1', firmware_id=fw['id'], total_bytes=8)
    with db.connect() as conn:
        conn.execute("UPDATE ota_jobs SET phase='SUCCESS'")
    db.create_audio_capture(capture_id='100', device_id='F407_1', duration_sec=10)
    wav = settings.audio_dir / '100.wav'
    with wave.open(str(wav), 'wb') as output:
        output.setnchannels(1)
        output.setsampwidth(2)
        output.setframerate(16000)
        output.writeframes(b'\0\1' * 400)
    db.update_audio_capture_status('100', status='READY', wav_path=wav, pcm_bytes=800)
    chunk = settings.audio_dir / 'old_chunks'
    chunk.mkdir()
    (chunk / '000000.pcm').write_bytes(b'pcm-test')
    async def broadcast(_):
        pass
    mqtt = MqttService(settings, db, broadcast)
    mqtt._client = _Client()
    mqtt.state.connected = True
    storage = HistoryStorage(settings, db)
    return settings, db, storage, mqtt


def test_clear_preserves_system_and_accepts_new_data(env):
    settings, db, storage, mqtt = env
    old = storage.stats()
    result = storage.clear()
    assert result['status'] == 'success', result
    assert result['deleted_records']['telemetry'] == 1
    assert result['deleted_records']['audio_captures'] == 1
    assert result['deleted_audio_files'] == 2
    assert result['released_file_bytes'] == 852
    assert storage.stats()['audio_files'] == 0
    assert db.get_device('F407_1')['firmware_version'] == '1.3.2'
    assert db.get_ota_job('keep')['phase'] == 'SUCCESS'
    assert (settings.firmware_dir / 'keep.bin').read_bytes() == b'firmware'
    assert (settings.project_root / 'keep.py').read_text() == 'source'
    assert old['reference_bytes'] == 5 * 1024**3
    second = storage.clear()
    assert second['status'] == 'success'
    assert sum(second['deleted_records'].values()) == second['deleted_audio_files'] == 0
    event = mqtt._handle_payload('F407_1', 'telemetry', {'uptime_ms': 20, 'temperature_c': 27})
    assert event['payload']['temperature_c'] == 27
    assert len(db.list_telemetry('F407_1')) == 1


def test_receipts_preserve_offline_ack_and_do_not_resurrect_history(env):
    _, db, storage, mqtt = env
    raw = encode_frame(Frame(ACK_REQUIRED, 1, 8, HISTORY_DATA, encode_history_data(51, 12, 5, 2, b'fault')))
    mqtt._handle_v3_frame('F407_1', raw)
    assert storage.clear()['status'] == 'success'
    assert db.get_v3_offline_progress('F407_1', 5, 51, 1) == (51, 0)
    assert mqtt._handle_v3_frame('F407_1', raw) is None
    assert not db.list_v3_records('F407_1', HISTORY_DATA)
    assert mqtt._client.published


def test_active_capture_and_ota_are_refused(env):
    settings, db, storage, _ = env
    db.create_audio_capture(capture_id='active', device_id='F407_1', duration_sec=10)
    with pytest.raises(StorageConflict):
        storage.clear()
    assert (settings.audio_dir / '100.wav').exists()
    db.update_audio_capture_status('active', status='FAILED')
    with db.connect() as conn:
        conn.execute("UPDATE ota_jobs SET phase='TRANSFERRING'")
    with pytest.raises(StorageConflict):
        storage.clear()
    assert (settings.audio_dir / '100.wav').exists()


def test_failed_rename_rolls_back_files_and_records(env, monkeypatch):
    settings, db, storage, _ = env
    original = Path.rename
    def denied(path, target):
        if path.name == 'old_chunks':
            raise PermissionError('test sharing violation')
        return original(path, target)
    monkeypatch.setattr(Path, 'rename', denied)
    result = storage.clear()
    assert result['status'] == 'failed' and not result['committed']
    assert 'sharing violation' in ' '.join(result['errors'])
    assert (settings.audio_dir / '100.wav').exists()
    assert db.get_audio_capture('100') is not None


def test_failed_unlink_is_partial_and_retry_reclaims(env, monkeypatch):
    settings, db, storage, _ = env
    original = Path.unlink
    def denied(path, *args, **kwargs):
        if path.suffix == '.pcm':
            raise PermissionError('test file locked')
        return original(path, *args, **kwargs)
    monkeypatch.setattr(Path, 'unlink', denied)
    result = storage.clear()
    assert result['status'] == 'partial' and result['committed']
    assert result['deleted_audio_files'] == 1
    assert result['released_file_bytes'] == 844
    assert not db.get_audio_capture('100')
    assert storage.stats()['audio_files'] == 1
    monkeypatch.setattr(Path, 'unlink', original)
    assert storage.clear()['status'] == 'success'
    assert storage.stats()['audio_files'] == 0


def test_sql_failure_restores_prepared_files(env, monkeypatch):
    settings, db, storage, _ = env
    def fail(_):
        raise sqlite3.OperationalError('test database error')
    monkeypatch.setattr(storage, '_receipts', fail)
    result = storage.clear()
    assert not result['committed'] and result['status'] == 'failed'
    assert db.get_audio_capture('100')
    assert (settings.audio_dir / '100.wav').exists()


def test_prepared_crash_recovery_restores(env):
    settings, db, storage, _ = env
    job_id = 'a' * 32
    directory = settings.audio_dir / '.history-trash' / job_id
    directory.mkdir(parents=True)
    (settings.audio_dir / '100.wav').rename(directory / '100.wav')
    with db.connect() as conn:
        conn.execute('INSERT INTO storage_cleanup_jobs(id,state,manifest,created_at) VALUES(?,?,?,?)',
                     (job_id, 'PREPARED', json.dumps(['100.wav']), utc_now()))
    storage.recover()
    assert (settings.audio_dir / '100.wav').exists()
    assert db.get_audio_capture('100')


def test_mutex_and_mqtt_queue_drain_in_order(env, monkeypatch):
    _, db, storage, mqtt = env
    entered, release = threading.Event(), threading.Event()
    original = storage._receipts
    def delayed(conn):
        entered.set()
        assert release.wait(3)
        original(conn)
    monkeypatch.setattr(storage, '_receipts', delayed)
    results = []
    worker = threading.Thread(target=lambda: results.append(storage.clear()))
    worker.start()
    assert entered.wait(3)
    with pytest.raises(StorageConflict):
        storage.clear()
    for seq in (21, 22, 23):
        mqtt._on_message(None, None, SimpleNamespace(topic='gateway/F407_1/telemetry',
            payload=json.dumps({'device_id': 'F407_1', 'seq': seq, 'temperature_c': seq, 'uptime_ms': seq}).encode()))
    assert db.history_gate.pending == 3
    release.set()
    worker.join(5)
    deadline = time.monotonic() + 5
    while db.history_gate.pending and time.monotonic() < deadline:
        time.sleep(.01)
    assert results[0]['status'] == 'success', results
    assert [row['seq'] for row in db.list_telemetry('F407_1')] == [21, 22, 23]


def test_external_database_lock_fails_without_data_loss(env):
    settings, db, storage, _ = env
    conn = sqlite3.connect(db.path)
    conn.execute('BEGIN IMMEDIATE')
    try:
        result = storage.clear()
    finally:
        conn.rollback()
        conn.close()
    assert result['status'] == 'failed'
    assert any('locked' in error for error in result['errors'])
    assert db.get_audio_capture('100') and (settings.audio_dir / '100.wav').exists()


def test_paths_unknown_files_and_links_are_rejected(env, tmp_path):
    settings, db, storage, _ = env
    (settings.audio_dir / 'keep.bin').write_bytes(b'not audio')
    assert storage.clear()['status'] == 'failed'
    assert db.get_audio_capture('100')
    (settings.audio_dir / 'keep.bin').unlink()
    settings.audio_dir = settings.project_root
    assert storage.clear()['status'] == 'failed'


def test_vacuum_reclaims_database_pages(env):
    _, db, storage, _ = env
    with db.connect() as conn:
        conn.executemany('INSERT INTO telemetry(device_id,server_ts,device_uptime_ms,fw_version) VALUES(?,?,?,?)',
                         [('F407_1', utc_now(), i, 'x' * 4096) for i in range(500)])
    before = storage.stats()['database_bytes']
    result = storage.clear()
    assert result['status'] == 'success'
    assert result['released_database_bytes'] > 1024 * 1024
    assert storage.stats()['database_bytes'] < before / 2


def test_guarded_api_confirmation_and_broadcast(env, monkeypatch):
    settings, db, storage, _ = env
    events = []
    async def broadcast(event):
        events.append(event)
    monkeypatch.setattr(main, 'history_storage', storage)
    monkeypatch.setattr(main, 'settings', settings)
    monkeypatch.setattr(main, 'broadcast', broadcast)
    client = TestClient(main.app)
    body = {'confirm': 'CLEAR_SERVER_HISTORY'}
    headers = {'Authorization': f'Bearer {settings.history_admin_token}'}
    assert client.get('/api/storage/stats').status_code == 200
    assert client.get('/api/storage/clear-history').status_code == 405
    assert client.post('/api/storage/clear-history', json=body).status_code == 401
    assert client.post('/api/storage/clear-history', json=body, headers={'Authorization': 'Bearer 654321'}).status_code == 401
    assert client.post('/api/storage/clear-history', json={}, headers=headers).status_code == 400
    assert client.post('/api/storage/clear-history', json=body, headers={**headers, 'Origin': 'https://evil.invalid'}).status_code == 403
    assert db.get_audio_capture('100')
    assert not events
    response = client.post('/api/storage/clear-history', json=body, headers=headers)
    assert response.status_code == 200, response.text
    assert events[0]['type'] == 'history_cleared'
    assert db.get_device('F407_1')


def test_unconfigured_admin_is_closed(env, monkeypatch):
    settings, db, storage, _ = env
    settings.history_admin_token = ''
    monkeypatch.setattr(main, 'history_storage', storage)
    monkeypatch.setattr(main, 'settings', settings)
    response = TestClient(main.app).post('/api/storage/clear-history', json={'confirm': 'CLEAR_SERVER_HISTORY'})
    assert response.status_code == 503
    assert db.get_audio_capture('100')


def test_cleared_audio_replays_validate_bytes_and_crc(env):
    _, db, storage, mqtt = env
    assert storage.clear()['status'] == 'success'
    pcm_be = b'\1\0' * 400
    chunk = struct.pack('>IHHHBBH', 100, 0, 2, 16000, 1, 1, 200) + pcm_be[:400]
    assert mqtt._handle_v3_frame('F407_1', encode_frame(Frame(ACK_REQUIRED, 1, 1, AUDIO_CHUNK, chunk))) is None
    end = struct.pack('>IIIII', 100, 2, 400, 800, zlib.crc32(pcm_be))
    assert mqtt._handle_v3_frame('F407_1', encode_frame(Frame(ACK_REQUIRED, 1, 2, AUDIO_END, end))) is None
    wrong_packet_count = struct.pack('>IIIII', 100, 99, 400, 800, zlib.crc32(pcm_be))
    for command, payload in [(AUDIO_CHUNK, chunk[:-1] + b'\xff'), (AUDIO_END, end[:-1] + b'\xff'),
                             (AUDIO_END, wrong_packet_count)]:
        with pytest.raises(V3ProtocolError, match='conflicting cleared'):
            mqtt._handle_v3_frame('F407_1', encode_frame(Frame(ACK_REQUIRED, 1, 3, command, payload)))
    assert db.get_audio_capture('100') is None


def test_new_audio_upload_after_clear_commits_real_wav(env):
    settings, db, storage, mqtt = env
    assert storage.clear()['status'] == 'success'
    db.create_audio_capture(capture_id='200', device_id='F407_1', duration_sec=1)
    pcm = b'\x00\x12' * 16000
    for seq in range(80):
        payload = struct.pack('>IHHHBBH', 200, seq, 80, 16000, 1, 1, 200) + pcm[seq * 400:(seq + 1) * 400]
        mqtt._handle_v3_frame('F407_1', encode_frame(Frame(ACK_REQUIRED, 1, seq, AUDIO_CHUNK, payload)))
    payload = struct.pack('>IIIII', 200, 80, 16000, 32000, zlib.crc32(pcm))
    event = mqtt._handle_v3_frame('F407_1', encode_frame(Frame(ACK_REQUIRED, 1, 81, AUDIO_END, payload)))
    assert event['type'] == 'audio'
    assert db.get_audio_capture('200')['status'] == 'READY'
    with wave.open(str(settings.audio_dir / '200.wav'), 'rb') as wav:
        assert wav.getnframes() == 16000


def test_link_escape_is_rejected(env, tmp_path):
    settings, db, storage, _ = env
    target = tmp_path / 'outside.wav'
    target.write_bytes(b'preserve')
    link = settings.audio_dir / 'escape.wav'
    try:
        link.symlink_to(target)
    except OSError:
        pytest.skip('OS does not permit symlink creation')
    assert storage.clear()['status'] == 'failed'
    assert target.read_bytes() == b'preserve'
    assert db.get_audio_capture('100')


def test_legacy_rms_csv_is_counted_and_cleared(env):
    settings, _, storage, _ = env
    csv_path = settings.audio_dir / 'aud-old_rms.csv'
    csv_path.write_text('server_ts,device_uptime_ms,audio_rms_dbfs\n2026-01-01,1,-40\n', encoding='utf-8')
    stats = storage.stats()
    assert stats['audio_files'] == 2 and stats['history_files'] == 3
    result = storage.clear()
    assert result['status'] == 'success'
    assert result['deleted_audio_files'] == 2
    assert result['deleted_other_files'] == 1
    assert not csv_path.exists()


def test_checkpoint_reader_conflict_reports_partial(env):
    _, db, storage, _ = env
    conn = sqlite3.connect(db.path)
    conn.execute('BEGIN')
    conn.execute('SELECT * FROM telemetry').fetchall()
    try:
        result = storage.clear()
    finally:
        conn.close()
    assert result['committed'] and result['status'] == 'partial'
    assert any('checkpoint' in error for error in result['errors'])
    assert storage.clear()['status'] == 'success'


def test_committed_trash_error_does_not_stop_recovery(env, monkeypatch):
    _, _, storage, _ = env
    original = Path.unlink
    def deny(path, *args, **kwargs):
        raise PermissionError('test locked file')
    monkeypatch.setattr(Path, 'unlink', deny)
    assert storage.clear()['status'] == 'partial'
    assert storage.recover() == (0, 0)
    monkeypatch.setattr(Path, 'unlink', original)
    assert storage.clear()['status'] == 'success'
