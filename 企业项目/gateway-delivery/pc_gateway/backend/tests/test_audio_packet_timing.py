from app.database import Database
from app import mqtt_service as mqtt_module
from app.config import Settings
from app.mqtt_service import MqttService
from app.v3_protocol import ACK_REQUIRED, AUDIO_CHUNK, Frame, PCM_S16_BE, encode_frame
import struct
import pytest


def make_db(tmp_path):
    db = Database(tmp_path / 'test.sqlite3')
    db.initialize()
    db.create_audio_capture(capture_id='123', device_id='F407_1', duration_sec=10)
    return db


def packet(db, seq, total, second, **kwargs):
    return db.update_audio_capture_status(
        '123', status='UPLOADING',
        packet_timing=(seq, total, f'2026-10-28T00:00:{second:06.3f}+00:00'), **kwargs)


def test_missing_out_of_order_duplicate_and_restart(tmp_path):
    db = make_db(tmp_path)
    assert packet(db, 0, 3, 1)['packet_elapsed_ms'] is None
    assert packet(db, 2, 3, 3)['packet_elapsed_ms'] is None
    packet(db, 0, 3, 5)
    db = Database(db.path)
    db.initialize()
    assert packet(db, 1, 3, 8.125)['packet_elapsed_ms'] == 7125
    assert packet(db, 1, 3, 15)['packet_elapsed_ms'] == 7125
    assert db.update_audio_capture_status('123', status='READY')['packet_elapsed_ms'] == 7125


def test_geometry_restart_and_old_record(tmp_path):
    db = make_db(tmp_path)
    assert db.update_audio_capture_status('123', status='READY')['packet_elapsed_ms'] is None
    db.update_audio_capture_status('123', status='UPLOADING')
    packet(db, 0, 3, 1)
    with pytest.raises(ValueError):
        packet(db, 0, 2, 2)
    packet(db, 0, 2, 10, reset_packet_timing=True)
    assert packet(db, 1, 2, 12)['packet_elapsed_ms'] == 2000


def test_clock_rollback_and_single_packet(tmp_path):
    db = make_db(tmp_path)
    packet(db, 0, 2, 10)
    assert packet(db, 1, 2, 5)['packet_elapsed_ms'] is None
    assert packet(db, 0, 1, 20, reset_packet_timing=True)['packet_elapsed_ms'] == 0


def test_receipt_timestamp_precedes_file_write(tmp_path, monkeypatch):
    db = make_db(tmp_path)
    settings = Settings(audio_group_commit=False, data_dir=tmp_path, audio_dir=tmp_path / 'audio', database_path=db.path)
    async def broadcast(event):
        pass
    service = MqttService(settings, db, broadcast)
    monkeypatch.setattr(service, '_publish_v3_ack', lambda *a, **kw: None)
    clock = ['2026-10-28T00:00:01+00:00']
    monkeypatch.setattr(mqtt_module, 'utc_now', lambda: clock[0])
    original_save = mqtt_module.save_pcm_chunk
    def slow_save(*a, **kw):
        clock[0] = '2026-10-28T00:00:50+00:00'
        return original_save(*a, **kw)
    monkeypatch.setattr(mqtt_module, 'save_pcm_chunk', slow_save)
    for seq, time in [(0, '01'), (1, '04')]:
        clock[0] = f'2026-10-28T00:00:{time}+00:00'
        payload = struct.pack('>IHHHBBH', 123, seq, 2, 16000, PCM_S16_BE, 1, 2) + b'\x00\x01\x00\x02'
        service._handle_v3_frame('F407_1', encode_frame(Frame(ACK_REQUIRED, 1, seq, AUDIO_CHUNK, payload)))
    assert db.get_audio_capture('123')['packet_elapsed_ms'] == 3000
