"""PC 侧 OTA 会话驱动的分支测试。

与 `test_ota_interop.py` 的分工：
- 互通测试用**真实固件**验证主链路（发得对、收得对、字节一致）；
- 本文件用一个脚本化的假对端，穷举固件不容易主动制造的分支：
  设备忙退避、会话丢失重连预算、各类致命 NACK、试运行确认的版本过滤、
  各阶段 STATUS 的状态跃迁、超时重传上限等。

注意这里不需要为"假对端的行为"担心失真——它在这些分支上只是**按固定剧本回包**，
不模拟固件的判断逻辑；固件的判断逻辑已由互通测试与设备侧 Keil/Host 测试覆盖。
"""

from __future__ import annotations

import sys
from pathlib import Path

import pytest

BACKEND_ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(BACKEND_ROOT))

from app.ota_protocol import (  # noqa: E402
    Ack,
    BootConfirm,
    Cmd,
    ImageVersion,
    Phase,
    Result,
    StatusReport,
    decode_frame,
    encode_ack,
    encode_boot_confirm,
    encode_frame,
    encode_status,
)
from app.ota_session import (  # noqa: E402
    PHASE_CANCELLED,
    PHASE_FAILED,
    PHASE_FINALIZING,
    PHASE_INSTALLING,
    PHASE_READY,
    PHASE_STARTING,
    PHASE_SUCCESS,
    PHASE_TRANSFERRING,
    PHASE_WAITING_CONFIRM,
    STAGE_ORDER,
    LOCAL_ACK_TIMEOUT,
    OtaSession,
    make_transfer_id,
)

VERSION = ImageVersion(1, 2, 3, 4)
MODEL = "STM32F407ZGT6"


def make_session(firmware: bytes | None = None, **kwargs) -> OtaSession:
    data = firmware if firmware is not None else bytes(range(256)) * 6  # 1536 B / 3 块
    return OtaSession(
        device_id="F407_1",
        request_id="job-1",
        firmware=data,
        version=VERSION,
        device_model=MODEL,
        chunk_size=512,
        **kwargs,
    )


def dev_ack(
    session: OtaSession,
    result: int,
    *,
    acked_seq: int = 0,
    next_seq: int | None = None,
    committed: int | None = None,
    transfer_id: int | None = None,
) -> bytes:
    """构造一帧设备风格的上行 ACK，字段语义与 fill_ack 一致。"""

    seq = session.next_seq if next_seq is None else next_seq
    offset = session.committed_offset if committed is None else committed
    ack = Ack(
        transfer_id=session.transfer_id if transfer_id is None else transfer_id,
        acked_seq=acked_seq,
        next_expected_seq=seq,
        committed_offset=offset,
        result_code=result,
    )
    return encode_frame(
        Cmd.ACK, ack.transfer_id, ack.acked_seq, ack.committed_offset, encode_ack(ack)
    )


def dev_status(session: OtaSession, phase: int, *, committed: int | None = None,
               result: int = Result.OK, transfer_id: int | None = None,
               image_version: int | None = None) -> bytes:
    resolved_transfer_id = session.transfer_id if transfer_id is None else transfer_id
    report = StatusReport(
        transfer_id=resolved_transfer_id,
        phase=phase,
        result_code=result,
        committed_offset=session.committed_offset if committed is None else committed,
        firmware_size=session.total_bytes,
        image_version=session.image_version.packed if image_version is None else image_version,
    )
    return encode_frame(Cmd.STATUS, report.transfer_id, 0, report.committed_offset,
                        encode_status(report))


def dev_boot_confirm(version: int, attempts: int) -> bytes:
    confirm = BootConfirm(image_version=version, trial_attempts=attempts)
    return encode_frame(Cmd.BOOT_CONFIRM, 0, 0, 0, encode_boot_confirm(confirm))


# ---------------------------------------------------------------------------
# 建会话与超时
# ---------------------------------------------------------------------------


def test_start_emits_start_frame_and_waits() -> None:
    session = make_session()
    frames = session.start()
    assert len(frames) == 1
    assert decode_frame(frames[0]).type == int(Cmd.START)
    assert session.phase == PHASE_STARTING
    assert session.committed_offset == 0
    assert session.progress_pct == 0.0


def test_start_timeout_retransmits_then_fails() -> None:
    session = make_session(max_retries=2)
    session.start()
    # 前两次超时重传，第三次超预算 -> 失败。
    assert decode_frame(session.on_timeout()[0]).type == int(Cmd.START)
    assert session.stats.retransmissions == 1
    assert decode_frame(session.on_timeout()[0]).type == int(Cmd.START)
    assert session.stats.retransmissions == 2
    assert session.on_timeout() == []
    assert session.phase == PHASE_FAILED
    assert "OTA_START" in session.last_message


def test_timeout_before_start_sends_start() -> None:
    session = make_session()
    frames = session.on_timeout()
    assert decode_frame(frames[0]).type == int(Cmd.START)
    assert session.phase == PHASE_STARTING


def test_timeout_does_not_resend_while_device_is_busy() -> None:
    """READY/INSTALLING/WAITING_CONFIRM 阶段设备在忙自己的事，重发只会造成重复擦写。"""

    session = make_session()
    _drive_to_ready(session)
    assert session.phase == PHASE_READY

    assert session.on_timeout() == []
    session.install()
    assert session.phase == PHASE_INSTALLING
    assert session.on_timeout() == []
    session.on_raw_payload(dev_status(session, Phase.PENDING_CONFIRM))
    assert session.phase == PHASE_WAITING_CONFIRM
    assert session.on_timeout() == []


def test_transfer_timeout_retransmits_same_block() -> None:
    session = make_session()
    session.start()
    session.on_raw_payload(dev_ack(session, Result.OK, acked_seq=0, next_seq=0, committed=0))
    assert session.phase == PHASE_TRANSFERRING

    frames = session.on_timeout()
    assert len(frames) == 1
    frame = decode_frame(frames[0])
    assert frame.type == int(Cmd.DATA)
    assert frame.seq == 0
    assert session.stats.retransmissions == 1
    assert session.stats.ack_timeouts == 1
    assert session.stats.last_timeout_seq == 0


def test_transfer_timeout_reports_missing_ack_not_flash_error() -> None:
    session = make_session(max_retries=1)
    session.start()
    session.on_raw_payload(dev_ack(session, Result.OK, next_seq=0, committed=0))

    assert session.on_timeout()
    assert session.on_timeout() == []
    assert session.phase == PHASE_FAILED
    assert session.stats.last_error_code == LOCAL_ACK_TIMEOUT
    assert "第 0 块" in session.last_message
    assert "ACK 超时" in session.last_message


# ---------------------------------------------------------------------------
# 正常推进 / 重复 / 乱序
# ---------------------------------------------------------------------------


def test_ok_ack_advances_and_sends_next_block() -> None:
    session = make_session()
    session.start()
    frames = session.on_raw_payload(dev_ack(session, Result.OK, acked_seq=0, next_seq=1, committed=512))
    assert session.committed_offset == 512
    assert session.next_seq == 1
    assert decode_frame(frames[0]).seq == 1
    assert session.progress_pct == pytest.approx(33.33)


def test_duplicate_ack_advances_without_extra_write() -> None:
    session = make_session()
    session.start()
    frames = session.on_raw_payload(dev_ack(session, Result.DUPLICATE, acked_seq=0, next_seq=1, committed=512))
    assert session.stats.duplicates_confirmed == 1
    assert session.committed_offset == 512
    assert decode_frame(frames[0]).seq == 1


def test_nack_sequence_resyncs_to_device_progress() -> None:
    session = make_session()
    session.start()
    # 设备说它只到第 1 块（即已收 512 字节），PC 必须回退对齐。
    session.committed_offset = 1024
    session.next_seq = 2
    frames = session.on_raw_payload(dev_ack(session, Result.NACK_SEQUENCE, next_seq=1, committed=512))
    assert session.stats.resync_count == 1
    assert session.committed_offset == 512
    assert decode_frame(frames[0]).seq == 1


def test_ack_with_foreign_transfer_id_is_ignored() -> None:
    """上一轮作业的迟到 ACK 不能推动本次进度，否则进度会被别的会话带跑偏。"""

    session = make_session()
    session.start()
    frames = session.on_raw_payload(
        dev_ack(session, Result.OK, acked_seq=5, next_seq=6, committed=3072,
                transfer_id=session.transfer_id ^ 0x1234)
    )
    assert frames == []
    assert session.committed_offset == 0
    assert "不匹配会话" in session.stats.last_error_label


# ---------------------------------------------------------------------------
# 重传预算与退避
# ---------------------------------------------------------------------------


def test_crc_nack_retransmits_then_fails_after_budget() -> None:
    session = make_session(max_retries=3)
    session.start()
    session.on_raw_payload(dev_ack(session, Result.OK, acked_seq=0, next_seq=0, committed=0))

    for _ in range(3):
        frames = session.on_raw_payload(dev_ack(session, Result.NACK_CRC))
        assert decode_frame(frames[0]).seq == 0

    assert session.stats.crc_errors == 3
    assert session.stats.retransmissions == 3
    assert session.on_raw_payload(dev_ack(session, Result.NACK_CRC)) == []
    assert session.phase == PHASE_FAILED
    assert "重传" in session.last_message


def test_busy_nack_backs_off_then_gives_up() -> None:
    session = make_session(max_retries=1, max_busy_retries=2)
    session.start()
    session.on_raw_payload(dev_ack(session, Result.OK, acked_seq=0, next_seq=0, committed=0))

    assert decode_frame(session.on_raw_payload(dev_ack(session, Result.NACK_BUSY))[0]).seq == 0
    assert "退避" in session.last_message
    # 忙不算块重传失败，因此块重试预算不被消耗。
    assert session.on_raw_payload(dev_ack(session, Result.NACK_BUSY)) != []
    assert session.on_raw_payload(dev_ack(session, Result.NACK_BUSY)) == []
    assert session.phase == PHASE_FAILED
    assert "忙" in session.last_message


def test_session_lost_triggers_restart_within_budget() -> None:
    session = make_session(max_retries=1)
    session.start()
    session.on_raw_payload(dev_ack(session, Result.OK, acked_seq=0, next_seq=0, committed=0))

    frames = session.on_raw_payload(dev_ack(session, Result.NACK_SESSION))
    assert session.stats.reconnect_count == 1
    assert decode_frame(frames[0]).type == int(Cmd.START)

    assert session.on_raw_payload(dev_ack(session, Result.NACK_SESSION)) == []
    assert session.phase == PHASE_FAILED
    assert "会话反复失效" in session.last_message


@pytest.mark.parametrize(
    "result",
    [
        Result.NACK_FLASH,
        Result.NACK_HASH,
        Result.NACK_METADATA,
        Result.NACK_RANGE,
        Result.NACK_CONFLICT,
        Result.NACK_STATE,
    ],
)
def test_fatal_nacks_fail_immediately(result: Result) -> None:
    """这些错误重试没有意义（写坏了/元数据不对/越界），必须立刻失败而不是拖时间。"""

    session = make_session()
    session.start()
    session.on_raw_payload(dev_ack(session, Result.OK, acked_seq=0, next_seq=0, committed=0))

    assert session.on_raw_payload(dev_ack(session, result)) == []
    assert session.phase == PHASE_FAILED
    assert session.stats.last_error_code == int(result)


# ---------------------------------------------------------------------------
# FINISH / 安装 / 取消
# ---------------------------------------------------------------------------


def _drive_to_ready(session: OtaSession) -> None:
    session.start()
    session.on_raw_payload(dev_ack(session, Result.OK, acked_seq=0, next_seq=0, committed=0))
    for seq in range(session.total_chunks - 1):
        chunk = session.chunk_size
        session.on_raw_payload(
            dev_ack(session, Result.OK, acked_seq=seq, next_seq=seq + 1,
                    committed=(seq + 1) * chunk)
        )
    frames = session.on_raw_payload(
        dev_ack(session, Result.OK,
                acked_seq=session.total_chunks - 1,
                next_seq=session.total_chunks,
                committed=session.total_bytes)
    )
    assert len(frames) == 1
    assert decode_frame(frames[0]).type == int(Cmd.FINISH)
    assert session.phase == PHASE_FINALIZING

    session.on_raw_payload(
        dev_ack(session, Result.OK,
                acked_seq=session.total_chunks,
                next_seq=session.total_chunks,
                committed=session.total_bytes)
    )


def test_finish_acks_lead_to_ready_then_success() -> None:
    session = make_session()
    _drive_to_ready(session)
    assert session.phase == PHASE_READY
    assert session.progress_pct == 100.0
    assert session.stage == "VERIFYING"

    frames = session.install()
    assert decode_frame(frames[0]).type == int(Cmd.INSTALL)
    assert session.phase == PHASE_INSTALLING

    session.on_raw_payload(dev_status(session, Phase.PENDING_CONFIRM))
    assert session.phase == PHASE_WAITING_CONFIRM

    session.on_raw_payload(dev_boot_confirm(session.image_version.packed, 2))
    assert session.phase == PHASE_SUCCESS
    assert session.trial_attempts == 2
    assert session.finished
    assert session.stage == "SUCCESS"


def test_finish_retransmit_on_timeout() -> None:
    session = make_session()
    session.start()
    session.on_raw_payload(dev_ack(session, Result.OK, acked_seq=0, next_seq=session.total_chunks,
                                   committed=session.total_bytes))
    assert session.phase == PHASE_FINALIZING
    assert session.finish_sent

    frames = session.on_timeout()
    assert decode_frame(frames[0]).type == int(Cmd.FINISH)
    assert session.stats.retransmissions == 1


def test_install_rejected_before_ready() -> None:
    """没到 READY 就安装 = 让设备去装一份不完整的镜像，必须拒绝。"""

    session = make_session()
    session.start()
    assert session.install() == []
    assert session.phase == PHASE_STARTING
    assert "不允许安装" in session.last_message


def test_install_is_not_repeated() -> None:
    session = make_session()
    _drive_to_ready(session)
    assert session.install() != []
    assert session.install() == []


def test_cancel_emits_frame_and_stops() -> None:
    session = make_session()
    session.start()
    frames = session.cancel()
    assert decode_frame(frames[0]).type == int(Cmd.CANCEL)
    assert session.phase == PHASE_CANCELLED
    assert session.stage == "CANCELLED"
    # 已取消的作业不再产生任何帧，也不会被超时驱动复活。
    assert session.cancel() == []
    assert session.on_timeout() == []


def test_cancel_after_install_is_refused() -> None:
    """安装已下发后再取消会让状态机与设备分叉（设备已经在复位路上）。"""

    session = make_session()
    _drive_to_ready(session)
    session.install()
    assert session.cancel() == []
    assert session.phase == PHASE_INSTALLING


def test_query_emits_query_frame() -> None:
    session = make_session()
    frames = session.query()
    assert decode_frame(frames[0]).type == int(Cmd.QUERY)


# ---------------------------------------------------------------------------
# STATUS 驱动
# ---------------------------------------------------------------------------


@pytest.mark.parametrize(
    "device_phase,expected",
    [
        (Phase.INSTALLING, PHASE_INSTALLING),
        (Phase.PENDING_CONFIRM, PHASE_WAITING_CONFIRM),
        (Phase.RECOVERING, PHASE_WAITING_CONFIRM),
        (Phase.READY, PHASE_READY),
        (Phase.CONFIRMED, PHASE_SUCCESS),
    ],
)
def test_status_phase_mapping(device_phase: Phase, expected: str) -> None:
    session = make_session()
    session.start()
    session.on_raw_payload(dev_status(session, device_phase))
    assert session.phase == expected


def test_status_confirmed_marks_success() -> None:
    session = make_session()
    _drive_to_ready(session)
    session.install()
    session.on_raw_payload(dev_status(session, Phase.CONFIRMED))
    assert session.phase == PHASE_SUCCESS
    assert session.finished
    assert session.committed_offset == session.total_bytes


def test_status_failed_marks_failure() -> None:
    session = make_session()
    session.start()
    session.on_raw_payload(dev_status(session, Phase.FAILED, result=Result.NACK_HASH))
    assert session.phase == PHASE_FAILED
    assert session.stats.last_error_code == int(Result.NACK_HASH)


def test_status_receiving_behind_triggers_resync() -> None:
    """设备进度落后于本地时必须以设备为准回退：设备才是唯一可信的进度源。"""

    session = make_session()
    session.start()
    session.committed_offset = 1024
    session.next_seq = 2
    session.phase = PHASE_TRANSFERRING

    frames = session.on_raw_payload(dev_status(session, Phase.RECEIVING, committed=512))
    assert session.stats.resync_count == 1
    assert session.committed_offset == 512
    assert decode_frame(frames[0]).seq == 1


def test_status_receiving_ahead_does_not_rewind_local() -> None:
    session = make_session()
    session.start()
    session.committed_offset = 512
    session.next_seq = 1
    session.phase = PHASE_TRANSFERRING

    assert session.on_raw_payload(dev_status(session, Phase.RECEIVING, committed=1024)) == []
    assert session.committed_offset == 512


def test_status_is_accepted_after_reset_with_zero_transfer_id() -> None:
    """复位后设备上报的 transfer_id 是 0（RAM 会话已丢），绝不能因此丢弃状态。"""

    session = make_session()
    _drive_to_ready(session)
    session.install()
    raw = dev_status(session, Phase.CONFIRMED, transfer_id=0)
    assert decode_frame(raw).transfer_id == 0
    session.on_raw_payload(raw)
    assert session.phase == PHASE_SUCCESS


def test_stale_zero_transfer_status_cannot_advance_new_job() -> None:
    """上一轮复位后的迟到状态不能把刚创建的新作业推进到 READY。"""

    session = make_session()
    session.start()
    session.on_raw_payload(dev_status(session, Phase.READY, transfer_id=0))
    assert session.phase == PHASE_STARTING
    assert "忽略不匹配会话" in session.stats.last_error_label


def test_post_reboot_status_with_other_version_is_ignored() -> None:
    session = make_session()
    _drive_to_ready(session)
    session.install()
    session.on_raw_payload(
        dev_status(
            session,
            Phase.CONFIRMED,
            transfer_id=0,
            image_version=ImageVersion(9, 9, 9, 9).packed,
        )
    )
    assert session.phase == PHASE_INSTALLING


# ---------------------------------------------------------------------------
# BOOT_CONFIRM
# ---------------------------------------------------------------------------


def test_boot_confirm_matching_version_succeeds() -> None:
    session = make_session()
    _drive_to_ready(session)
    session.install()
    session.on_raw_payload(dev_boot_confirm(session.image_version.packed, 1))
    assert session.phase == PHASE_SUCCESS
    assert session.trial_attempts == 1
    assert "试运行第 1 次" in session.last_message


def test_boot_confirm_other_version_is_ignored() -> None:
    """别的版本的确认不能算本次成功——否则服务器会误报升级成功。"""

    session = make_session()
    _drive_to_ready(session)
    session.install()
    other = ImageVersion(9, 9, 9, 9).packed
    assert session.on_raw_payload(dev_boot_confirm(other, 1)) == []
    assert session.phase == PHASE_INSTALLING
    assert "其它版本" in session.stats.last_error_label


def test_boot_confirm_zero_attempts_message() -> None:
    session = make_session()
    _drive_to_ready(session)
    session.install()
    session.on_raw_payload(dev_boot_confirm(session.image_version.packed, 0))
    assert session.phase == PHASE_SUCCESS
    assert "试运行" not in session.last_message


# ---------------------------------------------------------------------------
# 上行载荷容错
# ---------------------------------------------------------------------------


def test_garbage_payload_is_silently_dropped() -> None:
    """不是本协议帧就静默丢弃：订阅主题上的噪声不能触发任何行为。"""

    session = make_session()
    session.start()
    assert session.on_raw_payload(b'{"cmd":"upgrade"}') == []
    assert session.on_raw_payload(b"") == []
    assert session.stats.crc_errors == 0


def test_bad_crc_uplink_is_counted_but_ignored() -> None:
    """是协议帧但 CRC 坏了：计数一次（链路在破坏字节），但不改变状态。"""

    session = make_session()
    session.start()
    good = dev_ack(session, Result.OK, acked_seq=0, next_seq=1, committed=512)
    damaged = bytearray(good)
    damaged[-1] ^= 0xFF
    assert session.on_raw_payload(bytes(damaged)) == []
    assert session.stats.crc_errors == 1
    assert session.committed_offset == 0


def test_peer_bound_types_on_downlink_are_ignored() -> None:
    """把"只有 PC 会发"的帧贴回下行时，PC 必须静默丢弃，否则两端互相回应形成回环。

    注意这里刻意**不包含 ACK/STATUS/BOOT_CONFIRM**：那三个正是 PC 的合法输入。
    两个方向的集合是不相交的，这正是双向回环防护能成立的原因；
    如果把它们混在一起测，就会误以为"收到 ACK 不该有任何反应"，
    而那恰恰是主链路的第一步。
    """

    session = make_session()
    session.start()
    assert int(Cmd.ACK) in {int(c) for c in (Cmd.ACK, Cmd.STATUS, Cmd.BOOT_CONFIRM)}

    for cmd in (Cmd.DATA, Cmd.FINISH, Cmd.QUERY, Cmd.START, Cmd.CANCEL, Cmd.INSTALL):
        raw = encode_frame(cmd, session.transfer_id, 0, 0, b"")
        assert session.on_raw_payload(raw) == [], f"{cmd.name} 不应触发任何回帧"


def test_malformed_ack_payload_is_ignored() -> None:
    session = make_session()
    session.start()
    short_ack = encode_frame(Cmd.ACK, session.transfer_id, 0, 0, b"\x00" * 4)
    assert session.on_raw_payload(short_ack) == []
    assert session.committed_offset == 0


# ---------------------------------------------------------------------------
# 元信息
# ---------------------------------------------------------------------------


def test_transfer_id_is_nonzero() -> None:
    assert make_transfer_id() != 0
    with pytest.raises(ValueError):
        make_session(transfer_id=0)


def test_stage_order_covers_all_reported_stages() -> None:
    keys = {key for key, _ in STAGE_ORDER}
    assert keys == {
        "WAITING_DEVICE", "ERASING", "DOWNLOADING",
        "VERIFYING", "REBOOTING", "CONFIRMING", "SUCCESS",
    }
    # _drive_to_ready 走完后应处于 VERIFYING 节点（已校验、待安装）。
    session = make_session()
    _drive_to_ready(session)
    assert session.stage in keys


def test_as_dict_reports_progress_and_stats() -> None:
    session = make_session()
    _drive_to_ready(session)
    info = session.as_dict()
    assert info["phase"] == PHASE_READY
    assert info["progress_pct"] == 100.0
    assert info["committed_offset"] == session.total_bytes
    assert info["total_chunks"] == session.total_chunks
    assert info["image_version"] == "1.2.3.4"
    assert info["firmware_sha256"] == session.manifest.firmware_sha256.hex()
    assert info["device_model"] == MODEL
    assert isinstance(info["stats"], dict)


def test_empty_firmware_rejected() -> None:
    with pytest.raises(ValueError):
        make_session(b"")


def test_bad_chunk_size_rejected() -> None:
    with pytest.raises(ValueError):
        OtaSession(
            device_id="d", request_id="r", firmware=b"\x01",
            version=VERSION, device_model=MODEL, chunk_size=0,
        )
    with pytest.raises(ValueError):
        OtaSession(
            device_id="d", request_id="r", firmware=b"\x01",
            version=VERSION, device_model=MODEL, chunk_size=1025,
        )
