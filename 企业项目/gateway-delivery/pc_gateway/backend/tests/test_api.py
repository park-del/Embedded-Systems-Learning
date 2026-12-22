from __future__ import annotations

import base64
import wave
import os
import sys
from datetime import datetime, timedelta, timezone
from pathlib import Path

import pytest
from fastapi.testclient import TestClient

BACKEND_ROOT = Path(__file__).resolve().parents[1]
os.environ.setdefault("PYTHONPATH", str(BACKEND_ROOT))
sys.path.insert(0, str(BACKEND_ROOT))

from app.config import settings  # noqa: E402
from app.main import app, db  # noqa: E402
from app.mqtt_service import MqttService  # noqa: E402
from app import main as main_module  # noqa: E402
from app.v3_protocol import VIBRATION_CHUNK, VIBRATION_END  # noqa: E402


@pytest.fixture(autouse=True)
def isolated_database(tmp_path: Path) -> None:
    db.path = tmp_path / "gateway-test.sqlite3"
    settings.audio_dir = tmp_path / "audio"
    db.initialize()


def test_health_and_telemetry_roundtrip(tmp_path: Path) -> None:
    row = db.insert_telemetry(
        {
            "device_id": "F407_1",
            "seq": 1,
            "uptime_ms": 2000,
            "temperature_c": 26.5,
            "humidity_pct": 58.0,
            "noise_raw": 1260,
            "vibration_x_mg": 120,
            "vibration_y_mg": 230,
            "vibration_z_mg": 340,
            "fw_version": "1.0.0",
            "mock": True,
        },
        mock=True,
    )
    assert row["device_id"] == "F407_1"
    client = TestClient(app)
    assert client.get("/api/health").status_code == 200
    history = client.get("/api/devices/F407_1/telemetry?limit=10").json()
    assert history[-1]["temperature_c"] == 26.5
    assert history[-1]["vibration_x_mg"] == 120


def test_backend_root_redirects_to_dashboard() -> None:
    response = TestClient(app).get("/", follow_redirects=False)
    assert response.status_code == 307
    assert response.headers["location"] == "http://127.0.0.1:5173/"


def test_vibration_capture_request_and_raw_xyz_result(monkeypatch: pytest.MonkeyPatch) -> None:
    db.upsert_device("F407_1", firmware_version="1.3.0", online=True,
                     uptime_ms=1000, mock=False)
    monkeypatch.setattr(
        main_module.mqtt_service,
        "publish_v3_vibration_capture",
        lambda _device_id, *, capture_id, duration_ms: (True, 77),
    )
    client = TestClient(app)
    requested = client.post(
        "/api/devices/F407_1/vibration/captures", json={"duration_sec": 5}
    )
    assert requested.status_code == 200
    capture_id = int(requested.json()["capture_id"])

    xyz = b"\x00\x01\xff\xfe\x00\x03\x00\x04\x00\x05\xff\xfa"
    db.insert_v3_record(
        device_id="F407_1", command=VIBRATION_CHUNK, object_id=capture_id,
        packet_seq=0, record_type=1, flags=0, payload=xyz,
        metadata={"sample_count": 2, "total_packets": 1},
    )
    db.insert_v3_record(
        device_id="F407_1", command=VIBRATION_END, object_id=capture_id,
        record_type=1,
        metadata={"capture_id": capture_id, "total_packets": 1,
                  "total_samples": 2, "data_bytes": 12, "data_crc32": 0},
    )
    result = client.get(
        f"/api/devices/F407_1/vibration/captures/{capture_id}"
    )
    assert result.status_code == 200
    assert result.json()["status"] == "READY"
    assert result.json()["x"] == [1, 4]
    assert result.json()["y"] == [-2, 5]
    assert result.json()["z"] == [3, -6]


def test_vibration_capture_query_reports_device_rejection(
    monkeypatch: pytest.MonkeyPatch,
) -> None:
    monkeypatch.setattr(
        main_module.mqtt_service,
        "get_vibration_command_state",
        lambda device_id, capture_id: {
            "capture_id": capture_id,
            "device_id": device_id,
            "status": "FAILED",
            "result_code": 2,
            "error_message": "设备拒绝采集命令，结果码 2",
        },
    )
    response = TestClient(app).get(
        "/api/devices/F407_1/vibration/captures/4294967294"
    )
    assert response.status_code == 200
    assert response.json()["status"] == "FAILED"
    assert response.json()["result_code"] == 2


def test_serial_telemetry_ingest_updates_realtime_state() -> None:
    db.initialize()
    client = TestClient(app)
    status = client.post(
        "/api/devices/stm32f407-serial/status/serial",
        json={"online": True, "wifi_online": True, "wifi_ssid": "YOUR_WIFI_SSID", "uptime_ms": 1000},
    )
    assert status.status_code == 200
    assert status.json()["wifi_online"] == 1

    resp = client.post(
        "/api/devices/stm32f407-serial/telemetry/serial",
        json={"seq": 1, "uptime_ms": 2000, "temperature_c": 28.0, "humidity_pct": 61.0, "cpu_load_pct": 7},
    )
    assert resp.status_code == 200
    assert resp.json()["mock"] == 0
    history = client.get("/api/devices/stm32f407-serial/telemetry?limit=1").json()
    assert history[-1]["temperature_c"] == 28.0
    assert history[-1]["humidity_pct"] == 61.0
    assert history[-1]["cpu_load_pct"] == 7


def test_raw_serial_line_ingest_parses_gateway_log() -> None:
    db.initialize()
    client = TestClient(app)
    resp = client.post(
        "/api/devices/F407_1/serial-line",
        json={
            "line": "RX：CPU=0% TEMP=24C HUM=64% VIB=0.024g VIBX=0.010g VIBY=0.020g VIBZ=0.005g AUD_RMS=32768 WIFI=OK",
            "uptime_ms": 4000,
            "seq": 2,
        },
    )
    assert resp.status_code == 200
    body = resp.json()
    assert body["status"]["id"] == "F407_1"
    assert body["status"]["wifi_online"] == 1
    assert body["telemetry"]["temperature_c"] == 24.0
    assert body["telemetry"]["humidity_pct"] == 64.0
    assert body["telemetry"]["noise_raw"] == 24
    assert body["telemetry"]["vibration_x_mg"] == 10
    assert body["telemetry"]["vibration_y_mg"] == 20
    assert body["telemetry"]["vibration_z_mg"] == 5
    assert body["telemetry"]["audio_rms_dbfs"] == 0.0


def test_mqtt_telemetry_audio_pcm_is_converted_to_dbfs() -> None:
    db.initialize()

    async def _broadcast(_: dict[str, object]) -> None:
        return None

    service = MqttService(settings, db, _broadcast)
    event = service._handle_payload(
        "F407_1",
        "telemetry",
        {
            "seq": 3,
            "uptime_ms": 6000,
            "temperature_c": 25,
            "humidity_pct": 48,
            "cpu_load_pct": 0,
            "audio_rms_pcm": 0,
            "audio_peak_pcm": 0,
            "audio_samples": 16000,
            "audio_raw_nonzero": 0,
            "audio_left_nonzero": 0,
            "audio_right_nonzero": 0,
            "audio_slot": "L",
            "audio_decode_variant": 0,
            "audio_i2s_error": 0,
            "mock": False,
        },
    )

    assert event is not None
    assert event["payload"]["audio_rms_dbfs"] == -180.0
    assert event["payload"]["audio_samples"] == 16000
    assert event["payload"]["audio_slot"] == "L"

    history = TestClient(app).get("/api/devices/F407_1/telemetry?limit=1").json()
    assert history[-1]["audio_rms_dbfs"] == -180.0
    assert history[-1]["audio_raw_nonzero"] == 0


def test_firmware_upload_and_range_download() -> None:
    client = TestClient(app)
    data = b"\x00\x01STM32F407 mock bin\xff"
    resp = client.post(
        "/api/firmware",
        data={"version": "v1.0.1", "target": "stm32f407zg"},
        files={"file": ("app.bin", data, "application/octet-stream")},
    )
    assert resp.status_code in {200, 409}
    firmware = client.get("/api/firmware").json()[0]
    download = client.get(f"/api/firmware/{firmware['id']}/download", headers={"Range": "bytes=0-3"})
    assert download.status_code == 206
    assert download.content == data[:4]


def test_telemetry_retention_removes_records_older_than_one_day() -> None:
    db.initialize()
    fresh = db.insert_telemetry({"device_id": "F407_1", "uptime_ms": 1, "temperature_c": 25.0}, mock=False)
    old = db.insert_telemetry({"device_id": "F407_1", "uptime_ms": 2, "temperature_c": 20.0}, mock=False)
    old_ts = (datetime.now(timezone.utc) - timedelta(days=2)).isoformat()
    with db.connect() as conn:
        conn.execute("UPDATE telemetry SET server_ts = ? WHERE id = ?", (old_ts, old["id"]))

    client = TestClient(app)
    history = client.get("/api/devices/F407_1/telemetry?limit=10").json()
    ids = {row["id"] for row in history}
    assert fresh["id"] in ids
    assert old["id"] not in ids


def test_telemetry_since_hours_filters_history_window() -> None:
    db.initialize()
    fresh = db.insert_telemetry({"device_id": "F407_1", "uptime_ms": 1, "temperature_c": 25.0}, mock=False)
    stale = db.insert_telemetry({"device_id": "F407_1", "uptime_ms": 2, "temperature_c": 19.0}, mock=False)
    stale_ts = (datetime.now(timezone.utc) - timedelta(hours=2)).isoformat()
    with db.connect() as conn:
        conn.execute("UPDATE telemetry SET server_ts = ? WHERE id = ?", (stale_ts, stale["id"]))

    client = TestClient(app)
    history = client.get("/api/devices/F407_1/telemetry?limit=50000&since_hours=1").json()
    ids = {row["id"] for row in history}
    assert fresh["id"] in ids
    assert stale["id"] not in ids


def test_audio_capture_request_records_session() -> None:
    db.initialize()
    db.upsert_device("F407_1", firmware_version="1.1.1", online=True, wifi_online=True)
    client = TestClient(app)
    resp = client.post("/api/devices/F407_1/audio/captures", json={"duration_sec": 10})
    assert resp.status_code == 200
    body = resp.json()
    assert body["capture"]["device_id"] == "F407_1"
    assert body["capture"]["duration_sec"] == 10
    assert body["capture"]["status"] == "REQUESTED"
    assert body["hardware_verified"] is False

    captures = client.get("/api/devices/F407_1/audio/captures").json()
    assert captures[0]["capture_id"] == body["capture"]["capture_id"]


def test_audio_capture_rejects_offline_device() -> None:
    db.initialize()
    client = TestClient(app)
    resp = client.post("/api/devices/F407_1/audio/captures", json={"duration_sec": 10})
    assert resp.status_code == 200
    body = resp.json()
    assert body["mqtt_published"] is False
    assert body["command"] is None
    assert body["capture"]["status"] == "FAILED"
    assert "设备离线" in body["capture"]["error_message"]


def test_audio_capture_pcm_chunks_generate_playable_wav() -> None:
    db.initialize()
    capture = db.create_audio_capture(
        capture_id="capture-wav-test",
        device_id="F407_1",
        duration_sec=10,
        mqtt_published=True,
    )

    async def _broadcast(_: dict[str, object]) -> None:
        return None

    service = MqttService(settings, db, _broadcast)
    pcm_chunk = b"\x00\x10" * 32000
    second = None
    for seq in range(5):
        result = service._handle_payload(
            "F407_1",
            "audio/chunk",
            {
                "capture_id": capture["capture_id"],
                "seq": seq,
                "total_chunks": 5,
                "sample_rate_hz": 16000,
                "sample_format": "PCM_S16_LE",
                "channels": 1,
                "final": seq == 4,
                "data_b64": base64.b64encode(pcm_chunk).decode("ascii"),
            },
        )
        assert result is not None
        if seq == 0:
            assert result["payload"]["status"] == "RECORDING"
        second = result
    assert second is not None

    updated = db.get_audio_capture("capture-wav-test")
    assert updated is not None
    assert updated["status"] == "READY"
    assert updated["pcm_bytes"] == 320000
    assert updated["wav_path"].endswith(".wav")
    assert Path(updated["wav_path"]).read_bytes().startswith(b"RIFF")
    with wave.open(updated["wav_path"], "rb") as wav_file:
        assert wav_file.getframerate() == 16000
        assert wav_file.getnframes() == 160000

    download = TestClient(app).get("/api/audio/captures/capture-wav-test/wav")
    assert download.status_code == 200
    assert download.headers["content-type"].startswith("audio/wav")
    assert download.content.startswith(b"RIFF")

    waveform = TestClient(app).get(
        "/api/audio/captures/capture-wav-test/waveform?points=200"
    )
    assert waveform.status_code == 200
    envelope = waveform.json()
    assert envelope["duration_sec"] == 10.0
    assert envelope["frame_count"] == 160000
    assert len(envelope["times_ms"]) == 200
    assert len(envelope["minimum"]) == 200
    assert len(envelope["maximum"]) == 200
    assert envelope["minimum"][0] == 0.125
    assert envelope["maximum"][0] == 0.125


def test_audio_capture_rejects_truncated_wav() -> None:
    db.initialize()
    capture = db.create_audio_capture(
        capture_id="capture-short-test",
        device_id="F407_1",
        duration_sec=10,
        mqtt_published=True,
    )

    async def _broadcast(_: dict[str, object]) -> None:
        return None

    service = MqttService(settings, db, _broadcast)
    result = service._handle_payload(
        "F407_1",
        "audio/chunk",
        {
            "capture_id": capture["capture_id"],
            "seq": 0,
            "total_chunks": 1,
            "sample_rate_hz": 16000,
            "sample_format": "PCM_S16_LE",
            "channels": 1,
            "final": True,
            "data_b64": base64.b64encode(b"\x00\x00" * 16000).decode("ascii"),
        },
    )
    assert result is not None
    assert result["payload"]["status"] == "FAILED"
    assert "expected 320000 bytes, got 32000" in result["payload"]["error_message"]


def test_audio_capture_rejects_unsupported_duration() -> None:
    db.initialize()
    client = TestClient(app)
    for duration_sec in (5, 30, 60):
        resp = client.post(
            "/api/devices/F407_1/audio/captures",
            json={"duration_sec": duration_sec},
        )
        assert resp.status_code == 400


def test_v3_control_config_and_history_endpoints(monkeypatch: pytest.MonkeyPatch) -> None:
    db.upsert_device("F407_1", firmware_version="1.3.0", online=True,
                     uptime_ms=1000, mock=False)
    monkeypatch.setattr(
        main_module.mqtt_service, "publish_v3_run_control",
        lambda _device_id, **_kwargs: (True, 101),
    )
    monkeypatch.setattr(
        main_module.mqtt_service, "publish_v3_config",
        lambda _device_id, **_kwargs: (True, 102),
    )
    monkeypatch.setattr(
        main_module.mqtt_service, "publish_v3_history_query",
        lambda _device_id, **_kwargs: (True, 103),
    )
    client = TestClient(app)

    control = client.post("/api/devices/F407_1/control",
                          json={"action": "stop", "target": "audio"})
    assert control.status_code == 200
    assert control.json()["sequence"] == 101

    config = client.post("/api/devices/F407_1/config", json={
        "telemetry_period_ms": 5000,
        "vibration_threshold_mg": 250,
        "audio_threshold_pcm": 1200,
    })
    assert config.status_code == 200
    assert config.json()["config"]["vibration_odr_hz"] == 100

    history = client.post("/api/devices/F407_1/history/query", json={
        "record_type": 1, "limit": 25, "cursor": 7,
    })
    assert history.status_code == 200
    assert history.json()["sequence"] == 103


def test_v3_config_rejects_runtime_odr_change() -> None:
    db.upsert_device("F407_1", firmware_version="1.3.0", online=True,
                     uptime_ms=1000, mock=False)
    response = TestClient(app).post("/api/devices/F407_1/config", json={
        "vibration_odr_hz": 200,
    })
    assert response.status_code == 400


def test_mqtt_watchdog_rebuilds_disconnected_client(
    monkeypatch: pytest.MonkeyPatch,
) -> None:
    async def _broadcast(_: dict[str, object]) -> None:
        return None

    service = MqttService(settings, db, _broadcast)
    service._client = object()
    service.state.connected = False
    service._disconnected_monotonic = 10.0
    service._last_reconnect_attempt = 0.0
    restarted: list[str] = []

    monkeypatch.setattr("app.mqtt_service.time.monotonic", lambda: 30.0)
    monkeypatch.setattr(service, "restart", restarted.append)

    assert service.watchdog_tick(reconnect_interval_sec=10.0) is True
    assert restarted and "disconnected for 20 s" in restarted[0]
    assert service.watchdog_tick(reconnect_interval_sec=10.0) is False
