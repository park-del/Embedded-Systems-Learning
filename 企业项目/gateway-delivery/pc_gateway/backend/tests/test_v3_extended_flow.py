from __future__ import annotations

import asyncio
import struct
import zlib

from app.config import Settings
from app.database import Database
from app.mqtt_service import MqttService
from app.signal_features import SIGNAL_CALIBRATION
from app import ota_protocol
from app.v3_protocol import (
    ACK,
    ACK_REQUIRED,
    ALARM,
    CAN_DATA,
    HISTORY_DATA,
    OFFLINE_COMPLETE,
    OFFLINE_PROGRESS,
    TELEMETRY,
    VIBRATION_CHUNK,
    VIBRATION_END,
    VIBRATION_REQUEST,
    Frame,
    decode_ack,
    decode_frame,
    decode_offline_complete,
    decode_vibration_request,
    encode_alarm,
    encode_ack,
    encode_can_data,
    encode_frame,
    encode_history_data,
    encode_offline_query,
)


class _Info:
    rc = 0

    def wait_for_publish(self, timeout: float | None = None) -> None:
        del timeout

    def is_published(self) -> bool:
        return True


class _Client:
    def __init__(self) -> None:
        self.published: list[tuple[str, bytes]] = []

    def publish(self, topic: str, payload: bytes, **_: object) -> _Info:
        self.published.append((topic, bytes(payload)))
        return _Info()

    def is_connected(self) -> bool:
        return True


def _service(tmp_path) -> tuple[MqttService, Database, _Client]:
    settings = Settings(data_dir=tmp_path, audio_dir=tmp_path / "audio",
                        database_path=tmp_path / "gateway.sqlite3")
    database = Database(settings.database_path)
    database.initialize()

    async def _broadcast(_: dict[str, object]) -> None:
        await asyncio.sleep(0)

    service = MqttService(settings, database, _broadcast)
    client = _Client()
    service._client = client
    service.state.connected = True
    return service, database, client


def test_signal_calibration_encodes_command_and_accepts_device_ack(tmp_path, monkeypatch):
    service, _, _ = _service(tmp_path)
    boot_id = 6655

    def publish(topic, raw):
        frame = decode_frame(raw)
        assert topic == "gateway/F407_1/down"
        assert (frame.command, frame.flags, frame.payload) == (
            SIGNAL_CALIBRATION, ACK_REQUIRED, struct.pack(">BBHI", 1, 1, 30, boot_id)
        )
        payload = encode_ack(frame.command, frame.sequence, 0, 0, boot_id, 0)
        service._handle_v3_frame("F407_1", encode_frame(Frame(0, 1, 42, ACK, payload)))
        return True

    monkeypatch.setattr(service, "_publish_confirmed", publish)
    assert service.start_signal_calibration("F407_1", boot_id, 30) == ("acknowledged", 0)


def test_vibration_history_alarm_can_and_offline_ack(tmp_path) -> None:
    service, database, client = _service(tmp_path)
    capture_id = 55
    # Build a firmware-sized packet directly, independently of the Python encoder.
    xyz_a = struct.pack(">hhh", 1, 2, 3) * 133
    xyz_b = struct.pack(">hhh", -1, -2, -3)

    for sequence, packet_seq, xyz in ((10, 0, xyz_a), (11, 1, xyz_b)):
        raw = encode_frame(Frame(
            ACK_REQUIRED, 1, sequence, VIBRATION_CHUNK,
            struct.pack(">IHHHH", capture_id, packet_seq, 2, len(xyz) // 6, 0) + xyz,
        ))
        assert service._handle_v3_frame("F407_1", raw) is not None

    combined = xyz_a + xyz_b
    end = struct.pack(">IIIII", capture_id, 2, len(combined) // 6, len(combined),
                      zlib.crc32(combined) & 0xFFFFFFFF)
    assert service._handle_v3_frame(
        "F407_1", encode_frame(Frame(ACK_REQUIRED, 1, 12, VIBRATION_END, end))
    ) is not None

    for record_id in range(90, 101):
        history_raw = encode_frame(Frame(
            ACK_REQUIRED | 0x10, 1, 13 + record_id, HISTORY_DATA,
            encode_history_data(record_id, 123456 + record_id, 2, 1, b"history"),
        ))
        assert service._handle_v3_frame("F407_1", history_raw) is not None

    alarm_raw = encode_frame(Frame(
        ACK_REQUIRED, 1, 14, ALARM, encode_alarm(9, 123500, 2, 3, 1, 800, 500),
    ))
    assert service._handle_v3_frame("F407_1", alarm_raw) is not None
    automatic_capture = database.get_audio_capture("9")
    assert automatic_capture is not None
    assert automatic_capture["status"] == "CAPTURING"
    assert automatic_capture["duration_sec"] == 10
    assert automatic_capture["sample_rate_hz"] == 16000

    alarm_clear_raw = encode_frame(Frame(
        ACK_REQUIRED, 1, 15, ALARM, encode_alarm(9, 133500, 2, 3, 0, 200, 500),
    ))
    assert service._handle_v3_frame("F407_1", alarm_clear_raw) is not None
    automatic_capture = database.get_audio_capture("9")
    assert automatic_capture is not None
    assert automatic_capture["status"] == "FAILED"
    assert "未生成完整 PCM" in automatic_capture["error_message"]

    can_raw = encode_frame(Frame(
        ACK_REQUIRED, 1, 15, CAN_DATA,
        encode_can_data(123600, 0x18FF0102, 1, bytes(range(8))),
    ))
    assert service._handle_v3_frame("F407_1", can_raw) is not None

    query_raw = encode_frame(Frame(
        ACK_REQUIRED, 1, 16, OFFLINE_PROGRESS, encode_offline_query(2, 90, 11),
    ))
    assert service._handle_v3_frame("F407_1", query_raw) is not None
    response = decode_frame(client.published[-1][1])
    assert response.command == OFFLINE_COMPLETE
    progress = decode_offline_complete(response.payload)
    assert progress["confirmed_record_id"] == 100
    assert progress["missing_count"] == 0

    vibration_ack = decode_ack(decode_frame(client.published[0][1]).payload)
    assert vibration_ack["ack_type"] == 1
    assert database.get_v3_confirmed_record_id("F407_1", 2) == 100


def test_offline_progress_stops_before_first_gap(tmp_path) -> None:
    service, database, client = _service(tmp_path)
    for record_id in (100, 101, 103, 104):
        database.insert_v3_record(
            device_id="F407_1", command=HISTORY_DATA, object_id=record_id,
            record_type=2, payload=b"saved",
        )

    query_raw = encode_frame(Frame(
        ACK_REQUIRED, 1, 40, OFFLINE_PROGRESS, encode_offline_query(2, 100, 5),
    ))
    assert service._handle_v3_frame("F407_1", query_raw) is not None
    progress = decode_offline_complete(decode_frame(client.published[-1][1]).payload)
    assert progress["confirmed_record_id"] == 101
    assert progress["next_record_id"] == 102
    assert progress["missing_count"] == 1


def test_v3_telemetry_maps_total_vibration_to_legacy_rms_field(tmp_path) -> None:
    service, _, _ = _service(tmp_path)
    payload = struct.pack(
        ">IHhHHIIIIIIIII",
        1234, 0xFFFF, 2500, 5000, 4200,
        6, 7, 8, 12, 20, 100, 140, 16000, 0,
    )
    event = service._handle_v3_frame(
        "F407_1", encode_frame(Frame(0, 1, 21, TELEMETRY, payload))
    )
    assert event is not None
    assert event["payload"]["noise_raw"] == 12
    assert event["payload"]["vibration_x_mg"] == 6


def test_conflicting_duplicate_history_is_rejected(tmp_path) -> None:
    service, _, _ = _service(tmp_path)
    first = encode_frame(Frame(ACK_REQUIRED, 1, 20, HISTORY_DATA,
                               encode_history_data(7, 1, 2, 0, b"one")))
    conflict = encode_frame(Frame(ACK_REQUIRED | 0x08, 1, 20, HISTORY_DATA,
                                  encode_history_data(7, 1, 2, 0, b"two")))
    assert service._handle_v3_frame("F407_1", first) is not None
    try:
        service._handle_v3_frame("F407_1", conflict)
    except Exception as exc:  # protocol callback converts this into an error at its boundary
        assert "conflicting duplicate" in str(exc)
    else:
        raise AssertionError("conflicting history record was accepted")


def test_ota_v1_session_is_carried_by_v3_commands(tmp_path) -> None:
    service, _, client = _service(tmp_path)
    firmware = bytes(range(64))
    manifest = ota_protocol.Manifest.build(
        device_model="STM32F407ZGT6",
        version=ota_protocol.ImageVersion(1, 2, 3, 4),
        firmware_size=len(firmware),
        firmware_sha256=__import__("hashlib").sha256(firmware).digest(),
        firmware_crc32=zlib.crc32(firmware) & 0xFFFFFFFF,
        chunk_size=len(firmware),
    )
    transfer_id = 77
    frames = [
        ota_protocol.encode_frame(ota_protocol.Cmd.START, transfer_id, 0, 0,
                                  ota_protocol.encode_manifest(manifest)),
        ota_protocol.encode_frame(ota_protocol.Cmd.DATA, transfer_id, 0, 0, firmware),
        ota_protocol.encode_frame(ota_protocol.Cmd.FINISH, transfer_id, 1, len(firmware)),
    ]
    uplink: list[bytes] = []
    service.set_ota_uplink(lambda _device, raw: not uplink.append(raw))
    assert service.publish_ota_down("F407_1", frames)

    wrapped = [decode_frame(raw) for _, raw in client.published]
    assert [item.command for item in wrapped] == [0x8010, 0x8011, 0x8012]

    start = wrapped[0]
    ack_payload = encode_ack(0x8010, start.sequence, 3, 0, transfer_id, 0)
    service._handle_v3_frame(
        "F407_1", encode_frame(Frame(0x02, 1, 999, 0x8013, ack_payload))
    )
    assert len(uplink) == 1
    restored = ota_protocol.decode_frame(uplink[0])
    assert restored.command == ota_protocol.Cmd.ACK
    restored_ack = ota_protocol.decode_ack(restored.payload)
    assert restored_ack.transfer_id == transfer_id
    assert restored_ack.committed_offset == 0


def test_vibration_capture_request_uses_v3_and_clears_on_ack(tmp_path) -> None:
    service, _, client = _service(tmp_path)
    published, sequence = service.publish_v3_vibration_capture(
        "F407_1", capture_id=321, duration_ms=10000,
    )
    assert published
    request = decode_frame(client.published[-1][1])
    assert request.command == VIBRATION_REQUEST
    assert request.sequence == sequence
    values = decode_vibration_request(request.payload)
    assert values == {
        "capture_id": 321,
        "duration_ms": 10000,
        "sample_rate_hz": 100,
        "range_g": 16,
        "sample_format": 1,
        "options": 0,
    }

    ack = encode_ack(VIBRATION_REQUEST, sequence, 0, 0, 321, 0)
    event = service._handle_v3_frame(
        "F407_1", encode_frame(Frame(0x02, 1, 99, 0x8013, ack))
    )
    assert event is not None and event["payload"]["accepted"] is True
    assert 321 not in service._vibration_commands
    assert service.get_vibration_command_state("F407_1", 321) == {
        "capture_id": 321,
        "device_id": "F407_1",
        "status": "CAPTURING",
        "result_code": 0,
        "error_message": "设备已确认采集命令",
    }


def test_vibration_capture_rejected_ack_exposes_failed_state(tmp_path) -> None:
    service, _, _ = _service(tmp_path)
    published, sequence = service.publish_v3_vibration_capture(
        "F407_1", capture_id=654, duration_ms=5000,
    )
    assert published

    ack = encode_ack(VIBRATION_REQUEST, sequence, 0, 2, 654, 0)
    event = service._handle_v3_frame(
        "F407_1", encode_frame(Frame(0x02, 1, 100, 0x8013, ack))
    )

    assert event is not None and event["payload"]["accepted"] is False
    state = service.get_vibration_command_state("F407_1", 654)
    assert state is not None
    assert state["status"] == "FAILED"
    assert state["result_code"] == 2
