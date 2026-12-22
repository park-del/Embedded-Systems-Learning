from __future__ import annotations

import struct

import pytest
from fastapi.testclient import TestClient

from app import main
from app.database import Database
from app.v3_protocol import (ACK_REQUIRED, HEARTBEAT, HISTORY_DATA, REGISTER, Frame,
                            V3ProtocolError, decode_ack, decode_frame, decode_heartbeat,
                            encode_frame, encode_history_data)
from test_v3_extended_flow import _service


def diagnostic_heartbeat() -> bytes:
    base = struct.pack(">IBBBB Ii", 12000, 1, 1, 0, 0, 7, 0)
    counters = [0x44470108, 17, 123, 13390080, 13200000, 5, 1, 0, 2, 3, 4, 5, 6, 4]
    gauges = [128, 64, 8, 9, 10, 1, 500, 300, 64, 400, 600, 250, 350, 200]
    return base + struct.pack(">14I14H", *counters, *gauges)


def test_heartbeat_extension_and_legacy() -> None:
    values = decode_heartbeat(diagnostic_heartbeat())
    assert values["offline_records"] == 7
    assert values["offline_free_bytes"] == 13200000
    assert values["stack_min_words"] == [500, 300, 64, 400, 600, 250, 350, 200]
    assert values["stack_warning_words"] == 128
    assert values["storage_ready"] == 1
    assert "stack_min_words" not in decode_heartbeat(diagnostic_heartbeat()[:16])
    for payload in (diagnostic_heartbeat()[:-1], diagnostic_heartbeat() + b"\0",
                    diagnostic_heartbeat()[:18] + b"\x02" + diagnostic_heartbeat()[19:]):
        with pytest.raises(V3ProtocolError):
            decode_heartbeat(payload)


def test_fault_durable_before_ack_duplicate_and_restart(tmp_path) -> None:
    service, database, client = _service(tmp_path)
    data = b"F\x01\x00\x06STACK task=Sensor remaining=256B"
    raw = encode_frame(Frame(ACK_REQUIRED | 0x10, 1, 100, HISTORY_DATA,
                            encode_history_data(55, 12000, 5, 3, data)))
    event = service._handle_v3_frame("F407_1", raw)
    assert event["type"] == "fault_log"
    assert decode_ack(decode_frame(client.published[-1][1]).payload)["result_code"] == 0
    service._handle_v3_frame("F407_1", raw)
    assert decode_ack(decode_frame(client.published[-1][1]).payload)["result_code"] == 1
    rebooted = Database(database.path)
    rebooted.initialize()
    logs = rebooted.list_fault_logs("F407_1", severity=3)
    assert logs["total"] == 1
    assert logs["items"][0]["event"] == "任务栈不足"
    assert logs["items"][0]["device_uptime_ms"] == 12000
    assert "256B" in logs["items"][0]["message"]
    published_count = len(client.published)
    for severity, timestamp, bad_data in ((2, 12000, data), (3, 12001, data), (3, 12000, b"changed")):
        with pytest.raises(V3ProtocolError, match="conflicting"):
            service._handle_v3_frame("F407_1", encode_frame(Frame(
                ACK_REQUIRED, 1, 101, HISTORY_DATA, encode_history_data(55, timestamp, 5, severity, bad_data))))
    assert len(client.published) == published_count


def test_diagnostics_persist_and_new_boot_clears_old_metrics(tmp_path) -> None:
    service, database, _ = _service(tmp_path)
    service._handle_v3_frame("F407_1", encode_frame(Frame(0, 1, 5, HEARTBEAT, diagnostic_heartbeat())))
    rebooted = Database(database.path)
    rebooted.initialize()
    diagnostics = rebooted.get_diagnostics("F407_1")
    assert diagnostics["reset_labels"] == ["独立看门狗", "上电/掉电复位"]
    assert diagnostics["sensor_drops"] == 3
    register = struct.pack(">BBHIII", 1, 1, 0, 0x01030200, 123, 17)
    service._handle_v3_frame("F407_1", encode_frame(Frame(1, 1, 6, REGISTER, register)))
    assert database.get_diagnostics("F407_1")["offline_overwritten"] == 5
    assert database.get_diagnostics("F407_1")["received_at"] == diagnostics["received_at"]
    register = struct.pack(">BBHIII", 1, 1, 0, 0x01030200, 124, 4)
    service._handle_v3_frame("F407_1", encode_frame(Frame(1, 1, 7, REGISTER, register)))
    assert "offline_overwritten" not in database.get_diagnostics("F407_1")
    assert database.get_diagnostics("F407_1")["reset_labels"] == ["软件复位"]


def test_registration_preserves_full_running_version(tmp_path) -> None:
    service, database, _ = _service(tmp_path)
    versions = []
    service.set_device_version_handler(lambda device, version: versions.append((device, version)))
    for packed, expected in ((0x01030200, "1.3.2.0"), (0x01030300, "1.3.3.0"), (0x01030301, "1.3.3.1")):
        registration = struct.pack(">BBHIII", 1, 1, 0, packed, 123, 0)
        event = service._handle_v3_frame("F407_1", encode_frame(Frame(1, 1, 1, REGISTER, registration)))
        assert event["payload"]["firmware_version"] == expected
        assert versions[-1] == ("F407_1", expected)


def test_fault_api_pagination_levels_isolation_and_reset_reason(tmp_path, monkeypatch) -> None:
    database = Database(tmp_path / "api.sqlite3")
    database.initialize()
    monkeypatch.setattr(main, "db", database)
    for device, count in (("F407_1", 45), ("F407_2", 3)):
        for index in range(1, count + 1):
            payload = b"F\x01\x00\x01BOOT reset reason=0x4" if index == 45 else b"example fault"
            database.insert_v3_record(device_id=device, command=HISTORY_DATA, object_id=index,
                                      record_type=5, flags=1 + index % 3, payload=payload)
    client = TestClient(main.app)
    first = client.get("/api/devices/F407_1/faults").json()
    second = client.get("/api/devices/F407_1/faults?page=2").json()
    assert first["total"] == 45
    assert first["items"][0]["record_id"] == 45
    assert first["items"][0]["reset_labels"] == ["软件复位"]
    assert first["items"][-1]["record_id"] == 26
    assert second["items"][0]["record_id"] == 25
    errors = client.get("/api/devices/F407_1/faults?severity=3&page_size=10").json()
    assert errors["total"] == 15
    assert all(item["severity"] == 3 for item in errors["items"])
    assert client.get("/api/devices/F407_2/faults").json()["total"] == 3
    assert client.get("/api/devices/missing/faults").json()["items"] == []
    assert client.get("/api/devices/missing/diagnostics").json()["diagnostics"] is None
    for query in ("page=0", "page_size=101", "severity=4", "severity=0", "page_size=-1"):
        assert client.get(f"/api/devices/F407_1/faults?{query}").status_code == 422
