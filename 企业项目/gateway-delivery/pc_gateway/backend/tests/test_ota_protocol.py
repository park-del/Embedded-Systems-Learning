"""PC 侧 OTA 协议编解码测试。

这里的**黄金向量不是手算的**，而是用 gcc 直接编译设备侧源码跑出来的原始字节。
生成方式（改动 C 侧协议后必须重新生成并更新下面的常量）：

    export PATH="/e/msys64/mingw64/bin:$PATH"
    gcc -std=c11 -I App/Inc -I Shared \\
        pc_gateway/tools/ota_vector_gen.c \\
        App/Core/gw_ota_protocol.c App/Core/gw_crc.c -o /tmp/gen.exe
    /tmp/gen.exe

这么做而不是手工抄字段表，是因为"字段表看起来对"和"两端真的逐字节一致"
是两件事；只有前者的推断在本项目里已经出过一次问题（见 P4 的 `.ps1` 教训）。
"""

from __future__ import annotations

import struct
import sys
import zlib
from pathlib import Path

import pytest

BACKEND_ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(BACKEND_ROOT))

from app.ota_protocol import (  # noqa: E402
    ACK_PAYLOAD_SIZE,
    BOOT_CONFIRM_PAYLOAD_SIZE,
    DEFAULT_CHUNK_SIZE,
    FRAME_OVERHEAD,
    INSTALL_PAYLOAD_SIZE,
    MANIFEST_PAYLOAD_SIZE,
    MAX_FRAME,
    MAX_PAYLOAD,
    PROTOCOL_VERSION,
    STATUS_PAYLOAD_SIZE,
    Ack,
    BootConfirm,
    Cmd,
    ImageVersion,
    Manifest,
    OtaProtocolError,
    Phase,
    Result,
    StatusReport,
    crc32_ieee,
    decode_ack,
    decode_boot_confirm,
    decode_frame,
    decode_install_request,
    decode_manifest,
    decode_status,
    encode_ack,
    encode_boot_confirm,
    encode_frame,
    encode_install_request,
    encode_manifest,
    encode_status,
    looks_like_frame,
    peek_transfer_id,
    validate_manifest,
)

# ---------------------------------------------------------------------------
# 黄金向量：由设备侧 C 源码生成，未经人工修改
# ---------------------------------------------------------------------------

GOLDEN_CRC32_EMPTY = 0x00000000
GOLDEN_CRC32_123456789 = 0xCBF43926  # CRC-32/ISO-HDLC 标准检查值

GOLDEN_FRAME_START_EMPTY = bytes.fromhex(
    "A55A010100000000000000000000000000001F6499B2"
)
GOLDEN_FRAME_DATA_8B = bytes.fromhex(
    "A55A01021122334400000003000001000008A0A1A2A3A4A5A6A70426C672"
)
GOLDEN_MANIFEST = bytes.fromhex(
    "53544D3332463430375A475436000000010203040000123402000000000A"
    "101112131415161718191A1B1C1D1E1F202122232425262728292A2B2C2D2E2F"
    "DEADBEEF"
)
GOLDEN_ACK = bytes.fromhex("1122334400000002000000030000060000")
GOLDEN_STATUS = bytes.fromhex("112233440400000012340000123401020304")
GOLDEN_INSTALL = bytes.fromhex("01020304")
GOLDEN_BOOT_CONFIRM = bytes.fromhex("0102030402")
GOLDEN_FRAME_ACK = bytes.fromhex(
    "A55A0181112233440000000700000E000011"
    "11223344000000070000000800000E0001"
    "D93C7BE4"
)
GOLDEN_ACK_REJECT = bytes.fromhex("112233440000000000000000000000000B")


def test_golden_vector_lengths_are_self_consistent() -> None:
    """先证明向量本身没抄错，否则后面的逐字节断言会在错误基准上通过。"""

    assert len(GOLDEN_FRAME_START_EMPTY) == FRAME_OVERHEAD
    assert len(GOLDEN_FRAME_DATA_8B) == FRAME_OVERHEAD + 8
    assert len(GOLDEN_MANIFEST) == MANIFEST_PAYLOAD_SIZE
    assert len(GOLDEN_ACK) == ACK_PAYLOAD_SIZE
    assert len(GOLDEN_STATUS) == STATUS_PAYLOAD_SIZE
    assert len(GOLDEN_INSTALL) == INSTALL_PAYLOAD_SIZE
    assert len(GOLDEN_BOOT_CONFIRM) == BOOT_CONFIRM_PAYLOAD_SIZE
    assert len(GOLDEN_FRAME_ACK) == FRAME_OVERHEAD + ACK_PAYLOAD_SIZE
    assert len(GOLDEN_ACK_REJECT) == ACK_PAYLOAD_SIZE


def test_crc32_matches_device_implementation() -> None:
    assert crc32_ieee(b"") == GOLDEN_CRC32_EMPTY
    assert crc32_ieee(b"123456789") == GOLDEN_CRC32_123456789
    # 与 zlib 同源是刻意的：C 侧用的是同一套参数，不需要两套实现各自演化。
    assert crc32_ieee(b"123456789") == zlib.crc32(b"123456789") & 0xFFFFFFFF


# ---------------------------------------------------------------------------
# 帧编解码
# ---------------------------------------------------------------------------


def test_encode_frame_matches_device_bytes() -> None:
    assert encode_frame(Cmd.START, 0, 0, 0) == GOLDEN_FRAME_START_EMPTY

    payload = bytes(range(0xA0, 0xA8))
    assert (
        encode_frame(Cmd.DATA, 0x11223344, 3, 0x00000100, payload)
        == GOLDEN_FRAME_DATA_8B
    )


def test_encode_frame_ack_matches_device_bytes() -> None:
    ack = Ack(
        transfer_id=0x11223344,
        acked_seq=7,
        next_expected_seq=8,
        committed_offset=0x00000E00,
        result_code=Result.DUPLICATE,
    )
    # 设备侧组帧时 seq=acked_seq、offset=committed_offset，不是随便填的。
    frame = encode_frame(
        Cmd.ACK, ack.transfer_id, ack.acked_seq, ack.committed_offset, encode_ack(ack)
    )
    assert frame == GOLDEN_FRAME_ACK


def test_decode_frame_roundtrip() -> None:
    frame = decode_frame(GOLDEN_FRAME_DATA_8B)
    assert frame.type == Cmd.DATA
    assert frame.command is Cmd.DATA
    assert frame.transfer_id == 0x11223344
    assert frame.seq == 3
    assert frame.offset == 0x00000100
    assert frame.payload == bytes(range(0xA0, 0xA8))
    assert frame.payload_length == 8


def test_decode_frame_rejects_each_malformation() -> None:
    """每个失败原因都必须能独立区分。

    区分"不是本协议帧"（静默丢弃）与"是本协议帧但非法"（回 NACK_BAD_FRAME）
    是设计书 5.1 的要求；如果所有错误都退化成同一个异常，上层就只能二选一猜。
    """

    with pytest.raises(OtaProtocolError) as info:
        decode_frame(b"\xA5\x5A")
    assert info.value.reason == OtaProtocolError.TOO_SHORT

    with pytest.raises(OtaProtocolError) as info:
        decode_frame(bytes(GOLDEN_FRAME_START_EMPTY) + b"\x00" * 2000)
    assert info.value.reason == OtaProtocolError.TOO_LONG

    bad_magic = bytearray(GOLDEN_FRAME_START_EMPTY)
    bad_magic[0] = 0x00
    with pytest.raises(OtaProtocolError) as info:
        decode_frame(bytes(bad_magic))
    assert info.value.reason == OtaProtocolError.BAD_MAGIC

    bad_version = bytearray(GOLDEN_FRAME_START_EMPTY)
    bad_version[2] = 0x02
    with pytest.raises(OtaProtocolError) as info:
        decode_frame(bytes(bad_version))
    assert info.value.reason == OtaProtocolError.BAD_VERSION

    bad_type = bytearray(GOLDEN_FRAME_START_EMPTY)
    bad_type[3] = 0x7F
    with pytest.raises(OtaProtocolError) as info:
        decode_frame(bytes(bad_type))
    assert info.value.reason == OtaProtocolError.BAD_TYPE

    # 声明载荷与实际字节数不符 —— 典型的长度伪造，必须挡在读取字段之前。
    bad_length = bytearray(GOLDEN_FRAME_START_EMPTY)
    struct.pack_into(">H", bad_length, 16, 16)
    with pytest.raises(OtaProtocolError) as info:
        decode_frame(bytes(bad_length))
    assert info.value.reason == OtaProtocolError.BAD_LENGTH

    bad_crc = bytearray(GOLDEN_FRAME_START_EMPTY)
    bad_crc[-1] ^= 0xFF
    with pytest.raises(OtaProtocolError) as info:
        decode_frame(bytes(bad_crc))
    assert info.value.reason == OtaProtocolError.BAD_CRC


def test_decode_frame_rejects_oversized_declared_payload() -> None:
    """声明载荷超过 1024 时，C 侧返回 GW_ERR_OVERFLOW，必须与"长度不符"区分开。"""

    body = bytearray(GOLDEN_FRAME_START_EMPTY)
    struct.pack_into(">H", body, 16, MAX_PAYLOAD + 1)
    with pytest.raises(OtaProtocolError) as info:
        decode_frame(bytes(body))
    assert info.value.reason == OtaProtocolError.TOO_LONG


def test_encode_frame_rejects_invalid_arguments() -> None:
    with pytest.raises(OtaProtocolError) as info:
        encode_frame(0x7F, 0, 0, 0)
    assert info.value.reason == OtaProtocolError.BAD_TYPE

    with pytest.raises(OtaProtocolError) as info:
        encode_frame(Cmd.DATA, 0, 0, 0, b"\x00" * (MAX_PAYLOAD + 1))
    assert info.value.reason == OtaProtocolError.BAD_PAYLOAD

    with pytest.raises(OtaProtocolError) as info:
        encode_frame(Cmd.DATA, 0x1_0000_0000, 0, 0)
    assert info.value.reason == OtaProtocolError.BAD_PAYLOAD


def test_max_frame_matches_c_definition() -> None:
    assert MAX_FRAME == FRAME_OVERHEAD + MAX_PAYLOAD == 1046
    assert DEFAULT_CHUNK_SIZE == 256


# ---------------------------------------------------------------------------
# looks_like_frame / peek_transfer_id
# ---------------------------------------------------------------------------


def test_looks_like_frame_separates_binary_from_json() -> None:
    assert looks_like_frame(GOLDEN_FRAME_START_EMPTY)
    assert not looks_like_frame(b"")
    assert not looks_like_frame(b'{"cmd":"upgrade"}')
    assert not looks_like_frame(b"\xA5\x5A" + b"\x00" * 4)  # 长度不足 18

    # Magic 对但版本不对：设备侧同样判为"不是本协议帧"，两端必须一致，
    # 否则会出现"PC 认为该回 NACK、设备却静默丢弃"的联调僵局。
    wrong_version = bytearray(GOLDEN_FRAME_START_EMPTY)
    wrong_version[2] = 0x09
    assert not looks_like_frame(bytes(wrong_version))


def test_peek_transfer_id_tolerates_truncated_frame() -> None:
    assert peek_transfer_id(GOLDEN_FRAME_DATA_8B) == 0x11223344
    # 帧头还在但整体损坏时仍要能取到会话号，服务器才能给对应作业记账。
    broken = bytearray(GOLDEN_FRAME_DATA_8B)
    broken[-1] ^= 0xFF
    assert peek_transfer_id(bytes(broken)) == 0x11223344
    assert peek_transfer_id(b"\xA5\x5A") == 0


# ---------------------------------------------------------------------------
# manifest
# ---------------------------------------------------------------------------


def test_manifest_matches_device_bytes_and_roundtrips() -> None:
    manifest = Manifest(
        device_model="STM32F407ZGT6",
        version=ImageVersion(1, 2, 3, 4),
        firmware_size=0x1234,
        chunk_size=512,
        total_chunks=10,
        firmware_sha256=bytes(range(0x10, 0x30)),
        firmware_crc32=0xDEADBEEF,
    )
    encoded = encode_manifest(manifest)
    assert encoded == GOLDEN_MANIFEST

    decoded = decode_manifest(GOLDEN_MANIFEST)
    assert decoded.device_model == "STM32F407ZGT6"
    assert decoded.version == ImageVersion(1, 2, 3, 4)
    assert decoded.firmware_size == 0x1234
    assert decoded.chunk_size == 512
    assert decoded.total_chunks == 10
    assert decoded.firmware_sha256 == bytes(range(0x10, 0x30))
    assert decoded.firmware_crc32 == 0xDEADBEEF


def test_manifest_decode_requires_exact_length() -> None:
    with pytest.raises(OtaProtocolError) as info:
        decode_manifest(GOLDEN_MANIFEST + b"\x00")
    assert info.value.reason == OtaProtocolError.BAD_LENGTH

    with pytest.raises(OtaProtocolError) as info:
        decode_manifest(GOLDEN_MANIFEST[:-1])
    assert info.value.reason == OtaProtocolError.BAD_LENGTH


def test_manifest_encode_rejects_overlong_device_model() -> None:
    """C 侧是 char[16] 且解码强制 [15]='\\0'，所以可用字符最多 15 个。"""

    manifest = Manifest(
        device_model="A" * 16,
        version=ImageVersion(1, 0, 0, 0),
        firmware_size=100,
        chunk_size=512,
        total_chunks=1,
        firmware_sha256=b"\x00" * 32,
        firmware_crc32=0,
    )
    with pytest.raises(OtaProtocolError) as info:
        encode_manifest(manifest)
    assert info.value.reason == OtaProtocolError.BAD_PAYLOAD

    # 15 个字符必须可用，且解码后不残留垃圾字节。
    ok = Manifest(
        device_model="A" * 15,
        version=ImageVersion(1, 0, 0, 0),
        firmware_size=100,
        chunk_size=512,
        total_chunks=1,
        firmware_sha256=b"\x00" * 32,
        firmware_crc32=0,
    )
    assert decode_manifest(encode_manifest(ok)).device_model == "A" * 15


def test_manifest_build_derives_total_chunks() -> None:
    manifest = Manifest.build(
        device_model="STM32F407ZGT6",
        version=ImageVersion(1, 0, 0, 0),
        firmware_size=1000,
        firmware_sha256=b"\xAA" * 32,
        firmware_crc32=0x12345678,
        chunk_size=512,
    )
    assert manifest.total_chunks == 2  # ceil(1000/512)
    validate_manifest(manifest)


def test_validate_manifest_branches() -> None:
    base = dict(
        device_model="STM32F407ZGT6",
        version=ImageVersion(1, 0, 0, 0),
        firmware_size=1000,
        chunk_size=512,
        total_chunks=2,
        firmware_sha256=b"\xAA" * 32,
        firmware_crc32=0x12345678,
    )
    validate_manifest(Manifest(**base), expected_device_model="STM32F407ZGT6")

    with pytest.raises(OtaProtocolError) as info:
        validate_manifest(Manifest(**{**base, "firmware_size": 0}))
    assert info.value.reason == OtaProtocolError.BAD_PAYLOAD

    with pytest.raises(OtaProtocolError) as info:
        validate_manifest(Manifest(**{**base, "chunk_size": 0}))
    assert info.value.reason == OtaProtocolError.BAD_PAYLOAD

    # total_chunks 与 size/chunk 不自洽 —— 服务器算错时必须在设备之前先拦住。
    with pytest.raises(OtaProtocolError) as info:
        validate_manifest(Manifest(**{**base, "total_chunks": 3}))
    assert "total_chunks" in info.value.detail

    with pytest.raises(OtaProtocolError) as info:
        validate_manifest(Manifest(**{**base, "device_model": ""}))
    assert "device_model" in info.value.detail

    with pytest.raises(OtaProtocolError) as info:
        validate_manifest(Manifest(**base), expected_device_model="STM32F407VE")
    assert "不匹配" in info.value.detail


# ---------------------------------------------------------------------------
# ACK / STATUS / INSTALL / BOOT_CONFIRM
# ---------------------------------------------------------------------------


def test_ack_matches_device_bytes_and_roundtrips() -> None:
    ack = Ack(0x11223344, 2, 3, 0x00000600, Result.OK)
    assert encode_ack(ack) == GOLDEN_ACK
    decoded = decode_ack(GOLDEN_ACK)
    assert decoded == ack
    assert decoded.ok
    assert decoded.result_label == "OK"

    reject = decode_ack(GOLDEN_ACK_REJECT)
    assert reject.transfer_id == 0x11223344
    assert reject.result_code == Result.NACK_BAD_FRAME
    assert not reject.ok
    assert reject.result_label == "帧结构非法"


def test_status_matches_device_bytes_and_roundtrips() -> None:
    report = StatusReport(
        transfer_id=0x11223344,
        phase=Phase.READY,
        result_code=Result.OK,
        committed_offset=0x1234,
        firmware_size=0x1234,
        image_version=0x01020304,
    )
    assert encode_status(report) == GOLDEN_STATUS
    decoded = decode_status(GOLDEN_STATUS)
    assert decoded == report
    assert decoded.phase_label == "已就绪待安装"
    assert decoded.version == ImageVersion(1, 2, 3, 4)


def test_install_matches_device_bytes_and_roundtrips() -> None:
    assert encode_install_request(0x01020304) == GOLDEN_INSTALL
    assert decode_install_request(GOLDEN_INSTALL) == 0x01020304

    with pytest.raises(OtaProtocolError) as info:
        decode_install_request(GOLDEN_INSTALL + b"\x00")
    assert info.value.reason == OtaProtocolError.BAD_LENGTH


def test_boot_confirm_matches_device_bytes_and_roundtrips() -> None:
    confirm = BootConfirm(image_version=0x01020304, trial_attempts=2)
    assert encode_boot_confirm(confirm) == GOLDEN_BOOT_CONFIRM
    decoded = decode_boot_confirm(GOLDEN_BOOT_CONFIRM)
    assert decoded == confirm
    assert decoded.version == ImageVersion(1, 2, 3, 4)

    with pytest.raises(OtaProtocolError) as info:
        decode_boot_confirm(GOLDEN_BOOT_CONFIRM[:-1])
    assert info.value.reason == OtaProtocolError.BAD_LENGTH


def test_payload_decoders_reject_wrong_lengths() -> None:
    with pytest.raises(OtaProtocolError) as info:
        decode_ack(GOLDEN_ACK[:-1])
    assert info.value.reason == OtaProtocolError.BAD_LENGTH

    with pytest.raises(OtaProtocolError) as info:
        decode_status(GOLDEN_STATUS + b"\x00")
    assert info.value.reason == OtaProtocolError.BAD_LENGTH


# ---------------------------------------------------------------------------
# 版本号
# ---------------------------------------------------------------------------


def test_image_version_packing_matches_device_pack_version() -> None:
    """设备侧 ``pack_version`` 是 version[0]<<24 | ... | version[3]，大端打包。"""

    version = ImageVersion(1, 2, 3, 4)
    assert version.packed == 0x01020304
    assert ImageVersion.from_packed(0x01020304) == version
    assert str(version) == "1.2.3.4"

    # 边界：全 0 与全 255 都必须能往返，不能因符号扩展出错。
    assert ImageVersion(0, 0, 0, 0).packed == 0
    assert ImageVersion(255, 255, 255, 255).packed == 0xFFFFFFFF
    assert ImageVersion.from_packed(0xFFFFFFFF) == ImageVersion(255, 255, 255, 255)

    with pytest.raises(ValueError):
        ImageVersion(256, 0, 0, 0)
    with pytest.raises(ValueError):
        ImageVersion(-1, 0, 0, 0)


def test_protocol_constants_match_header() -> None:
    assert PROTOCOL_VERSION == 0x01
    assert int(Cmd.START) == 0x01
    assert int(Cmd.INSTALL) == 0x06
    assert int(Cmd.ACK) == 0x81
    assert int(Cmd.STATUS) == 0x82
    assert int(Cmd.BOOT_CONFIRM) == 0x83
