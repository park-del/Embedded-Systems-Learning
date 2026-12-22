"""工业网关 V3 二进制业务协议的严格编解码器。"""

from __future__ import annotations

import struct
from dataclasses import dataclass

MAGIC = b"\xff\xff"
VERSION = 3
HEADER = struct.Struct(">2sBBIIHH")
OVERHEAD = HEADER.size + 2
MAX_PAYLOAD = 1082

ACK_REQUIRED = 0x01
RESPONSE = 0x02
ERROR = 0x04
RETRANSMIT = 0x08
OFFLINE = 0x10
KNOWN_FLAGS = 0x1F

REGISTER = 0x8001
RUN_CONTROL = 0x8002
HEARTBEAT = 0x8003
TELEMETRY = 0x8004
CONFIG = 0x8005
VIBRATION_REQUEST = 0x8006
VIBRATION_CHUNK = 0x8007
VIBRATION_END = 0x8008
AUDIO_REQUEST = 0x8009
AUDIO_CHUNK = 0x800A
AUDIO_END = 0x800B
HISTORY_QUERY = 0x800C
HISTORY_DATA = 0x800D
ALARM = 0x800E
CAN_DATA = 0x800F
OTA_START = 0x8010
OTA_CHUNK = 0x8011
OTA_END = 0x8012
ACK = 0x8013
ERROR_FRAME = 0x8014
OFFLINE_PROGRESS = 0x8015
OFFLINE_COMPLETE = 0x8016
SIGNAL_SUMMARY = 0x8017
SIGNAL_CALIBRATION = 0x8018
DEFINED_COMMANDS = set(range(0x8001, 0x8019))

PCM_S16_BE = 1
# 10 s / 16 kHz mono PCM16 is sent in 300 chunks: 299 x 534 and 1 x 334 samples.
AUDIO_SAMPLES_PER_CHUNK = 534
REGISTER_STRUCT = struct.Struct(">BBHIII")
HEARTBEAT_STRUCT = struct.Struct(">IBBBBIi")
TELEMETRY_STRUCT = struct.Struct(">IHhHHIIIIIIIII")
RUN_CONTROL_STRUCT = struct.Struct(">BBH")
CONFIG_STRUCT = struct.Struct(">IHBBII")
VIBRATION_REQUEST_STRUCT = struct.Struct(">IIHBBI")
VIBRATION_CHUNK_HEADER = struct.Struct(">IHHHH")
VIBRATION_END_STRUCT = struct.Struct(">IIIII")
HISTORY_QUERY_STRUCT = struct.Struct(">QQBBHI")
HISTORY_DATA_HEADER = struct.Struct(">QQBBH")
ALARM_STRUCT = struct.Struct(">IIHBBii")
CAN_HEADER = struct.Struct(">IIBBH")
OTA_CHUNK_HEADER = struct.Struct(">III")
OTA_END_STRUCT = struct.Struct(">III32s")
OTA_MANIFEST_SIZE = 66
OFFLINE_QUERY_STRUCT = struct.Struct(">BBHQI")
OFFLINE_COMPLETE_STRUCT = struct.Struct(">BBHQQI")

RUN_START = 1
RUN_STOP = 2
RUN_RESET = 3
TARGET_SENSOR = 0x01
TARGET_AUDIO = 0x02
TARGET_NETWORK = 0x04
TARGET_ALL = 0xFF
# The v1.6.1 MCU uses an 814-byte payload budget for vibration chunks.
VIBRATION_MAX_SAMPLES = (814 - VIBRATION_CHUNK_HEADER.size) // 6
CAN_MAX_DATA_BYTES = 64
OTA_MAX_CHUNK_BYTES = 512 - OTA_CHUNK_HEADER.size


class V3ProtocolError(ValueError):
    """V3 帧结构、长度、命令或 CRC 不合法。"""


def crc16_ccitt_false(data: bytes, crc: int = 0xFFFF) -> int:
    for value in data:
        crc ^= value << 8
        for _ in range(8):
            crc = ((crc << 1) ^ 0x1021) & 0xFFFF if crc & 0x8000 else (crc << 1) & 0xFFFF
    return crc


@dataclass(frozen=True)
class Frame:
    flags: int
    device_id: int
    sequence: int
    command: int
    payload: bytes


def looks_like_v3_frame(data: bytes) -> bool:
    return len(data) >= OVERHEAD and data[:3] == MAGIC + bytes((VERSION,))


def encode_frame(frame: Frame) -> bytes:
    if frame.flags & ~KNOWN_FLAGS:
        raise V3ProtocolError("unknown flags")
    if frame.command not in DEFINED_COMMANDS:
        raise V3ProtocolError("unsupported command")
    if len(frame.payload) > MAX_PAYLOAD:
        raise V3ProtocolError("payload too large")
    raw = HEADER.pack(MAGIC, VERSION, frame.flags, frame.device_id, frame.sequence,
                      frame.command, len(frame.payload)) + frame.payload
    return raw + struct.pack(">H", crc16_ccitt_false(raw))


def decode_frame(data: bytes) -> Frame:
    if len(data) < OVERHEAD:
        raise V3ProtocolError("truncated frame")
    magic, version, flags, device_id, sequence, command, length = HEADER.unpack_from(data)
    if magic != MAGIC or version != VERSION:
        raise V3ProtocolError("bad magic or version")
    if flags & ~KNOWN_FLAGS or command not in DEFINED_COMMANDS:
        raise V3ProtocolError("unknown flags or command")
    if length > MAX_PAYLOAD or len(data) != OVERHEAD + length:
        raise V3ProtocolError("bad payload length")
    if struct.unpack_from(">H", data, len(data) - 2)[0] != crc16_ccitt_false(data[:-2]):
        raise V3ProtocolError("crc mismatch")
    return Frame(flags, device_id, sequence, command, data[HEADER.size:-2])


def encode_audio_request(capture_id: int, duration_ms: int, sample_rate_hz: int = 16000,
                         sample_format: int = PCM_S16_BE, channels: int = 1,
                         options: int = 0) -> bytes:
    return struct.pack(">IIIBBH", capture_id, duration_ms, sample_rate_hz,
                       sample_format, channels, options)


def decode_audio_request(payload: bytes) -> dict[str, int]:
    if len(payload) != 16:
        raise V3ProtocolError("bad audio request length")
    keys = ("capture_id", "duration_ms", "sample_rate_hz", "sample_format", "channels", "options")
    return dict(zip(keys, struct.unpack(">IIIBBH", payload), strict=True))


def decode_audio_chunk(payload: bytes) -> dict[str, int | bytes]:
    if len(payload) < 14:
        raise V3ProtocolError("truncated audio chunk")
    values = struct.unpack_from(">IHHHBBH", payload)
    sample_count = values[-1]
    pcm = payload[14:]
    if len(pcm) != sample_count * 2:
        raise V3ProtocolError("audio sample length mismatch")
    keys = ("capture_id", "packet_seq", "total_packets", "sample_rate_hz",
            "sample_format", "channels", "sample_count")
    result: dict[str, int | bytes] = dict(zip(keys, values, strict=True))
    result["pcm_be"] = pcm
    return result


def decode_audio_end(payload: bytes) -> dict[str, int]:
    if len(payload) != 20:
        raise V3ProtocolError("bad audio end length")
    keys = ("capture_id", "total_packets", "total_samples", "pcm_bytes", "pcm_crc32")
    return dict(zip(keys, struct.unpack(">IIIII", payload), strict=True))


def encode_ack(original_command: int, original_sequence: int, ack_type: int,
               result_code: int, object_id: int, packet_seq: int) -> bytes:
    return struct.pack(">HIBBQI", original_command, original_sequence, ack_type,
                       result_code, object_id, packet_seq)


def decode_ack(payload: bytes) -> dict[str, int]:
    if len(payload) != 20:
        raise V3ProtocolError("bad ack length")
    keys = ("original_command", "original_sequence", "ack_type", "result_code", "object_id", "packet_seq")
    return dict(zip(keys, struct.unpack(">HIBBQI", payload), strict=True))


def encode_error(original_command: int, original_sequence: int, error_code: int) -> bytes:
    return struct.pack(">HIH", original_command, original_sequence, error_code)


def decode_error(payload: bytes) -> dict[str, int]:
    if len(payload) != 8:
        raise V3ProtocolError("bad error length")
    keys = ("original_command", "original_sequence", "error_code")
    return dict(zip(keys, struct.unpack(">HIH", payload), strict=True))


def decode_register(payload: bytes) -> dict[str, int]:
    if len(payload) != REGISTER_STRUCT.size:
        raise V3ProtocolError("bad register length")
    keys = ("schema", "hardware_model", "capabilities", "firmware_version", "boot_id", "reset_reason")
    return dict(zip(keys, REGISTER_STRUCT.unpack(payload), strict=True))


def decode_heartbeat(payload: bytes) -> dict:
    if len(payload) not in (HEARTBEAT_STRUCT.size, HEARTBEAT_STRUCT.size + 84, HEARTBEAT_STRUCT.size + 172):
        raise V3ProtocolError("bad heartbeat length")
    keys = ("uptime_ms", "wifi_online", "mqtt_online", "audio_state", "reserved", "offline_records", "last_error")
    result = dict(zip(keys, HEARTBEAT_STRUCT.unpack(payload[:16]), strict=True))
    if len(payload) > 16:
        trailer = struct.unpack(">14I14H", payload[16:100])
        if trailer[0] != 0x44470108:
            raise V3ProtocolError("unsupported diagnostics schema/task count")
        fields = ("reset_reason", "boot_id", "offline_capacity_bytes", "offline_free_bytes",
                  "offline_overwritten", "fault_log_drops", "stale_mask", "log_drops",
                  "sensor_drops", "audio_pool_failures", "audio_queue_drops", "esp_reset_count",
                  "stack_low_mask", "stack_warning_words", "stack_critical_words", "log_queue_peak",
                  "sensor_queue_peak", "audio_pool_peak", "storage_ready")
        result.update(zip(fields, trailer[1:20], strict=True))
        result["stack_min_words"] = list(trailer[20:])
        result["diagnostics_schema"] = 1
    if len(payload) == 188:
        resource = struct.unpack(">22I", payload[100:])
        if resource[0] != 0x44520108:
            raise V3ProtocolError("unsupported resource diagnostics version")
        fields = ("heap_total", "heap_free", "heap_min", "task_count",
                  "dma_half_interrupts", "dma_full_interrupts", "watchdog_enabled",
                  "watchdog_timeout_ms", "watchdog_kicks", "audio_pool_used",
                  "audio_pool_count", "audio_pool_block_bytes", "cpu_usage_pct")
        result.update(zip(fields, resource[1:14], strict=True))
        result["stack_capacity_bytes"] = list(resource[14:22])
        result["resource_schema"] = 1
    return result


def decode_telemetry(payload: bytes) -> dict[str, int]:
    if len(payload) != TELEMETRY_STRUCT.size:
        raise V3ProtocolError("bad telemetry length")
    keys = ("timestamp_ms", "valid_mask", "temperature_centi_c", "humidity_centi_pct",
            "cpu_centi_pct", "vibration_x_mg", "vibration_y_mg", "vibration_z_mg",
            "vibration_total_mg", "vibration_peak_mg", "audio_rms_pcm", "audio_peak_pcm",
            "audio_samples", "fifo_overruns")
    return dict(zip(keys, TELEMETRY_STRUCT.unpack(payload), strict=True))


def encode_run_control(action: int, target_mask: int, options: int = 0) -> bytes:
    if action not in {RUN_START, RUN_STOP, RUN_RESET} or not 0 < target_mask <= 0xFF:
        raise V3ProtocolError("bad run control")
    return RUN_CONTROL_STRUCT.pack(action, target_mask, options)


def decode_run_control(payload: bytes) -> dict[str, int]:
    if len(payload) != RUN_CONTROL_STRUCT.size:
        raise V3ProtocolError("bad run control length")
    action, target_mask, options = RUN_CONTROL_STRUCT.unpack(payload)
    if action not in {RUN_START, RUN_STOP, RUN_RESET} or target_mask == 0:
        raise V3ProtocolError("bad run control")
    return {"action": action, "target_mask": target_mask, "options": options}


def encode_config(telemetry_period_ms: int, vibration_odr_hz: int,
                  vibration_watermark: int, flags: int,
                  vibration_threshold_mg: int, audio_threshold_pcm: int) -> bytes:
    return CONFIG_STRUCT.pack(telemetry_period_ms, vibration_odr_hz,
                              vibration_watermark, flags,
                              vibration_threshold_mg, audio_threshold_pcm)


def decode_config(payload: bytes) -> dict[str, int]:
    if len(payload) != CONFIG_STRUCT.size:
        raise V3ProtocolError("bad config length")
    keys = ("telemetry_period_ms", "vibration_odr_hz", "vibration_watermark", "flags",
            "vibration_threshold_mg", "audio_threshold_pcm")
    return dict(zip(keys, CONFIG_STRUCT.unpack(payload), strict=True))


def encode_vibration_request(capture_id: int, duration_ms: int, sample_rate_hz: int,
                             range_g: int, sample_format: int = 1, options: int = 0) -> bytes:
    return VIBRATION_REQUEST_STRUCT.pack(capture_id, duration_ms, sample_rate_hz,
                                         range_g, sample_format, options)


def decode_vibration_request(payload: bytes) -> dict[str, int]:
    if len(payload) != VIBRATION_REQUEST_STRUCT.size:
        raise V3ProtocolError("bad vibration request length")
    keys = ("capture_id", "duration_ms", "sample_rate_hz", "range_g", "sample_format", "options")
    return dict(zip(keys, VIBRATION_REQUEST_STRUCT.unpack(payload), strict=True))


def encode_vibration_chunk(capture_id: int, packet_seq: int, total_packets: int,
                           xyz_be: bytes, flags: int = 0) -> bytes:
    if len(xyz_be) % 6 or len(xyz_be) // 6 > VIBRATION_MAX_SAMPLES:
        raise V3ProtocolError("bad vibration sample data")
    sample_count = len(xyz_be) // 6
    return VIBRATION_CHUNK_HEADER.pack(capture_id, packet_seq, total_packets,
                                       sample_count, flags) + xyz_be


def decode_vibration_chunk(payload: bytes) -> dict[str, int | bytes]:
    if len(payload) < VIBRATION_CHUNK_HEADER.size:
        raise V3ProtocolError("truncated vibration chunk")
    capture_id, packet_seq, total_packets, sample_count, flags = VIBRATION_CHUNK_HEADER.unpack_from(payload)
    xyz_be = payload[VIBRATION_CHUNK_HEADER.size:]
    if sample_count > VIBRATION_MAX_SAMPLES or len(xyz_be) != sample_count * 6:
        raise V3ProtocolError("vibration sample length mismatch")
    return {"capture_id": capture_id, "packet_seq": packet_seq,
            "total_packets": total_packets, "sample_count": sample_count,
            "flags": flags, "xyz_be": xyz_be}


def decode_vibration_end(payload: bytes) -> dict[str, int]:
    if len(payload) != VIBRATION_END_STRUCT.size:
        raise V3ProtocolError("bad vibration end length")
    keys = ("capture_id", "total_packets", "total_samples", "data_bytes", "data_crc32")
    return dict(zip(keys, VIBRATION_END_STRUCT.unpack(payload), strict=True))


def encode_history_query(from_timestamp_ms: int, to_timestamp_ms: int, record_type: int,
                         flags: int = 0, limit: int = 0, cursor: int = 0) -> bytes:
    return HISTORY_QUERY_STRUCT.pack(from_timestamp_ms, to_timestamp_ms, record_type,
                                     flags, limit, cursor)


def decode_history_query(payload: bytes) -> dict[str, int]:
    if len(payload) != HISTORY_QUERY_STRUCT.size:
        raise V3ProtocolError("bad history query length")
    keys = ("from_timestamp_ms", "to_timestamp_ms", "record_type", "flags", "limit", "cursor")
    return dict(zip(keys, HISTORY_QUERY_STRUCT.unpack(payload), strict=True))


def encode_history_data(record_id: int, timestamp_ms: int, record_type: int,
                        flags: int, data: bytes) -> bytes:
    if len(data) > MAX_PAYLOAD - HISTORY_DATA_HEADER.size:
        raise V3ProtocolError("history data too large")
    return HISTORY_DATA_HEADER.pack(record_id, timestamp_ms, record_type, flags, len(data)) + data


def decode_history_data(payload: bytes) -> dict[str, int | bytes]:
    if len(payload) < HISTORY_DATA_HEADER.size:
        raise V3ProtocolError("truncated history data")
    record_id, timestamp_ms, record_type, flags, length = HISTORY_DATA_HEADER.unpack_from(payload)
    data = payload[HISTORY_DATA_HEADER.size:]
    if len(data) != length:
        raise V3ProtocolError("history data length mismatch")
    return {"record_id": record_id, "timestamp_ms": timestamp_ms,
            "record_type": record_type, "flags": flags, "data": data}


def encode_alarm(alarm_id: int, timestamp_ms: int, alarm_type: int, level: int,
                 state: int, value: int, threshold: int) -> bytes:
    return ALARM_STRUCT.pack(alarm_id, timestamp_ms, alarm_type, level, state, value, threshold)


def decode_alarm(payload: bytes) -> dict[str, int]:
    if len(payload) != ALARM_STRUCT.size:
        raise V3ProtocolError("bad alarm length")
    keys = ("alarm_id", "timestamp_ms", "alarm_type", "level", "state", "value", "threshold")
    return dict(zip(keys, ALARM_STRUCT.unpack(payload), strict=True))


def encode_can_data(timestamp_ms: int, can_id: int, flags: int, data: bytes) -> bytes:
    if len(data) > CAN_MAX_DATA_BYTES:
        raise V3ProtocolError("CAN payload too large")
    return CAN_HEADER.pack(timestamp_ms, can_id, flags, len(data), 0) + data


def decode_can_data(payload: bytes) -> dict[str, int | bytes]:
    if len(payload) < CAN_HEADER.size:
        raise V3ProtocolError("truncated CAN data")
    timestamp_ms, can_id, flags, length, reserved = CAN_HEADER.unpack_from(payload)
    data = payload[CAN_HEADER.size:]
    if reserved or length > CAN_MAX_DATA_BYTES or len(data) != length:
        raise V3ProtocolError("bad CAN data length")
    return {"timestamp_ms": timestamp_ms, "can_id": can_id, "flags": flags, "data": data}


def encode_ota_chunk(transfer_id: int, packet_seq: int, offset: int, data: bytes) -> bytes:
    if len(data) > OTA_MAX_CHUNK_BYTES:
        raise V3ProtocolError("OTA chunk too large")
    return OTA_CHUNK_HEADER.pack(transfer_id, packet_seq, offset) + data


def encode_ota_start(transfer_id: int, manifest: bytes) -> bytes:
    if len(manifest) != OTA_MANIFEST_SIZE:
        raise V3ProtocolError("OTA manifest must be 66 bytes")
    return struct.pack(">I", transfer_id) + manifest


def decode_ota_start(payload: bytes) -> dict[str, int | bytes]:
    if len(payload) != 4 + OTA_MANIFEST_SIZE:
        raise V3ProtocolError("bad OTA start length")
    return {"transfer_id": struct.unpack_from(">I", payload)[0], "manifest": payload[4:]}


def decode_ota_chunk(payload: bytes) -> dict[str, int | bytes]:
    if len(payload) < OTA_CHUNK_HEADER.size:
        raise V3ProtocolError("truncated OTA chunk")
    transfer_id, packet_seq, offset = OTA_CHUNK_HEADER.unpack_from(payload)
    return {"transfer_id": transfer_id, "packet_seq": packet_seq,
            "offset": offset, "data": payload[OTA_CHUNK_HEADER.size:]}


def encode_ota_end(transfer_id: int, firmware_size: int, firmware_crc32: int,
                   firmware_sha256: bytes) -> bytes:
    if len(firmware_sha256) != 32:
        raise V3ProtocolError("SHA-256 must be 32 bytes")
    return OTA_END_STRUCT.pack(transfer_id, firmware_size, firmware_crc32, firmware_sha256)


def decode_ota_end(payload: bytes) -> dict[str, int | bytes]:
    if len(payload) != OTA_END_STRUCT.size:
        raise V3ProtocolError("bad OTA end length")
    transfer_id, firmware_size, firmware_crc32, sha256 = OTA_END_STRUCT.unpack(payload)
    return {"transfer_id": transfer_id, "firmware_size": firmware_size,
            "firmware_crc32": firmware_crc32, "firmware_sha256": sha256}


def encode_offline_query(record_type: int, first_record_id: int, record_count: int,
                         flags: int = 0) -> bytes:
    return OFFLINE_QUERY_STRUCT.pack(record_type, flags, 0, first_record_id, record_count)


def decode_offline_query(payload: bytes) -> dict[str, int]:
    if len(payload) != OFFLINE_QUERY_STRUCT.size:
        raise V3ProtocolError("bad offline query length")
    record_type, flags, reserved, first_record_id, record_count = OFFLINE_QUERY_STRUCT.unpack(payload)
    if reserved:
        raise V3ProtocolError("offline query reserved field is nonzero")
    return {"record_type": record_type, "flags": flags,
            "first_record_id": first_record_id, "record_count": record_count}


def encode_offline_complete(record_type: int, result_code: int, confirmed_record_id: int,
                            next_record_id: int, missing_count: int) -> bytes:
    return OFFLINE_COMPLETE_STRUCT.pack(record_type, result_code, 0,
                                        confirmed_record_id, next_record_id, missing_count)


def decode_offline_complete(payload: bytes) -> dict[str, int]:
    if len(payload) != OFFLINE_COMPLETE_STRUCT.size:
        raise V3ProtocolError("bad offline complete length")
    record_type, result_code, reserved, confirmed, next_record, missing = OFFLINE_COMPLETE_STRUCT.unpack(payload)
    if reserved:
        raise V3ProtocolError("offline complete reserved field is nonzero")
    return {"record_type": record_type, "result_code": result_code,
            "confirmed_record_id": confirmed, "next_record_id": next_record,
            "missing_count": missing}
