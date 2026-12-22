"""PC 侧 OTA 会话驱动（Stop-and-Wait 发起端）。

职责边界刻意收得很窄：**本模块不碰 MQTT、不碰时间、不碰数据库**。
它只做一件事——"给定设备回了一帧，我接下来该发什么帧"。

这样设计的原因是：OTA 最容易出错的不是编解码，而是重传/重同步/断电续传这些
时序分支。把它们写成一个纯状态机之后，测试可以同步地喂事件、断言输出，
不需要真实网络、不需要 sleep，也不存在"测试通过但实机跑不通"的中间地带。

对外只有五个入口（都返回"本次应当发送的帧列表"）：

- :meth:`OtaSession.start`      —— 建会话，发 OTA_START
- :meth:`OtaSession.on_frame`   —— 收到设备上行帧（ACK / STATUS / BOOT_CONFIRM）
- :meth:`OtaSession.on_timeout` —— 等待超时，重传或判定失败
- :meth:`OtaSession.query`      —— 主动查询设备可信进度
- :meth:`OtaSession.install` / :meth:`OtaSession.cancel`

调用方（``mqtt_service``）负责发帧、计时、把状态写库；测试则用假设备直接驱动。

重同步不变量：**进度永远以设备回报的 ACK 为准**，本地不做乐观前移。
ACK 里的 ``next_expected_seq`` / ``committed_offset`` 是设备"已落盘并已持久化提交"
的进度，本地据此覆盖自己的计数即可同时正确处理正常推进、重复块、
乱序（NACK_SEQUENCE 会让设备告诉我们要从哪块重来）与断电续传四种情况。
"""

from __future__ import annotations

import hashlib
import secrets
from dataclasses import dataclass
from typing import Final

from .ota_protocol import (
    DEFAULT_CHUNK_SIZE,
    Ack,
    BootConfirm,
    Cmd,
    Frame,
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
    decode_status,
    encode_frame,
    encode_install_request,
    encode_manifest,
)

# ---------------------------------------------------------------------------
# 本地会话阶段
# ---------------------------------------------------------------------------

PHASE_PENDING: Final[str] = "PENDING"
PHASE_STARTING: Final[str] = "STARTING"
PHASE_TRANSFERRING: Final[str] = "TRANSFERRING"
PHASE_FINALIZING: Final[str] = "FINALIZING"
PHASE_READY: Final[str] = "READY"
PHASE_INSTALLING: Final[str] = "INSTALLING"
PHASE_WAITING_CONFIRM: Final[str] = "WAITING_CONFIRM"
PHASE_SUCCESS: Final[str] = "SUCCESS"
PHASE_FAILED: Final[str] = "FAILED"
PHASE_CANCELLED: Final[str] = "CANCELLED"

#: 前端展示用的阶段顺序，与设计书 9.1 的进度条一致。
STAGE_ORDER: Final[tuple[tuple[str, str], ...]] = (
    ("WAITING_DEVICE", "等待设备"),
    ("ERASING", "擦除暂存区"),
    ("DOWNLOADING", "下载"),
    ("VERIFYING", "校验"),
    ("REBOOTING", "重启安装"),
    ("CONFIRMING", "自检确认"),
    ("SUCCESS", "成功"),
)

#: 本地阶段 -> 进度条阶段下标，供前端直接把 phase 映射到第几个节点。
PHASE_TO_STAGE: Final[dict[str, str]] = {
    PHASE_PENDING: "WAITING_DEVICE",
    PHASE_STARTING: "ERASING",
    PHASE_TRANSFERRING: "DOWNLOADING",
    PHASE_FINALIZING: "VERIFYING",
    PHASE_READY: "VERIFYING",
    PHASE_INSTALLING: "REBOOTING",
    PHASE_WAITING_CONFIRM: "CONFIRMING",
    PHASE_SUCCESS: "SUCCESS",
}

#: 本地阶段含义说明（给前端与日志用）。
PHASE_LABELS: Final[dict[str, str]] = {
    PHASE_PENDING: "已创建，等待下发",
    PHASE_STARTING: "正在与设备建立会话",
    PHASE_TRANSFERRING: "正在分块下发固件",
    PHASE_FINALIZING: "正在请求整镜像校验",
    PHASE_READY: "设备已校验通过，等待安装",
    PHASE_INSTALLING: "设备正在重启安装",
    PHASE_WAITING_CONFIRM: "新固件试运行中，等待自检确认",
    PHASE_SUCCESS: "升级成功",
    PHASE_FAILED: "升级失败",
    PHASE_CANCELLED: "已取消",
}

#: 设备 NACK 中"重试没有意义"的那些：直接判失败，避免白白拖时间。
FATAL_RESULTS: Final[frozenset[int]] = frozenset(
    {
        int(Result.NACK_FLASH),
        int(Result.NACK_HASH),
        int(Result.NACK_METADATA),
        int(Result.NACK_RANGE),
        int(Result.NACK_CONFLICT),
    }
)

#: 设备 NACK 中"应当退避后重试"的那些。
BACKOFF_RESULTS: Final[frozenset[int]] = frozenset({int(Result.NACK_BUSY)})

# 仅用于服务端作业结果；设备协议中的 NACK_FLASH=4 不代表 ACK 超时。
LOCAL_ACK_TIMEOUT = 13


def make_transfer_id() -> int:
    """生成一个非 0 的 32 位会话 ID。

    非 0 是硬要求：设备侧 ``BOOT_CONFIRM`` 刻意用 transfer_id = 0 表示"复位后
    已无 RAM 会话"，若服务器的会话号也可能是 0，两者在同一主题上就无法区分。
    """

    while True:
        value = secrets.randbits(32)
        if value != 0:
            return value


@dataclass
class SessionStats:
    """设计书 9.1 要求的统计项。"""

    blocks_sent: int = 0
    retransmissions: int = 0
    crc_errors: int = 0
    reconnect_count: int = 0
    duplicates_confirmed: int = 0
    acks_received: int = 0
    status_reports: int = 0
    resync_count: int = 0
    ack_timeouts: int = 0
    last_timeout_seq: int = -1
    last_error_code: int = 0
    last_error_label: str = ""

    def as_dict(self) -> dict[str, int | str]:
        return {
            "blocks_sent": self.blocks_sent,
            "retransmissions": self.retransmissions,
            "crc_errors": self.crc_errors,
            "reconnect_count": self.reconnect_count,
            "duplicates_confirmed": self.duplicates_confirmed,
            "acks_received": self.acks_received,
            "status_reports": self.status_reports,
            "resync_count": self.resync_count,
            "ack_timeouts": self.ack_timeouts,
            "last_timeout_seq": self.last_timeout_seq,
            "last_error_code": self.last_error_code,
            "last_error_label": self.last_error_label,
        }


class OtaSession:
    """单个 OTA 作业的发起端状态机。

    :param firmware: 完整固件字节。用 ``bytes`` 而不是路径，是因为
        "发送中的固件被外部改动"是 OTA 最隐蔽的一类 bug；一旦进来就冻结。
    """

    def __init__(
        self,
        *,
        device_id: str,
        request_id: str,
        firmware: bytes,
        version: ImageVersion,
        device_model: str,
        chunk_size: int = DEFAULT_CHUNK_SIZE,
        transfer_id: int | None = None,
        max_retries: int = 5,
        max_busy_retries: int = 20,
    ) -> None:
        if not firmware:
            raise ValueError("固件不能为空")
        if chunk_size < 1 or chunk_size > 1024:
            raise ValueError(f"chunk_size 非法：{chunk_size}")

        self.device_id = device_id
        self.request_id = request_id
        self.firmware = firmware
        self.chunk_size = chunk_size
        self.transfer_id = transfer_id if transfer_id is not None else make_transfer_id()
        if self.transfer_id == 0:
            raise ValueError("transfer_id 不能为 0（与设备侧 BOOT_CONFIRM 的占位值冲突）")
        self.max_retries = max_retries
        self.max_busy_retries = max_busy_retries

        self.manifest = Manifest.build(
            device_model=device_model,
            version=version,
            firmware_size=len(firmware),
            firmware_sha256=self._sha256(firmware),
            firmware_crc32=crc32_ieee(firmware),
            chunk_size=chunk_size,
        )

        self.phase: str = PHASE_PENDING
        #: 设备已确认并持久化提交的字节数（唯一可信进度）。
        self.committed_offset: int = 0
        #: 下一块序号；与 committed_offset 由同一次 ACK 一起同步，不会各走各的。
        self.next_seq: int = 0
        self.finish_sent: bool = False
        self.install_sent: bool = False
        #: 设备在 BOOT_CONFIRM 里上报的试运行次数（0 表示未走试运行）。
        self.trial_attempts: int = 0
        self.stats = SessionStats()
        self.last_message: str = PHASE_LABELS[PHASE_PENDING]

        self._block_retries = 0
        self._busy_retries = 0

    # ------------------------------------------------------------------
    # 只读视图
    # ------------------------------------------------------------------

    @staticmethod
    def _sha256(data: bytes) -> bytes:
        return hashlib.sha256(data).digest()

    @property
    def total_bytes(self) -> int:
        return self.manifest.firmware_size

    @property
    def total_chunks(self) -> int:
        return self.manifest.total_chunks

    @property
    def progress_pct(self) -> float:
        if self.total_bytes <= 0:
            return 0.0
        return round(100.0 * self.committed_offset / self.total_bytes, 2)

    @property
    def image_version(self) -> ImageVersion:
        return self.manifest.version

    @property
    def finished(self) -> bool:
        return self.phase in (PHASE_SUCCESS, PHASE_FAILED, PHASE_CANCELLED)

    @property
    def stage(self) -> str:
        """进度条阶段键，供前端直接使用。"""

        if self.phase == PHASE_FAILED:
            return "FAILED"
        if self.phase == PHASE_CANCELLED:
            return "CANCELLED"
        return PHASE_TO_STAGE.get(self.phase, "WAITING_DEVICE")

    # ------------------------------------------------------------------
    # 内部：构造待发帧
    # ------------------------------------------------------------------

    def _chunk_length(self, seq: int) -> int:
        """第 ``seq`` 块的载荷长度：最后一块是余数，其余恰好 chunk_size。

        必须与设备端 ``expected_chunk_length`` 一致——设备对长度是严格比较的，
        多一个字节会直接 NACK_RANGE，而不是"宽容接受"。
        """

        remaining = self.total_bytes - seq * self.chunk_size
        return min(self.chunk_size, remaining)

    def _data_frame(self, seq: int) -> bytes:
        offset = seq * self.chunk_size
        length = self._chunk_length(seq)
        payload = self.firmware[offset : offset + length]
        if len(payload) != length:
            raise RuntimeError(
                f"内部错误：seq={seq} 需要 {length} 字节，实际只有 {len(payload)}"
            )
        return encode_frame(Cmd.DATA, self.transfer_id, seq, offset, payload)

    def _start_frame(self) -> bytes:
        return encode_frame(Cmd.START, self.transfer_id, 0, 0, encode_manifest(self.manifest))

    def _send_next_data(self) -> list[bytes]:
        if self.next_seq >= self.total_chunks:
            return self._send_finish()
        self.stats.blocks_sent += 1
        return [self._data_frame(self.next_seq)]

    def _send_finish(self) -> list[bytes]:
        self.finish_sent = True
        self.phase = PHASE_FINALIZING
        self.last_message = "已发送全部分块，等待设备整镜像校验"
        return [encode_frame(Cmd.FINISH, self.transfer_id, self.total_chunks, self.total_bytes)]

    def _fail(self, result_code: int, message: str) -> list[bytes]:
        self.phase = PHASE_FAILED
        self.stats.last_error_code = int(result_code)
        self.stats.last_error_label = message
        self.last_message = message
        return []

    # ------------------------------------------------------------------
    # 入口 1：建会话
    # ------------------------------------------------------------------

    def start(self) -> list[bytes]:
        """发起/恢复会话。

        不需要区分"新建"和"续传"：设备侧收到 START 时会自己判断暂存区里
        是否有匹配的持久化进度，并把可信 ``committed_offset`` 放进 ACK。
        服务器据此续发即可——**进度判断权在设备**，这是断电续传的关键。
        """

        self.phase = PHASE_STARTING
        self.last_message = "已发送 OTA_START，等待设备确认"
        self.finish_sent = False
        self._block_retries = 0
        return [self._start_frame()]

    # ------------------------------------------------------------------
    # 入口 2：收到设备上行帧
    # ------------------------------------------------------------------

    def on_frame(self, frame: Frame) -> list[bytes]:
        """处理一帧设备上行消息，返回本次要发送的帧。"""

        if frame.type == Cmd.ACK:
            return self._on_ack(frame)
        if frame.type == Cmd.STATUS:
            return self._on_status(frame)
        if frame.type == Cmd.BOOT_CONFIRM:
            return self._on_boot_confirm(frame)
        # 其余方向（DATA/START/FINISH/CANCEL/QUERY/INSTALL）不可能来自设备，
        # 说明主题配反或有人在回环，静默丢弃即可，不要回应（回应会形成回环）。
        self.stats.last_error_label = f"忽略非上行帧 type=0x{frame.type:02X}"
        return []

    def on_raw_payload(self, payload: bytes) -> list[bytes]:
        """便利封装：先解码再交给 :meth:`on_frame`。

        解码失败要区分两种情况（与设备侧 ``gw_ota_transport`` 同规则）：
        不是本协议帧 → 静默丢弃；是协议帧但非法 → 记账为一次 CRC 类错误。
        后者通常意味着链路在破坏字节，值得让运维看见。
        """

        try:
            frame = decode_frame(payload)
        except OtaProtocolError as exc:
            if exc.reason in (
                OtaProtocolError.BAD_CRC,
                OtaProtocolError.BAD_LENGTH,
                OtaProtocolError.BAD_TYPE,
            ):
                self.stats.crc_errors += 1
                self.stats.last_error_label = f"收到非法上行帧：{exc}"
            return []
        return self.on_frame(frame)

    def _on_ack(self, frame: Frame) -> list[bytes]:
        try:
            ack = decode_ack(frame.payload)
        except OtaProtocolError as exc:
            self.stats.last_error_label = f"ACK 载荷非法：{exc}"
            return []

        self.stats.acks_received += 1
        self.stats.last_error_code = int(ack.result_code)
        self.stats.last_error_label = ack.result_label

        # 会话号不匹配：可能是上一轮作业的迟到 ACK。不处理，更不能让它推动进度。
        if ack.transfer_id != self.transfer_id:
            self.stats.last_error_label = (
                f"忽略不匹配会话的 ACK：期望 {self.transfer_id:#010x}，"
                f"收到 {ack.transfer_id:#010x}"
            )
            return []

        result = int(ack.result_code)

        if result == int(Result.OK) or result == int(Result.DUPLICATE):
            if result == int(Result.DUPLICATE):
                self.stats.duplicates_confirmed += 1
            return self._advance(ack)

        if result == int(Result.NACK_SEQUENCE):
            # 设备明确告诉我们它期望哪一块 —— 直接重同步，不算一次无效重传。
            return self._resync(ack, "设备要求重新对齐序号")

        if result in BACKOFF_RESULTS:
            self._busy_retries += 1
            if self._busy_retries > self.max_busy_retries:
                return self._fail(result, "设备持续返回忙，放弃本次升级")
            return self._resend_without_budget(f"设备忙，退避重试第 {self._busy_retries} 次")

        if result == int(Result.NACK_CRC) or result == int(Result.NACK_BAD_FRAME):
            # 链路把字节改了：同一块重发。设备端对同序号重复块会做内容比对，
            # 因此重发是幂等安全的。
            self.stats.crc_errors += 1
            return self._retransmit_current()

        if result == int(Result.NACK_SESSION):
            # 设备已经不认识这个会话了（例如它自己被复位过）。
            # 重新 START 即可：设备会按暂存区里的持久化进度回报可信偏移。
            self.stats.reconnect_count += 1
            if self.stats.reconnect_count > self.max_retries:
                return self._fail(result, "会话反复失效，放弃本次升级")
            self.last_message = "设备已丢失会话，重新建立"
            self._block_retries = 0
            return self.start()

        if result == int(Result.NACK_STATE):
            # 设备当前状态不允许收数据。若它其实已经就绪（DOWNLOAD_READY），
            # 那说明我们只需要继续推进而不是判死。
            self.last_message = "设备当前状态不接受数据块"
            return self._fail(result, "设备当前状态不接受数据块")

        if result in FATAL_RESULTS:
            return self._fail(result, ack.result_label)

        return self._fail(result, f"未处理的设备应答：{ack.result_label}")

    def _advance(self, ack: Ack) -> list[bytes]:
        """以设备回报为准推进进度，然后发下一块或 FINISH。"""

        self._block_retries = 0
        self._busy_retries = 0
        self.committed_offset = min(ack.committed_offset, self.total_bytes)
        self.next_seq = ack.next_expected_seq

        if self.phase == PHASE_STARTING:
            self.phase = PHASE_TRANSFERRING
            self.last_message = (
                f"设备确认会话，从第 {self.next_seq} 块继续"
                if self.next_seq > 0
                else "设备确认会话，开始下发固件"
            )
        elif self.phase == PHASE_FINALIZING:
            # FINISH 被接受 = 设备整镜像校验通过。
            self.phase = PHASE_READY
            self.last_message = "设备已校验通过，可以下发安装指令"
            return []

        # 设备认为已经收满：直接进 FINISH。
        if self.next_seq >= self.total_chunks:
            if self.finish_sent:
                self.phase = PHASE_READY
                self.last_message = "设备已校验通过，可以下发安装指令"
                return []
            return self._send_finish()

        self.phase = PHASE_TRANSFERRING
        return self._send_next_data()

    def _resync(self, ack: Ack, reason: str) -> list[bytes]:
        self.stats.resync_count += 1
        self.committed_offset = min(ack.committed_offset, self.total_bytes)
        self.next_seq = ack.next_expected_seq
        self._block_retries = 0
        self.last_message = f"{reason}：设备期望第 {self.next_seq} 块"
        if self.next_seq >= self.total_chunks:
            if self.finish_sent:
                self.phase = PHASE_READY
                return []
            return self._send_finish()
        self.phase = PHASE_TRANSFERRING
        return self._send_next_data()

    def _frame_to_resend(self) -> bytes:
        """当前应当重发的那一帧。纯函数式取值，不动任何计数。"""

        if self.phase == PHASE_FINALIZING or self.next_seq >= self.total_chunks:
            return encode_frame(
                Cmd.FINISH, self.transfer_id, self.total_chunks, self.total_bytes
            )
        return self._data_frame(self.next_seq)

    def _retransmit_current(self, *, timed_out: bool = False) -> list[bytes]:
        """重发当前块；超出块重传预算则判失败。

        重发的是 ``next_seq`` 对应的块，而不是"上次发过的那块"——因为设备
        从未前移过序号，两者本就相同，用 next_seq 可以避免维护第二份状态。
        """

        if timed_out:
            self.stats.ack_timeouts += 1
            self.stats.last_timeout_seq = self.next_seq
        self._block_retries += 1
        if self._block_retries > self.max_retries:
            if timed_out:
                return self._fail(
                    LOCAL_ACK_TIMEOUT,
                    f"第 {self.next_seq} 块等待设备 ACK 超时，重传 {self.max_retries} 次仍无确认",
                )
            return self._fail(
                int(Result.NACK_CRC),
                f"第 {self.next_seq} 块连续被设备拒绝，重传 {self.max_retries} 次仍未通过",
            )
        self.stats.retransmissions += 1
        self.last_message = f"重传第 {self.next_seq} 块（第 {self._block_retries} 次）"
        return [self._frame_to_resend()]

    def _resend_without_budget(self, message: str) -> list[bytes]:
        """重发当前帧但**不消耗块重传预算**。

        用于 NACK_BUSY：设备只是暂时忙，重试本身是正确的动作，不该被当作
        "这一块传不过去"。若在这里扣预算，一次轻微拥塞就会把作业判死。
        对应的次数上限由 ``max_busy_retries`` 单独兜住。
        """

        self.stats.retransmissions += 1
        self.last_message = message
        return [self._frame_to_resend()]

    def _on_status(self, frame: Frame) -> list[bytes]:
        try:
            report: StatusReport = decode_status(frame.payload)
        except OtaProtocolError as exc:
            self.stats.last_error_label = f"STATUS 载荷非法：{exc}"
            return []

        self.stats.status_reports += 1
        # 下载阶段只接受当前会话号。设备复位后允许 transfer_id=0，但仅限本地已经
        # 进入安装/确认阶段，且设备上报的镜像版本与本作业一致。否则上一轮 OTA 的
        # 迟到 STATUS 会把刚创建的新作业错误推进到 READY/INSTALLING。
        same_session = frame.transfer_id == self.transfer_id
        post_reboot_status = (
            frame.transfer_id == 0
            and self.phase in (PHASE_INSTALLING, PHASE_WAITING_CONFIRM)
            and report.image_version == self.image_version.packed
        )
        if not same_session and not post_reboot_status:
            self.stats.last_error_label = (
                f"忽略不匹配会话的 STATUS：期望 {self.transfer_id:#010x}，"
                f"收到 {frame.transfer_id:#010x}"
            )
            return []

        self.last_message = f"设备状态：{report.phase_label}"

        if report.phase == int(Phase.CONFIRMED):
            self.phase = PHASE_SUCCESS
            self.committed_offset = self.total_bytes
            self.last_message = "设备已确认新固件自检通过，升级成功"
            return []
        if report.phase == int(Phase.FAILED):
            return self._fail(report.result_code, "设备上报升级失败")
        if report.phase == int(Phase.PENDING_CONFIRM):
            self.phase = PHASE_WAITING_CONFIRM
            return []
        if report.phase == int(Phase.INSTALLING):
            self.phase = PHASE_INSTALLING
            return []
        if report.phase == int(Phase.RECOVERING):
            self.phase = PHASE_WAITING_CONFIRM
            self.last_message = "设备正在回滚恢复，等待最终结果"
            return []
        if report.phase == int(Phase.READY):
            self.phase = PHASE_READY
            self.committed_offset = max(self.committed_offset, min(report.committed_offset, self.total_bytes))
            return []
        if report.phase == int(Phase.RECEIVING):
            # 设备说它在下，且给了可信偏移。若它落后于我们，重同步过去。
            device_offset = min(report.committed_offset, self.total_bytes)
            if device_offset < self.committed_offset and self.phase == PHASE_TRANSFERRING:
                self.stats.resync_count += 1
                self.committed_offset = device_offset
                self.next_seq = device_offset // self.chunk_size
                if device_offset % self.chunk_size:
                    self.next_seq += 1
                self.last_message = f"设备进度落后，从第 {self.next_seq} 块重新对齐"
                return self._send_next_data()
            return []
        return []

    def _on_boot_confirm(self, frame: Frame) -> list[bytes]:
        try:
            confirm: BootConfirm = decode_boot_confirm(frame.payload)
        except OtaProtocolError as exc:
            self.stats.last_error_label = f"BOOT_CONFIRM 载荷非法：{exc}"
            return []

        # 设备刻意用 transfer_id=0 上报（复位后 RAM 会话已丢），所以只能按
        # "设备 + 镜像版本"对齐。版本不符说明这是上一轮的迟到确认，不能算本次成功。
        if confirm.image_version != self.image_version.packed:
            self.stats.last_error_label = (
                f"忽略其它版本的 BOOT_CONFIRM：{confirm.version} != {self.image_version}"
            )
            return []

        self.trial_attempts = confirm.trial_attempts
        self.phase = PHASE_SUCCESS
        self.committed_offset = self.total_bytes
        self.last_message = (
            f"设备开机自检通过（试运行第 {confirm.trial_attempts} 次）"
            if confirm.trial_attempts
            else "设备开机自检通过"
        )
        return []

    def confirm_running_version(self) -> None:
        """Accept a matching post-reboot registration as redundant confirmation.

        The preferred proof remains ``BOOT_CONFIRM``. A freshly booted full App also
        publishes its firmware version in the V3 REGISTER frame, however, and that is
        independent evidence that the new image reached its network task. Treating it
        as a fallback prevents a lost BOOT_CONFIRM packet from leaving the UI at 91%.
        """

        if self.phase not in (PHASE_INSTALLING, PHASE_WAITING_CONFIRM):
            return
        self.phase = PHASE_SUCCESS
        self.committed_offset = self.total_bytes
        self.last_message = "目标版本已启动并完成设备注册，升级成功"

    def fail_install_confirmation(self, message: str) -> None:
        """Converge a post-install job that never produced an App confirmation."""

        if self.phase not in (PHASE_INSTALLING, PHASE_WAITING_CONFIRM):
            return
        self._fail(int(Result.NACK_STATE), message)

    # ------------------------------------------------------------------
    # 入口 3：超时
    # ------------------------------------------------------------------

    def on_timeout(self) -> list[bytes]:
        """等待设备回包超时。重传尚未被确认的那一帧。"""

        if self.finished:
            return []
        if self.phase == PHASE_PENDING:
            return self.start()
        if self.phase in (PHASE_READY, PHASE_INSTALLING, PHASE_WAITING_CONFIRM):
            # 这几步在等设备自己的动作（写 Flash / 重启 / 试运行），
            # 盲目重发指令只会让设备重复擦写，因此只提示不重发。
            self.last_message = f"等待设备完成当前步骤（{PHASE_LABELS.get(self.phase, self.phase)}）"
            return []
        if self.install_sent:
            return []
        if self.finish_sent:
            # 不在调用前额外加计数：_retransmit_current 内部已经记过一次，
            # 早先在这里再加一次会让"重传次数"统计翻倍。
            return self._retransmit_current(timed_out=True)
        if self.phase == PHASE_STARTING:
            return self._retransmit_start()
        return self._retransmit_current(timed_out=True)

    def _retransmit_start(self) -> list[bytes]:
        self._block_retries += 1
        if self._block_retries > self.max_retries:
            return self._fail(int(Result.NACK_SESSION), "设备未响应 OTA_START，放弃本次升级")
        self.stats.retransmissions += 1
        self.last_message = f"重传 OTA_START（第 {self._block_retries} 次）"
        return [self._start_frame()]

    # ------------------------------------------------------------------
    # 入口 4/5：查询、安装、取消
    # ------------------------------------------------------------------

    def query(self) -> list[bytes]:
        """主动查询设备可信进度。设备会以 OTA_STATUS 回应。"""

        self.last_message = "已发送 OTA_QUERY"
        return [encode_frame(Cmd.QUERY, self.transfer_id, 0, self.committed_offset)]

    def install(self) -> list[bytes]:
        """请求设备安装已下载完成的镜像。

        只在设备回报 READY（即 DOWNLOAD_READY）之后才允许调用：过早下发安装
        会让设备去安装一份不完整的镜像，这是设计书 7.4 明确要避免的。
        """

        if self.phase != PHASE_READY:
            self.last_message = f"当前阶段 {self.phase} 不允许安装"
            return []
        self.install_sent = True
        self.phase = PHASE_INSTALLING
        self.last_message = "已下发安装指令，设备即将重启"
        return [
            encode_frame(
                Cmd.INSTALL,
                self.transfer_id,
                0,
                self.total_bytes,
                encode_install_request(self.image_version.packed),
            )
        ]

    def cancel(self) -> list[bytes]:
        """取消尚未安装的作业。设备会把持久化状态置为 EMPTY。"""

        if self.finished or self.install_sent:
            return []
        self.phase = PHASE_CANCELLED
        self.last_message = "已取消"
        return [encode_frame(Cmd.CANCEL, self.transfer_id, 0, self.committed_offset)]

    def stop_install_tracking(self) -> None:
        """Stop server-side tracking after INSTALL without pretending to undo it."""

        if self.finished or not self.install_sent:
            return
        self.phase = PHASE_CANCELLED
        self.last_message = "安装命令已下发，已停止后台跟踪"

    # ------------------------------------------------------------------
    # 序列化：用于落库与后端重启后恢复
    # ------------------------------------------------------------------

    def as_dict(self) -> dict[str, object]:
        return {
            "request_id": self.request_id,
            "device_id": self.device_id,
            "transfer_id": self.transfer_id,
            "phase": self.phase,
            "stage": self.stage,
            "phase_label": PHASE_LABELS.get(self.phase, self.phase),
            "message": self.last_message,
            "committed_offset": self.committed_offset,
            "total_bytes": self.total_bytes,
            "next_seq": self.next_seq,
            "total_chunks": self.total_chunks,
            "chunk_size": self.chunk_size,
            "progress_pct": self.progress_pct,
            "trial_attempts": self.trial_attempts,
            "image_version": str(self.image_version),
            "image_version_packed": self.image_version.packed,
            "firmware_sha256": self.manifest.firmware_sha256.hex(),
            "device_model": self.manifest.device_model,
            "stats": self.stats.as_dict(),
        }
