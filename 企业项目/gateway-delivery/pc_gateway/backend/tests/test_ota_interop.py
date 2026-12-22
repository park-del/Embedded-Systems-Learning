"""PC 驱动 <-> 真实固件 的互通测试。

这是本项目里**唯一一处让 PC 端代码与设备端代码正面对接**的测试：动态库由
`App/Core/gw_ota_transport.c` / `gw_ota_manager.c` / `gw_ota_protocol.c` /
`gw_sha256.c` / `gw_crc.c` 真实编译而成，只有暂存 Flash 与 MQTT 发布两处被换成
内存假实现（见 `pc_gateway/tools/ota_device_harness.c`）。

因此这里验证的不是"我的假设备和我的驱动一致"，而是：
PC 组出来的字节，固件真的能解、真的按预期回应、PC 真的能跟上固件的状态。

设备夹具与编译逻辑统一在 `tests/ota_device.py`，由 `conftest.py` 提供 `device`
夹具；没有 gcc 的环境会自动 skip。
"""

from __future__ import annotations

import sys
from pathlib import Path

from ota_device import DeviceHarness

BACKEND_ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(BACKEND_ROOT))

from app.ota_protocol import (  # noqa: E402
    Cmd,
    Frame,
    ImageVersion,
    Phase,
    Result,
    StatusReport,
    decode_ack,
    decode_frame,
    decode_status,
    encode_frame,
    looks_like_frame,
)
from app.ota_session import (  # noqa: E402
    PHASE_FAILED,
    PHASE_READY,
    OtaSession,
)

DEVICE_MODEL = "STM32F407ZGT6"


# ---------------------------------------------------------------------------
# 驱动辅助
# ---------------------------------------------------------------------------


def make_session(firmware: bytes, **kwargs) -> OtaSession:
    return OtaSession(
        device_id="F407_1",
        request_id="job-interop",
        firmware=firmware,
        version=ImageVersion(1, 2, 3, 4),
        device_model=DEVICE_MODEL,
        chunk_size=512,
        **kwargs,
    )


def exchange(session: OtaSession, device: DeviceHarness, outgoing: list[bytes]) -> list[bytes]:
    """把 PC 要发的帧逐条喂给固件，再把固件的回帧交给 PC，返回 PC 的下一批帧。"""

    next_outgoing: list[bytes] = []
    for frame in outgoing:
        uplink = device.feed(frame)
        if uplink:
            next_outgoing.extend(session.on_raw_payload(uplink))
    return next_outgoing


def run_until_stalled(
    session: OtaSession, device: DeviceHarness, outgoing: list[bytes], max_steps: int = 500
) -> None:
    for _ in range(max_steps):
        if not outgoing:
            return
        outgoing = exchange(session, device, outgoing)
    raise AssertionError("交换未在步数上限内收敛")


def advance_until(
    session: OtaSession,
    device: DeviceHarness,
    outgoing: list[bytes],
    target_offset: int,
    max_steps: int = 200,
) -> list[bytes]:
    """持续推进直到**设备**确认的偏移达到目标，返回 PC 当前待发帧。

    刻意用设备进度而不是"循环 N 次"作为终止条件：``exchange`` 一次只把当前
    待发帧送进设备，PC 的下一批帧要再走一轮才落地，手数轮次极易差一，
    而差一在 OTA 测试里会伪装成"协议不匹配"，非常误导。
    """

    for _ in range(max_steps):
        if device.committed_offset >= target_offset:
            return outgoing
        assert outgoing, (
            f"驱动停止推进，设备仅到 {device.committed_offset}，目标 {target_offset}"
        )
        outgoing = exchange(session, device, outgoing)
    raise AssertionError(f"未能推进到 {target_offset}，设备停在 {device.committed_offset}")


def one_uplink_raw(device: DeviceHarness, frame: bytes) -> bytes:
    """喂一帧并断言固件恰好回了一帧，返回原始上行字节。"""

    raw = device.feed(frame)
    assert raw, "固件没有回复任何帧"
    assert looks_like_frame(raw), "固件回复的不是本协议帧"
    return raw


def one_uplink(device: DeviceHarness, frame: bytes) -> Frame:
    """喂一帧并断言固件恰好回了一帧，返回解码结果。"""

    return decode_frame(one_uplink_raw(device, frame))


# ---------------------------------------------------------------------------
# 测试
# ---------------------------------------------------------------------------


def test_full_download_roundtrip_reaches_ready(device: DeviceHarness) -> None:
    """完整下发一份固件，要求 PC 与固件对"何时算下载完成"达成一致。"""

    device.reset()
    firmware = bytes((i * 7 + 3) & 0xFF for i in range(1500))  # 3 块，末块 476 B
    session = make_session(firmware)

    run_until_stalled(session, device, session.start())

    assert session.phase == PHASE_READY, session.last_message
    assert session.committed_offset == len(firmware)
    assert session.next_seq == session.total_chunks
    assert device.committed_offset == len(firmware)
    assert device.expected_seq == session.total_chunks
    # 固件 FINISH 后进入 READY 阶段（gw_ota_phase_t.GW_OTA_PHASE_READY == 4）。
    assert device.phase == int(Phase.READY)
    # 暂存区内容必须与源固件逐字节一致 —— FINISH 的 SHA-256 校验已通过，
    # 这里再做一次独立比对，避免"两端都算错哈希"这种自洽性错误被漏掉。
    assert device.staging(0, len(firmware)) == firmware
    # 末块长度是余数而不是补齐到 512，固件才会接受。
    assert len(firmware) % 512 == 476
    assert session.stats.retransmissions == 0
    assert session.stats.crc_errors == 0


def test_single_chunk_firmware(device: DeviceHarness) -> None:
    """固件小于一个块时的边界：没有"中间块"，只有一块且就是末块。"""

    device.reset()
    firmware = bytes(range(200))
    session = make_session(firmware)

    run_until_stalled(session, device, session.start())

    assert session.phase == PHASE_READY, session.last_message
    assert session.total_chunks == 1
    assert device.committed_offset == 200
    assert device.staging(0, 200) == firmware


def test_corrupted_block_is_retransmitted_and_recovered(device: DeviceHarness) -> None:
    """链路上改掉一个字节，必须由 CRC 挡下并重传成功，且不能污染暂存区。"""

    device.reset()
    firmware = bytes((i * 3 + 1) & 0xFF for i in range(1024))
    session = make_session(firmware)

    outgoing = session.start()
    # 第 1 步：START -> ACK -> PC 给出 DATA0
    outgoing = exchange(session, device, outgoing)
    assert len(outgoing) == 1
    assert decode_frame(outgoing[0]).type == int(Cmd.DATA)

    # 人为损坏 DATA0 的载荷但**不改 CRC**，模拟链路位翻转。
    damaged = bytearray(outgoing[0])
    damaged[20] ^= 0xFF

    bad_raw = one_uplink_raw(device, bytes(damaged))
    bad_frame = decode_frame(bad_raw)
    assert bad_frame.type == int(Cmd.ACK)
    assert decode_ack(bad_frame.payload).result_code == int(Result.NACK_BAD_FRAME)
    # 坏帧不能被算作一次有效下行。
    assert device.frames_invalid >= 1
    assert device.committed_offset == 0, "坏帧绝不能推进设备进度"

    # PC 侧应当把它记为一次 CRC 错误并重传同一块（而不是发下一块）。
    outgoing = session.on_raw_payload(bad_raw)
    assert session.stats.crc_errors == 1
    assert session.stats.retransmissions == 1
    assert len(outgoing) == 1
    assert decode_frame(outgoing[0]).type == int(Cmd.DATA)
    assert decode_frame(outgoing[0]).seq == 0

    run_until_stalled(session, device, outgoing)
    assert session.phase == PHASE_READY, session.last_message
    assert device.staging(0, len(firmware)) == firmware


def test_duplicate_block_is_idempotent(device: DeviceHarness) -> None:
    """重复投递同一块：固件必须回 DUPLICATE 且不改写暂存内容。"""

    device.reset()
    firmware = bytes((i * 11 + 5) & 0xFF for i in range(1024))
    session = make_session(firmware)

    outgoing = session.start()
    outgoing = exchange(session, device, outgoing)  # 得到 DATA0
    data0 = outgoing[0]

    # 第一次：正常接受。
    ack_first = decode_ack(one_uplink(device, data0).payload)
    assert ack_first.result_code == int(Result.OK)
    assert device.committed_offset == 512

    # 第二次：同字节重复投递，固件应幂等确认且进度不变。
    dup_raw = one_uplink_raw(device, data0)
    ack_second = decode_ack(decode_frame(dup_raw).payload)
    assert ack_second.result_code == int(Result.DUPLICATE)
    assert ack_second.committed_offset == 512
    assert device.committed_offset == 512, "重复块不得重复推进进度"

    # 把设备的 DUPLICATE 交给 PC：应记一次重复确认，并以设备进度为准继续。
    outgoing = session.on_raw_payload(dup_raw)
    assert session.stats.duplicates_confirmed == 1
    assert session.committed_offset == 512
    assert decode_frame(outgoing[0]).seq == 1


def test_gap_is_nacked_with_expected_sequence(device: DeviceHarness) -> None:
    """跳过一块：固件要回 NACK_SEQUENCE 并带上它期望的序号，PC 据此重同步。"""

    device.reset()
    firmware = bytes((i * 13 + 9) & 0xFF for i in range(1536))  # 3 块
    session = make_session(firmware)

    outgoing = session.start()
    outgoing = exchange(session, device, outgoing)  # DATA0
    ack = decode_ack(one_uplink(device, outgoing[0]).payload)
    assert ack.result_code == int(Result.OK)
    assert device.expected_seq == 1

    # 故意构造 seq=2 的帧（跳过 seq=1）。
    bogus = encode_frame(
        Cmd.DATA,
        session.transfer_id,
        2,
        2 * session.chunk_size,
        firmware[2 * session.chunk_size : 3 * session.chunk_size],
    )
    nack_raw = one_uplink_raw(device, bogus)
    nack = decode_ack(decode_frame(nack_raw).payload)
    assert nack.result_code == int(Result.NACK_SEQUENCE)
    assert nack.next_expected_seq == 1

    # 直接把固件的 NACK 交给 PC：它应当重同步到设备期望的那一块。
    outgoing = session.on_raw_payload(nack_raw)
    assert session.stats.resync_count == 1
    assert session.committed_offset == 512
    assert decode_frame(outgoing[0]).seq == 1

    run_until_stalled(session, device, outgoing)
    assert session.phase == PHASE_READY, session.last_message


def _ack_payload(ack: Ack) -> bytes:
    from app.ota_protocol import encode_ack

    return encode_ack(ack)


def test_repeated_start_is_idempotent_mid_transfer(device: DeviceHarness) -> None:
    """传输中途重新 START（同一会话）必须幂等：不擦除、按设备进度续发。

    这是 PC 侧"设备丢失会话后重新建立"路径的对端保证。若固件在这里擦除重来，
    服务器的续传就永远不能收敛。
    """

    device.reset()
    firmware = bytes((i * 17 + 7) & 0xFF for i in range(2048))  # 4 块
    session = make_session(firmware)

    outgoing = session.start()
    # 推进到设备已确认前两块。
    outgoing = advance_until(session, device, outgoing, 1024)
    assert device.committed_offset == 1024

    # 模拟"PC 以为会话失效"，重新发一次 START。
    outgoing = session.start()
    outgoing = exchange(session, device, outgoing)

    assert device.committed_offset == 1024, "重复 START 不得擦除已下载内容"
    assert session.committed_offset == 1024
    assert decode_frame(outgoing[0]).seq == 2, "应从设备回报的进度继续"

    run_until_stalled(session, device, outgoing)
    assert session.phase == PHASE_READY, session.last_message
    assert device.staging(0, len(firmware)) == firmware


def test_query_returns_device_status(device: DeviceHarness) -> None:
    """OTA_QUERY 应得到 STATUS，且阶段/进度与设备真实状态一致。"""

    device.reset()
    firmware = bytes((i * 19 + 2) & 0xFF for i in range(1024))
    session = make_session(firmware)

    outgoing = session.start()
    advance_until(session, device, outgoing, 1024)  # 推完两块

    raw = device.feed(session.query()[0])
    assert raw
    frame = decode_frame(raw)
    assert frame.type == int(Cmd.STATUS)
    report: StatusReport = decode_status(frame.payload)
    assert report.phase == int(Phase.RECEIVING)
    assert report.committed_offset == device.committed_offset == 1024
    assert report.firmware_size == len(firmware)

    # PC 侧应能消费该 STATUS 且不产生任何回帧。
    assert session.on_raw_payload(raw) == []
    assert session.stats.status_reports == 1


def test_install_without_capability_is_rejected(device: DeviceHarness) -> None:
    """固件未装配安装能力时，INSTALL 必须明确回 NACK_STATE。

    夹具刻意不注册 on_install。这条测试锁住的是"绝不能让服务器以为设备接受了安装"
    这个约定——PC 若把 NACK_STATE 当成功，运维会看到一个永远不重启的设备。
    """

    device.reset()
    firmware = bytes((i * 23 + 11) & 0xFF for i in range(600))
    session = make_session(firmware)

    run_until_stalled(session, device, session.start())
    assert session.phase == PHASE_READY

    install_frames = session.install()
    assert len(install_frames) == 1
    frame = decode_frame(install_frames[0])
    assert frame.type == int(Cmd.INSTALL)
    assert frame.payload == ImageVersion(1, 2, 3, 4).packed.to_bytes(4, "big")

    ack = decode_ack(one_uplink(device, install_frames[0]).payload)
    assert ack.result_code == int(Result.NACK_STATE)

    assert session.on_raw_payload(device.feed(install_frames[0])) == []
    # 被拒绝 → 作业必须落到 FAILED，而不是假装在安装。
    assert session.phase == PHASE_FAILED
    assert session.stats.last_error_code == int(Result.NACK_STATE)


def test_device_rejects_foreign_session_id(device: DeviceHarness) -> None:
    """会话号不匹配的 DATA 必须被固件回 NACK_SESSION，而不是被当成有效块。"""

    device.reset()
    firmware = bytes((i * 29 + 4) & 0xFF for i in range(1024))
    session = make_session(firmware)

    outgoing = session.start()
    outgoing = exchange(session, device, outgoing)  # DATA0

    foreign = encode_frame(
        Cmd.DATA,
        session.transfer_id ^ 0xFFFF,
        0,
        0,
        firmware[:512],
    )
    ack = decode_ack(one_uplink(device, foreign).payload)
    assert ack.result_code == int(Result.NACK_SESSION)
    assert device.committed_offset == 0


def test_transport_ignores_uplink_frames_on_downlink(device: DeviceHarness) -> None:
    """把上行帧贴回下行主题时必须静默丢弃，否则两端会互相回应形成回环。"""

    device.reset()

    # 先建个会话，让 transport 处于可工作状态。
    session = make_session(bytes(range(64)))
    ack_frame = device.feed(session.start()[0])
    assert ack_frame

    # 把设备刚发的 ACK 原样当作下行喂回去：固件必须不产生任何回帧。
    assert device.feed(ack_frame) == b""
    status_echo = encode_frame(Cmd.STATUS, 0, 0, 0, bytes(18))
    assert device.feed(status_echo) == b""
    boot_echo = encode_frame(Cmd.BOOT_CONFIRM, 0, 0, 0, bytes(5))
    assert device.feed(boot_echo) == b""
