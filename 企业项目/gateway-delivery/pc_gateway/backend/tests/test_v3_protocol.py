import struct

from app.v3_protocol import *


def test_crc_reference_vector() -> None:
    assert crc16_ccitt_false(b"123456789") == 0x29B1


def test_audio_request_frame_roundtrip() -> None:
    payload = encode_audio_request(0x10203040, 10000)
    raw = encode_frame(Frame(ACK_REQUIRED, 1, 7, AUDIO_REQUEST, payload))
    assert raw.hex().upper() == (
        "FFFF03010000000100000007800900101020304000002710"
        "00003E800101000098AC"
    )
    decoded = decode_frame(raw)
    assert decoded.device_id == 1
    assert decode_audio_request(decoded.payload)["capture_id"] == 0x10203040
    damaged = bytearray(raw)
    damaged[17] ^= 1
    try:
        decode_frame(bytes(damaged))
    except V3ProtocolError as exc:
        assert "crc" in str(exc)
    else:
        raise AssertionError("damaged frame accepted")


def test_audio_chunk_and_ack() -> None:
    pcm = bytes(range(256)) + bytes(range(224))
    payload = struct.pack(">IHHHBBH", 9, 1, 667, 16000, PCM_S16_BE, 1, 240) + pcm
    assert decode_audio_chunk(payload)["pcm_be"] == pcm
    assert decode_ack(encode_ack(AUDIO_CHUNK, 3, 1, 0, 9, 1))["packet_seq"] == 1


def test_400_sample_audio_frame_roundtrip() -> None:
    pcm = bytes(range(256)) * 3 + bytes(range(32))
    payload = struct.pack(">IHHHBBH", 9, 0, 400, 16000, PCM_S16_BE, 1, 400) + pcm
    raw = encode_frame(Frame(ACK_REQUIRED, 1, 7, AUDIO_CHUNK, payload))
    assert len(raw) == 832
    assert decode_audio_chunk(decode_frame(raw).payload)["pcm_be"] == pcm


def test_300_packet_audio_frame_and_short_tail_roundtrip() -> None:
    assert (160000 + AUDIO_SAMPLES_PER_CHUNK - 1) // AUDIO_SAMPLES_PER_CHUNK == 300
    for packet_seq, sample_count in ((0, 534), (299, 334)):
        pcm = bytes(range(256)) * (sample_count * 2 // 256) + bytes(range(sample_count * 2 % 256))
        payload = struct.pack(">IHHHBBH", 10, packet_seq, 300, 16000, PCM_S16_BE, 1, sample_count) + pcm
        raw = encode_frame(Frame(ACK_REQUIRED, 1, 8, AUDIO_CHUNK, payload))
        decoded = decode_audio_chunk(decode_frame(raw).payload)
        assert len(raw) == 18 + 14 + sample_count * 2
        assert decoded["packet_seq"] == packet_seq
        assert decoded["pcm_be"] == pcm


def test_reserved_command_payload_roundtrips() -> None:
    assert decode_run_control(encode_run_control(RUN_RESET, TARGET_ALL, 0x1234))["options"] == 0x1234
    config = encode_config(2000, 100, 16, 3, 250, 1200)
    assert decode_config(config)["vibration_odr_hz"] == 100

    xyz = struct.pack(">hhhhhh", 1, 2, 3, -1, -2, -3)
    vibration = decode_vibration_chunk(encode_vibration_chunk(9, 1, 2, xyz))
    assert vibration["sample_count"] == 2
    assert vibration["xyz_be"] == xyz

    history = decode_history_data(encode_history_data(0x1122334455667788, 123456, 2, 1, b"data"))
    assert history["record_id"] == 0x1122334455667788
    assert history["data"] == b"data"

    alarm = decode_alarm(encode_alarm(7, 123, 2, 3, 1, -20, 100))
    assert alarm["value"] == -20
    can = decode_can_data(encode_can_data(99, 0x18FF0102, 1, bytes(range(8))))
    assert can["can_id"] == 0x18FF0102

    ota = decode_ota_chunk(encode_ota_chunk(10, 2, 500, b"firmware"))
    assert ota["offset"] == 500
    assert ota["data"] == b"firmware"
    sha = bytes(range(32))
    assert decode_ota_end(encode_ota_end(10, 1000, 0x12345678, sha))["firmware_sha256"] == sha

    progress = decode_offline_query(encode_offline_query(2, 100, 5))
    assert progress["first_record_id"] == 100
    complete = decode_offline_complete(encode_offline_complete(2, 0, 100, 101, 0))
    assert complete["next_record_id"] == 101


def test_reserved_payload_limits_are_rejected() -> None:
    try:
        encode_vibration_chunk(1, 0, 1, bytes((VIBRATION_MAX_SAMPLES + 1) * 6))
    except V3ProtocolError:
        pass
    else:
        raise AssertionError("oversized vibration chunk accepted")

    try:
        decode_can_data(CAN_HEADER.pack(0, 0, 0, 65, 0) + bytes(65))
    except V3ProtocolError:
        pass
    else:
        raise AssertionError("oversized CAN frame accepted")
