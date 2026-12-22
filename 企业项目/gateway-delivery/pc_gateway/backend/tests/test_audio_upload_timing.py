from app.database import Database
from app import database as module


def test_audio_upload_duration_persists_and_freezes(tmp_path, monkeypatch):
    db = Database(tmp_path / 'test.sqlite3')
    db.initialize()
    clock = ['2026-10-27T00:00:00+00:00']
    monkeypatch.setattr(module, 'utc_now', lambda: clock[0])
    db.create_audio_capture(capture_id='timed', device_id='F407_1', duration_sec=10)
    clock[0] = '2026-10-27T00:01:00+00:00'
    db.update_audio_capture_status('timed', status='UPLOADING')
    clock[0] = '2026-10-27T00:02:00+00:00'
    db.update_audio_capture_status('timed', status='UPLOADING')
    reopened = Database(db.path)
    reopened.initialize()
    clock[0] = '2026-10-27T00:03:37.594+00:00'
    row = reopened.update_audio_capture_status('timed', status='READY')
    assert row['upload_elapsed_ms'] == 157594
    assert row['upload_started_at'] == '2026-10-27T00:01:00+00:00'
    clock[0] = '2026-10-27T00:10:00+00:00'
    assert reopened.update_audio_capture_status('timed', status='READY')['upload_elapsed_ms'] == 157594


def test_legacy_and_failed_audio_have_no_completed_duration(tmp_path):
    db = Database(tmp_path / 'test.sqlite3')
    db.initialize()
    db.create_audio_capture(capture_id='legacy', device_id='F407_1', duration_sec=10)
    with db.connect() as conn:
        conn.execute("UPDATE audio_captures SET status='UPLOADING' WHERE capture_id='legacy'")
    assert db.update_audio_capture_status('legacy', status='UPLOADING')['upload_started_at'] is None
    assert db.update_audio_capture_status('legacy', status='READY')['upload_elapsed_ms'] is None
    db.create_audio_capture(capture_id='failed', device_id='F407_1', duration_sec=10)
    db.update_audio_capture_status('failed', status='UPLOADING')
    assert db.update_audio_capture_status('failed', status='FAILED')['upload_elapsed_ms'] is None


def test_clock_rollback_does_not_display_negative_duration(tmp_path, monkeypatch):
    db = Database(tmp_path / 'test.sqlite3')
    db.initialize()
    db.create_audio_capture(capture_id='clock', device_id='F407_1', duration_sec=10)
    monkeypatch.setattr(module, 'utc_now', lambda: '2026-10-27T00:01:00+00:00')
    db.update_audio_capture_status('clock', status='UPLOADING')
    monkeypatch.setattr(module, 'utc_now', lambda: '2026-10-27T00:00:00+00:00')
    assert db.update_audio_capture_status('clock', status='READY')['upload_elapsed_ms'] is None