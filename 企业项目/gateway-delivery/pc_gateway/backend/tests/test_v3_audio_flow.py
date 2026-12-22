from __future__ import annotations

import asyncio
import math
import struct
import wave
import zlib

from app.config import Settings
from app.database import Database
from app.mqtt_service import MqttService
from app.v3_protocol import (
    ACK_REQUIRED, AUDIO_CHUNK, AUDIO_END, Frame, PCM_S16_BE,
    decode_ack, decode_frame, encode_frame,
)


class _Info:
    rc = 0


class _Client:
    def __init__(self) -> None:
        self.published: list[tuple[str, bytes]] = []

    def publish(self, topic: str, payload: bytes, **_: object) -> _Info:
        self.published.append((topic, bytes(payload)))
        return _Info()


def test_v3_audio_chunks_are_verified_and_committed_as_wav(tmp_path) -> None:
    settings = Settings(
        audio_group_commit=False,
        data_dir=tmp_path,
        audio_dir=tmp_path / "audio",
        database_path=tmp_path / "gateway.sqlite3",
    )
    database = Database(settings.database_path)
    database.initialize()
    capture_id = 123456
    database.create_audio_capture(
        capture_id=str(capture_id), device_id="F407_1", duration_sec=1,
        mqtt_published=True,
    )

    async def _broadcast(_: dict[str, object]) -> None:
        await asyncio.sleep(0)

    service = MqttService(settings, database, _broadcast)
    client = _Client()
    service._client = client
    service.state.connected = True

    # One second of deterministic 16 kHz PCM16, encoded in normative big endian.
    pcm = b"".join(struct.pack(">h", int(1200 * math.sin(index / 17.0))) for index in range(16000))
    chunk_bytes = 240 * 2
    total = (len(pcm) + chunk_bytes - 1) // chunk_bytes
    sequence = 10
    for packet_seq in range(total):
        if packet_seq == 5:
            sequence += 1
            continue
        part = pcm[packet_seq * chunk_bytes:(packet_seq + 1) * chunk_bytes]
        payload = struct.pack(">IHHHBBH", capture_id, packet_seq, total, 16000,
                              PCM_S16_BE, 1, len(part) // 2) + part
        frame = encode_frame(Frame(ACK_REQUIRED, 1, sequence, AUDIO_CHUNK, payload))
        event = service._handle_v3_frame("F407_1", frame)
        assert event is not None
        sequence += 1

    end_payload = struct.pack(">IIIII", capture_id, total, 16000, len(pcm),
                              zlib.crc32(pcm) & 0xFFFFFFFF)
    end_frame = encode_frame(Frame(ACK_REQUIRED, 1, sequence, AUDIO_END, end_payload))
    assert service._handle_v3_frame("F407_1", end_frame) is None
    missing_ack = decode_ack(decode_frame(client.published[-1][1]).payload)
    assert missing_ack["result_code"] == 5
    assert missing_ack["packet_seq"] == 5
    assert database.get_audio_capture(str(capture_id))["status"] == "UPLOADING"

    missing_part = pcm[5 * chunk_bytes:6 * chunk_bytes]
    missing_payload = struct.pack(">IHHHBBH", capture_id, 5, total, 16000,
                                  PCM_S16_BE, 1, len(missing_part) // 2) + missing_part
    service._handle_v3_frame(
        "F407_1", encode_frame(Frame(ACK_REQUIRED, 1, sequence + 1,
                                     AUDIO_CHUNK, missing_payload))
    )
    event = service._handle_v3_frame("F407_1", end_frame)
    assert event is not None
    capture = database.get_audio_capture(str(capture_id))
    assert capture is not None and capture["status"] == "READY"
    with wave.open(capture["wav_path"], "rb") as wav_file:
        assert wav_file.getnframes() == 16000
        assert wav_file.getframerate() == 16000

    # Lost final ACK: the same END frame is accepted idempotently after chunk cleanup.
    duplicate = service._handle_v3_frame("F407_1", end_frame)
    assert duplicate is not None
    assert len(client.published) == total + 3
    first_ack = decode_ack(decode_frame(client.published[0][1]).payload)
    final_ack = decode_ack(decode_frame(client.published[-1][1]).payload)
    assert first_ack["ack_type"] == 1
    assert final_ack["ack_type"] == 0


def test_v3_audio_first_chunk_recovers_missing_backend_session(tmp_path) -> None:
    settings = Settings(
        audio_group_commit=False,
        data_dir=tmp_path,
        audio_dir=tmp_path / "audio",
        database_path=tmp_path / "gateway.sqlite3",
    )
    database = Database(settings.database_path)
    database.initialize()

    async def _broadcast(_: dict[str, object]) -> None:
        await asyncio.sleep(0)

    service = MqttService(settings, database, _broadcast)
    client = _Client()
    service._client = client
    service.state.connected = True
    capture_id = 987654
    pcm = b"\x00\x20" * 200
    payload = struct.pack(
        ">IHHHBBH", capture_id, 0, 80, 16000, PCM_S16_BE, 1, 200,
    ) + pcm
    event = service._handle_v3_frame(
        "F407_1", encode_frame(Frame(ACK_REQUIRED, 1, 1, AUDIO_CHUNK, payload))
    )

    assert event is not None
    capture = database.get_audio_capture(str(capture_id))
    assert capture is not None
    assert capture["device_id"] == "F407_1"
    assert capture["duration_sec"] == 1


def test_v3_audio_packet_zero_restarts_partial_upload_after_geometry_change(tmp_path) -> None:
    settings = Settings(
        audio_group_commit=False,
        data_dir=tmp_path,
        audio_dir=tmp_path / "audio",
        database_path=tmp_path / "gateway.sqlite3",
    )
    database = Database(settings.database_path)
    database.initialize()

    async def _broadcast(_: dict[str, object]) -> None:
        await asyncio.sleep(0)

    service = MqttService(settings, database, _broadcast)
    client = _Client()
    service._client = client
    service.state.connected = True
    capture_id = 0x10203040
    database.create_audio_capture(
        capture_id=str(capture_id), device_id="F407_1", duration_sec=10,
        sample_rate_hz=16000, sample_format="PCM_S16_BE", channels=1,
        mqtt_published=True,
    )

    old_dir = settings.audio_dir / f"{capture_id}_chunks"
    old_dir.mkdir(parents=True)
    (old_dir / "000000.pcm").write_bytes(b"\x00\x01" * 240)
    (old_dir / "000001.pcm").write_bytes(b"\x00\x02" * 240)

    pcm = b"\x00\x03" * 200
    payload = struct.pack(
        ">IHHHBBH", capture_id, 0, 800, 16000, PCM_S16_BE, 1, 200,
    ) + pcm
    service._handle_v3_frame(
        "F407_1", encode_frame(Frame(ACK_REQUIRED, 1, 99, AUDIO_CHUNK, payload))
    )

    assert (old_dir / "000000.pcm").read_bytes() == pcm
    assert not (old_dir / "000001.pcm").exists()
    capture = database.get_audio_capture(str(capture_id))
    assert capture is not None
    assert capture["status"] == "UPLOADING"
    assert capture["error_message"] == "已可靠接收分包 1/800"
    ack = decode_ack(decode_frame(client.published[-1][1]).payload)
    assert ack["object_id"] == capture_id
    assert ack["packet_seq"] == 0


def test_v143_recovery_uses_actual_chunk_samples(tmp_path) -> None:
    settings = Settings(audio_group_commit=False, data_dir=tmp_path, audio_dir=tmp_path / 'audio',
                        database_path=tmp_path / 'gateway.sqlite3')
    database = Database(settings.database_path)
    database.initialize()
    async def broadcast(_):
        pass
    service = MqttService(settings, database, broadcast)
    service._client = _Client()
    service.state.connected = True
    capture_id = 143224
    payload = struct.pack('>IHHHBBH', capture_id, 0, 715, 16000,
                          PCM_S16_BE, 1, 224) + b'\x00\x20' * 224
    service._handle_v3_frame('F407_1', encode_frame(Frame(ACK_REQUIRED, 1, 1, AUDIO_CHUNK, payload)))
    assert database.get_audio_capture(str(capture_id))['duration_sec'] == 10