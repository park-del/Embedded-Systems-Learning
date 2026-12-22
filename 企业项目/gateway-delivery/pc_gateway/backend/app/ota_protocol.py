"""PC 侧 OTA V1 二进制协议编解码。

本模块是 `App/Core/gw_ota_protocol.c` 的**逐字节镜像**。存在的唯一理由是：
设备侧固件已经定型并按此格式收发，PC 端任何一处字节偏移写错都会表现为
"设备静默拒绝、现象无法反推"，所以这里不允许"差不多对齐"，只允许完全一致。

对齐清单（改任何一项前请先看 C 侧同名常量）：

- 帧：``Magic(2) Version(1) Type(1) TransferID(4) Seq(4) Offset(4) PayloadLen(2)
  Payload(N) CRC32(4)``，固定开销 22 字节，全部大端序。
- CRC32/IEEE：init ``0xFFFFFFFF``、反射多项式 ``0xEDB88320``、输出异或
  ``0xFFFFFFFF`` —— 即标准 ``zlib.crc32``，与 ``gw_crc.c`` 一致。
- manifest 66 字节布局：model@0(16) ver@16(4) size@20(4) chunk@24(2)
  total_chunks@26(4) sha256@30(32) crc32@62(4)。
- ACK 17 字节：transfer@0 acked_seq@4 next_seq@8 committed@12 result@16。
- STATUS 18 字节：transfer@0 phase@4 result@5 committed@6 size@10 version@14。
- INSTALL 4 字节：image_version@0。
- BOOT_CONFIRM 5 字节：image_version@0 trial_attempts@4。
- ``image_version`` 是 4 字节版本号的**大端打包**（见 ``gw_ota_storage.c`` 的
  ``pack_version``），不是独立的整数，两端必须用同一函数生成。

本模块不依赖 FastAPI / paho / SQLite，可直接单元测试。
"""

from __future__ import annotations

import struct
import zlib
from dataclasses import dataclass, field
from enum import IntEnum
from typing import Final

# --------------------------------------------------------------------------
# 常量：与 gw_ota_protocol.h / gw_ota_layout.h 一一对应
# --------------------------------------------------------------------------

MAGIC: Final[bytes] = b"\xA5\x5A"
PROTOCOL_VERSION: Final[int] = 0x01

FRAME_HEADER_SIZE: Final[int] = 18
FRAME_OVERHEAD: Final[int] = 22
MAX_PAYLOAD: Final[int] = 1024
MAX_FRAME: Final[int] = FRAME_OVERHEAD + MAX_PAYLOAD

DEVICE_MODEL_SIZE: Final[int] = 16
VERSION_SIZE: Final[int] = 4
MANIFEST_PAYLOAD_SIZE: Final[int] = 66
ACK_PAYLOAD_SIZE: Final[int] = 17
STATUS_PAYLOAD_SIZE: Final[int] = 18
INSTALL_PAYLOAD_SIZE: Final[int] = 4
BOOT_CONFIRM_PAYLOAD_SIZE: Final[int] = 5

MIN_FIRMWARE_SIZE: Final[int] = 1
MAX_FIRMWARE_SIZE: Final[int] = 0x000F0000
MIN_CHUNK_SIZE: Final[int] = 1
MAX_CHUNK_SIZE: Final[int] = MAX_PAYLOAD

#: ESP8266 RX 环形缓冲当前只有 512 B，MQTT URC 还包含主题、协议头和 OTA 22 B
#: 帧开销。首版默认 256 B，确保一条 OTA_DATA 能完整落在单条 URC 内；提高块大小
#: 前必须先完成目标 AT 固件的缓冲上限和分片压力测试。
DEFAULT_CHUNK_SIZE: Final[int] = 256


class Cmd(IntEnum):
    """消息类型码，与设计书 4.2 一致。"""

    START = 0x01
    DATA = 0x02
    FINISH = 0x03
    CANCEL = 0x04
    QUERY = 0x05
    INSTALL = 0x06
    ACK = 0x81
    STATUS = 0x82
    BOOT_CONFIRM = 0x83


class Result(IntEnum):
    """ACK/NACK 结果码，语义见设计书 4.5。"""

    OK = 0
    DUPLICATE = 1
    NACK_CRC = 2
    NACK_SEQUENCE = 3
    NACK_FLASH = 4
    NACK_BUSY = 5
    NACK_SESSION = 6
    NACK_RANGE = 7
    NACK_METADATA = 8
    NACK_HASH = 9
    NACK_STATE = 10
    NACK_BAD_FRAME = 11
    NACK_CONFLICT = 12


class Phase(IntEnum):
    """设备状态阶段，与 gw_ota_protocol.h 的 gw_ota_phase_t 一致。"""

    EMPTY = 0
    RECEIVING = 1
    PAUSED = 2
    VERIFYING = 3
    READY = 4
    INSTALLING = 5
    PENDING_CONFIRM = 6
    CONFIRMED = 7
    RECOVERING = 8
    FAILED = 9


PHASE_LABELS: Final[dict[int, str]] = {
    Phase.EMPTY: "空闲",
    Phase.RECEIVING: "下载中",
    Phase.PAUSED: "已暂停",
    Phase.VERIFYING: "校验中",
    Phase.READY: "已就绪待安装",
    Phase.INSTALLING: "重启安装中",
    Phase.PENDING_CONFIRM: "等待自检确认",
    Phase.CONFIRMED: "已确认成功",
    Phase.RECOVERING: "回滚恢复中",
    Phase.FAILED: "失败",
}

RESULT_LABELS: Final[dict[int, str]] = {
    Result.OK: "OK",
    Result.DUPLICATE: "重复块已确认",
    Result.NACK_CRC: "帧 CRC 错误",
    Result.NACK_SEQUENCE: "序号不连续",
    Result.NACK_FLASH: "Flash 写入/读回失败",
    Result.NACK_BUSY: "设备忙",
    Result.NACK_SESSION: "会话或镜像元数据不匹配",
    Result.NACK_RANGE: "长度或偏移越界",
    Result.NACK_METADATA: "元数据不可接受",
    Result.NACK_HASH: "整镜像哈希不符",
    Result.NACK_STATE: "当前状态不允许该操作",
    Result.NACK_BAD_FRAME: "帧结构非法",
    Result.NACK_CONFLICT: "同序号内容冲突",
}

VALID_COMMANDS: Final[frozenset[int]] = frozenset(int(c) for c in Cmd)

#: MCU -> PC 方向：下行主题收到这些类型说明两端主题配反了，必须静默丢弃。
UPLINK_COMMANDS: Final[frozenset[int]] = frozenset(
    {int(Cmd.ACK), int(Cmd.STATUS), int(Cmd.BOOT_CONFIRM)}
)


# --------------------------------------------------------------------------
# 异常
# --------------------------------------------------------------------------


class OtaProtocolError(Exception):
    """协议层解码失败。

    ``reason`` 使用稳定的字符串常量，供上层区分"不是本协议帧"（应静默丢弃）
    与"是本协议帧但内容非法"（应回 NACK_BAD_FRAME）——这是设计书 5.1 明确要求
    的处理差异，用异常消息字符串去匹配是不可靠的。
    """

    TOO_SHORT = "too_short"
    TOO_LONG = "too_long"
    BAD_MAGIC = "bad_magic"
    BAD_VERSION = "bad_version"
    BAD_TYPE = "bad_type"
    BAD_LENGTH = "bad_length"
    BAD_CRC = "bad_crc"
    BAD_PAYLOAD = "bad_payload"

    def __init__(self, reason: str, detail: str = "") -> None:
        self.reason = reason
        self.detail = detail
        super().__init__(f"{reason}{': ' + detail if detail else ''}")


# --------------------------------------------------------------------------
# CRC32
# --------------------------------------------------------------------------


def crc32_ieee(data: bytes) -> int:
    """IEEE CRC32，与 C 侧 ``gw_crc32`` 完全一致。

    C 侧手写的是 reflected 多项式 0xEDB88320 + init/xorout 全 1，
    即标准 CRC-32/ISO-HDLC，Python 的 ``zlib.crc32`` 就是同一算法。
    这里刻意不自己实现位循环：``zlib`` 是 C 实现，避免两套实现漂移。
    """

    return zlib.crc32(data) & 0xFFFFFFFF


# --------------------------------------------------------------------------
# 数据结构
# --------------------------------------------------------------------------


@dataclass(frozen=True)
class Frame:
    """解码后的帧视图。``payload`` 为不可变 bytes。"""

    type: int
    transfer_id: int
    seq: int
    offset: int
    payload: bytes

    @property
    def payload_length(self) -> int:
        return len(self.payload)

    @property
    def command(self) -> Cmd | None:
        try:
            return Cmd(self.type)
        except ValueError:
            return None


@dataclass(frozen=True)
class ImageVersion:
    """结构化版本号 major/minor/patch/build。

    设计书 4.4 明确禁止"仅比较不终止的字符串"，所以版本号在 Python 侧也必须是
    四个独立整数字段；``packed`` 是发给设备的 u32 形态。
    """

    major: int
    minor: int
    patch: int
    build: int

    def __post_init__(self) -> None:
        for name in ("major", "minor", "patch", "build"):
            value = getattr(self, name)
            if not 0 <= int(value) <= 0xFF:
                raise ValueError(f"版本字段 {name} 必须在 0..255 之间，得到 {value}")

    @property
    def packed(self) -> int:
        """大端打包为 u32，与 ``gw_ota_storage.c`` 的 ``pack_version`` 一致。"""
        return (
            (self.major << 24) | (self.minor << 16) | (self.patch << 8) | self.build
        )

    @classmethod
    def from_packed(cls, packed: int) -> "ImageVersion":
        packed &= 0xFFFFFFFF
        return cls(
            major=(packed >> 24) & 0xFF,
            minor=(packed >> 16) & 0xFF,
            patch=(packed >> 8) & 0xFF,
            build=packed & 0xFF,
        )

    def __str__(self) -> str:
        return f"{self.major}.{self.minor}.{self.patch}.{self.build}"


@dataclass(frozen=True)
class Manifest:
    """OTA_START 元数据。"""

    device_model: str
    version: ImageVersion
    firmware_size: int
    chunk_size: int
    total_chunks: int
    firmware_sha256: bytes
    firmware_crc32: int

    @classmethod
    def build(
        cls,
        *,
        device_model: str,
        version: ImageVersion,
        firmware_size: int,
        firmware_sha256: bytes,
        firmware_crc32: int,
        chunk_size: int = DEFAULT_CHUNK_SIZE,
    ) -> "Manifest":
        """按固件长度与块大小推导 total_chunks，避免调用方手算不一致。"""
        if chunk_size < MIN_CHUNK_SIZE or chunk_size > MAX_CHUNK_SIZE:
            raise ValueError(f"chunk_size 必须在 {MIN_CHUNK_SIZE}..{MAX_CHUNK_SIZE}")
        total_chunks = (firmware_size + chunk_size - 1) // chunk_size
        return cls(
            device_model=device_model,
            version=version,
            firmware_size=firmware_size,
            chunk_size=chunk_size,
            total_chunks=total_chunks,
            firmware_sha256=firmware_sha256,
            firmware_crc32=firmware_crc32,
        )


@dataclass(frozen=True)
class Ack:
    """MCU -> PC 业务确认。"""

    transfer_id: int
    acked_seq: int
    next_expected_seq: int
    committed_offset: int
    result_code: int

    @property
    def ok(self) -> bool:
        return self.result_code in (Result.OK, Result.DUPLICATE)

    @property
    def result_label(self) -> str:
        return RESULT_LABELS.get(self.result_code, f"未知结果码 {self.result_code}")


@dataclass(frozen=True)
class StatusReport:
    """MCU -> PC 状态上报。"""

    transfer_id: int
    phase: int
    result_code: int
    committed_offset: int
    firmware_size: int
    image_version: int

    @property
    def phase_label(self) -> str:
        return PHASE_LABELS.get(self.phase, f"未知阶段 {self.phase}")

    @property
    def version(self) -> ImageVersion:
        return ImageVersion.from_packed(self.image_version)


@dataclass(frozen=True)
class BootConfirm:
    """MCU -> PC 新镜像试运行自检确认。"""

    image_version: int
    trial_attempts: int

    @property
    def version(self) -> ImageVersion:
        return ImageVersion.from_packed(self.image_version)


# --------------------------------------------------------------------------
# 帧编解码
# --------------------------------------------------------------------------


def looks_like_frame(buffer: bytes, offset: int = 0) -> bool:
    """判断一段字节是否"像"本协议帧。

    只检查长度、Magic、版本——与 C 侧 ``gw_ota_transport_looks_like_frame`` 一致。
    用于同一主题上混杂 JSON 文本与二进制帧时做分流：返回 False 应静默丢弃，
    绝不能让无关消息触发一次回包，否则订阅主题上每条消息都会被放大成回包。
    """

    if buffer is None or len(buffer) - offset < FRAME_HEADER_SIZE:
        return False
    if buffer[offset : offset + 2] != MAGIC:
        return False
    return buffer[offset + 2] == PROTOCOL_VERSION


def encode_frame(
    cmd: int,
    transfer_id: int,
    seq: int,
    frame_offset: int,
    payload: bytes = b"",
) -> bytes:
    """编码一个完整帧（含 CRC）。字段校验与 C 侧 ``gw_ota_protocol_encode`` 一致。"""

    if cmd not in VALID_COMMANDS:
        raise OtaProtocolError(OtaProtocolError.BAD_TYPE, f"未知命令码 0x{cmd:02X}")
    if len(payload) > MAX_PAYLOAD:
        raise OtaProtocolError(
            OtaProtocolError.BAD_PAYLOAD, f"载荷 {len(payload)} 超过 {MAX_PAYLOAD}"
        )
    for name, value in (
        ("transfer_id", transfer_id),
        ("seq", seq),
        ("offset", frame_offset),
    ):
        if not 0 <= int(value) <= 0xFFFFFFFF:
            raise OtaProtocolError(
                OtaProtocolError.BAD_PAYLOAD, f"{name} 超出 u32 范围：{value}"
            )

    header = struct.pack(
        ">2sBBIIIH",
        MAGIC,
        PROTOCOL_VERSION,
        cmd,
        int(transfer_id),
        int(seq),
        int(frame_offset),
        len(payload),
    )
    body = header + payload
    return body + struct.pack(">I", crc32_ieee(body))


def decode_frame(buffer: bytes) -> Frame:
    """解码一个帧，校验顺序与 C 侧 ``gw_ota_protocol_decode`` 严格一致。

    严格按 C 的顺序做检查很重要：C 的返回码决定了设备回哪个 NACK，PC 端若用
    不同顺序，同一段坏字节会在两端得到不同结论，联调时无法对齐。
    """

    length = len(buffer)
    if length < FRAME_OVERHEAD:
        raise OtaProtocolError(OtaProtocolError.TOO_SHORT, f"长度 {length}")
    if length > MAX_FRAME:
        raise OtaProtocolError(OtaProtocolError.TOO_LONG, f"长度 {length}")
    if buffer[0:2] != MAGIC:
        raise OtaProtocolError(OtaProtocolError.BAD_MAGIC, buffer[0:2].hex())
    if buffer[2] != PROTOCOL_VERSION:
        raise OtaProtocolError(OtaProtocolError.BAD_VERSION, f"版本 0x{buffer[2]:02X}")
    if buffer[3] not in VALID_COMMANDS:
        raise OtaProtocolError(OtaProtocolError.BAD_TYPE, f"类型 0x{buffer[3]:02X}")

    payload_length = struct.unpack_from(">H", buffer, 16)[0]
    if payload_length > MAX_PAYLOAD:
        raise OtaProtocolError(
            OtaProtocolError.TOO_LONG, f"声明载荷 {payload_length}"
        )
    # 真实字节长度必须与字段自洽，否则就是伪造长度试图越界读取。
    if FRAME_OVERHEAD + payload_length != length:
        raise OtaProtocolError(
            OtaProtocolError.BAD_LENGTH,
            f"声明载荷 {payload_length} 与实际长度 {length} 不符",
        )

    expected_crc = struct.unpack_from(">I", buffer, length - 4)[0]
    actual_crc = crc32_ieee(bytes(buffer[: length - 4]))
    if expected_crc != actual_crc:
        raise OtaProtocolError(
            OtaProtocolError.BAD_CRC,
            f"期望 0x{expected_crc:08X} 实际 0x{actual_crc:08X}",
        )

    return Frame(
        type=buffer[3],
        transfer_id=struct.unpack_from(">I", buffer, 4)[0],
        seq=struct.unpack_from(">I", buffer, 8)[0],
        offset=struct.unpack_from(">I", buffer, 12)[0],
        payload=bytes(buffer[FRAME_HEADER_SIZE:length - 4]),
    )


def peek_transfer_id(buffer: bytes) -> int:
    """从原始帧头尽力取 transfer_id；长度不足返回 0。

    与 C 侧 ``peek_transfer_id`` 一致：帧已损坏但帧头还在时，回 NACK_BAD_FRAME
    仍要带上会话号，服务器才能知道该给哪个作业记账。
    """

    if len(buffer) < FRAME_HEADER_SIZE:
        return 0
    return struct.unpack_from(">I", buffer, 4)[0]


# --------------------------------------------------------------------------
# 命令载荷编解码
# --------------------------------------------------------------------------


def encode_manifest(manifest: Manifest) -> bytes:
    """编码 OTA_START 载荷（66 字节）。"""

    model_bytes = manifest.device_model.encode("utf-8")
    if len(model_bytes) > DEVICE_MODEL_SIZE - 1:
        # C 侧 device_model 是 char[16]，且解码后强制 [15]='\0'，
        # 因此可用字符最多 15 个；超出直接拒绝，不做静默截断。
        raise OtaProtocolError(
            OtaProtocolError.BAD_PAYLOAD,
            f"device_model 最多 {DEVICE_MODEL_SIZE - 1} 字节，得到 {len(model_bytes)}",
        )
    sha = bytes(manifest.firmware_sha256)
    if len(sha) != 32:
        raise OtaProtocolError(
            OtaProtocolError.BAD_PAYLOAD, f"firmware_sha256 必须 32 字节，得到 {len(sha)}"
        )

    out = bytearray(MANIFEST_PAYLOAD_SIZE)
    out[0 : len(model_bytes)] = model_bytes
    out[16:20] = bytes(
        [
            manifest.version.major,
            manifest.version.minor,
            manifest.version.patch,
            manifest.version.build,
        ]
    )
    struct.pack_into(">I", out, 20, manifest.firmware_size)
    struct.pack_into(">H", out, 24, manifest.chunk_size)
    struct.pack_into(">I", out, 26, manifest.total_chunks)
    out[30:62] = sha
    struct.pack_into(">I", out, 62, manifest.firmware_crc32)
    return bytes(out)


def decode_manifest(payload: bytes) -> Manifest:
    """解码 OTA_START 载荷；长度必须严格等于 66。"""

    if len(payload) != MANIFEST_PAYLOAD_SIZE:
        raise OtaProtocolError(
            OtaProtocolError.BAD_LENGTH,
            f"manifest 必须 {MANIFEST_PAYLOAD_SIZE} 字节，得到 {len(payload)}",
        )
    model_raw = bytes(payload[0:DEVICE_MODEL_SIZE])
    model = model_raw.split(b"\x00", 1)[0].decode("utf-8", errors="replace")
    return Manifest(
        device_model=model,
        version=ImageVersion(*payload[16:20]),
        firmware_size=struct.unpack_from(">I", payload, 20)[0],
        chunk_size=struct.unpack_from(">H", payload, 24)[0],
        total_chunks=struct.unpack_from(">I", payload, 26)[0],
        firmware_sha256=bytes(payload[30:62]),
        firmware_crc32=struct.unpack_from(">I", payload, 62)[0],
    )


def validate_manifest(
    manifest: Manifest, expected_device_model: str | None = None
) -> None:
    """字段范围与兼容性校验，规则与 C 侧 ``gw_ota_manifest_validate`` 一致。"""

    if not MIN_FIRMWARE_SIZE <= manifest.firmware_size <= MAX_FIRMWARE_SIZE:
        raise OtaProtocolError(
            OtaProtocolError.BAD_PAYLOAD,
            f"firmware_size {manifest.firmware_size} 超出 [{MIN_FIRMWARE_SIZE}, {MAX_FIRMWARE_SIZE}]",
        )
    if not MIN_CHUNK_SIZE <= manifest.chunk_size <= MAX_CHUNK_SIZE:
        raise OtaProtocolError(
            OtaProtocolError.BAD_PAYLOAD,
            f"chunk_size {manifest.chunk_size} 超出 [{MIN_CHUNK_SIZE}, {MAX_CHUNK_SIZE}]",
        )
    expected_chunks = (manifest.firmware_size + manifest.chunk_size - 1) // manifest.chunk_size
    if manifest.total_chunks != expected_chunks:
        raise OtaProtocolError(
            OtaProtocolError.BAD_PAYLOAD,
            f"total_chunks {manifest.total_chunks} 应为 {expected_chunks}",
        )
    if not manifest.device_model:
        raise OtaProtocolError(OtaProtocolError.BAD_PAYLOAD, "device_model 为空")
    if (
        expected_device_model is not None
        and manifest.device_model != expected_device_model
    ):
        raise OtaProtocolError(
            OtaProtocolError.BAD_PAYLOAD,
            f"device_model '{manifest.device_model}' 与本机 '{expected_device_model}' 不匹配",
        )


def encode_ack(ack: Ack) -> bytes:
    """编码 OTA_ACK 载荷（17 字节）。"""

    return struct.pack(
        ">IIIIB",
        ack.transfer_id,
        ack.acked_seq,
        ack.next_expected_seq,
        ack.committed_offset,
        ack.result_code,
    )


def decode_ack(payload: bytes) -> Ack:
    """解码 OTA_ACK 载荷；长度必须严格等于 17。"""

    if len(payload) != ACK_PAYLOAD_SIZE:
        raise OtaProtocolError(
            OtaProtocolError.BAD_LENGTH,
            f"ack 必须 {ACK_PAYLOAD_SIZE} 字节，得到 {len(payload)}",
        )
    transfer_id, acked_seq, next_seq, committed, result = struct.unpack(">IIIIB", payload)
    return Ack(transfer_id, acked_seq, next_seq, committed, result)


def encode_status(report: StatusReport) -> bytes:
    """编码 OTA_STATUS 载荷（18 字节）。"""

    return struct.pack(
        ">IBBIII",
        report.transfer_id,
        report.phase,
        report.result_code,
        report.committed_offset,
        report.firmware_size,
        report.image_version,
    )


def decode_status(payload: bytes) -> StatusReport:
    """解码 OTA_STATUS 载荷；长度必须严格等于 18。"""

    if len(payload) != STATUS_PAYLOAD_SIZE:
        raise OtaProtocolError(
            OtaProtocolError.BAD_LENGTH,
            f"status 必须 {STATUS_PAYLOAD_SIZE} 字节，得到 {len(payload)}",
        )
    transfer_id, phase, result, committed, size, version = struct.unpack(">IBBIII", payload)
    return StatusReport(transfer_id, phase, result, committed, size, version)


def encode_install_request(image_version: int) -> bytes:
    """编码 OTA_INSTALL 载荷（4 字节）。"""

    if not 0 <= int(image_version) <= 0xFFFFFFFF:
        raise OtaProtocolError(
            OtaProtocolError.BAD_PAYLOAD, f"image_version 超出 u32：{image_version}"
        )
    return struct.pack(">I", int(image_version))


def decode_install_request(payload: bytes) -> int:
    """解码 OTA_INSTALL 载荷，返回 image_version；长度必须严格等于 4。"""

    if len(payload) != INSTALL_PAYLOAD_SIZE:
        raise OtaProtocolError(
            OtaProtocolError.BAD_LENGTH,
            f"install 必须 {INSTALL_PAYLOAD_SIZE} 字节，得到 {len(payload)}",
        )
    return struct.unpack(">I", payload)[0]


def decode_boot_confirm(payload: bytes) -> BootConfirm:
    """解码 OTA_BOOT_CONFIRM 载荷；长度必须严格等于 5。"""

    if len(payload) != BOOT_CONFIRM_PAYLOAD_SIZE:
        raise OtaProtocolError(
            OtaProtocolError.BAD_LENGTH,
            f"boot_confirm 必须 {BOOT_CONFIRM_PAYLOAD_SIZE} 字节，得到 {len(payload)}",
        )
    image_version, trial_attempts = struct.unpack(">IB", payload)
    return BootConfirm(image_version, trial_attempts)


def encode_boot_confirm(confirm: BootConfirm) -> bytes:
    """编码 OTA_BOOT_CONFIRM 载荷（5 字节）。仅供 mock 设备与测试使用。"""

    return struct.pack(">IB", confirm.image_version, confirm.trial_attempts)


__all__ = [
    "MAGIC",
    "PROTOCOL_VERSION",
    "FRAME_HEADER_SIZE",
    "FRAME_OVERHEAD",
    "MAX_PAYLOAD",
    "MAX_FRAME",
    "MANIFEST_PAYLOAD_SIZE",
    "ACK_PAYLOAD_SIZE",
    "STATUS_PAYLOAD_SIZE",
    "INSTALL_PAYLOAD_SIZE",
    "BOOT_CONFIRM_PAYLOAD_SIZE",
    "MIN_FIRMWARE_SIZE",
    "MAX_FIRMWARE_SIZE",
    "DEFAULT_CHUNK_SIZE",
    "Cmd",
    "Result",
    "Phase",
    "PHASE_LABELS",
    "RESULT_LABELS",
    "VALID_COMMANDS",
    "UPLINK_COMMANDS",
    "OtaProtocolError",
    "Frame",
    "ImageVersion",
    "Manifest",
    "Ack",
    "StatusReport",
    "BootConfirm",
    "crc32_ieee",
    "looks_like_frame",
    "encode_frame",
    "decode_frame",
    "peek_transfer_id",
    "encode_manifest",
    "decode_manifest",
    "validate_manifest",
    "encode_ack",
    "decode_ack",
    "encode_status",
    "decode_status",
    "encode_install_request",
    "decode_install_request",
    "decode_boot_confirm",
    "encode_boot_confirm",
]
