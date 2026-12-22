"""OTA 作业编排器：把会话驱动接到 MQTT 与数据库上。

分层很关键，这里说明每层负责什么，避免以后把逻辑塞错地方：

- :mod:`ota_protocol` —— 字节。谁都不许绕过它手工拼帧。
- :mod:`ota_session`  —— 时序。纯粹的状态机，"收到什么该发什么"。
- **本模块**          —— 编排。作业生命周期、数据库落盘、超时泵、
                        暂停/恢复/取消、后端重启后重建。
- `mqtt_service`      —— 只有收发。它不知道任何协议语义。

依赖全部通过构造参数注入（``publisher`` / ``clock`` / ``firmware_loader``），
所以本模块不 import paho、不 import asyncio，可以在 pytest 里同步跑完整流程。

**进度以设备为准**：本模块从不自己推进 ``committed_offset``，只把设备的
ACK/STATUS 交给会话，再读回会话的结论落库。这是断电续传能收敛的唯一原因。
"""

from __future__ import annotations

import logging
import re
import time
import uuid
from dataclasses import dataclass
from typing import Any, Callable, Protocol

from .ota_protocol import (
    DEFAULT_CHUNK_SIZE,
    ImageVersion,
    looks_like_frame,
)
from .ota_session import (
    PHASE_CANCELLED,
    PHASE_FAILED,
    PHASE_INSTALLING,
    PHASE_LABELS,
    PHASE_PENDING,
    PHASE_STARTING,
    PHASE_SUCCESS,
    PHASE_WAITING_CONFIRM,
    OtaSession,
)

_log = logging.getLogger("gateway.ota")

#: 未收到任何上行帧多久后触发一次重传。
DEFAULT_TIMEOUT_SEC = 5.0
# OTA_START synchronously erases the staging sectors. A full App needs much
# longer than an ordinary data-block ACK, especially while I2S is running.
DEFAULT_START_TIMEOUT_SEC = 45.0
# Bound Bootloader install + trial boot + Wi-Fi/MQTT registration so the UI
# cannot stay at 91 percent forever when a minimal image has no network stack.
DEFAULT_INSTALL_CONFIRM_TIMEOUT_SEC = 120.0
#: 单次 pump 最多推进的作业数，避免一次 tick 长时间占用事件循环。
MAX_JOBS_PER_TICK = 16


class Publisher(Protocol):
    """向设备下发一批帧；返回是否全部发出。"""

    def __call__(self, device_id: str, frames: list[bytes]) -> bool: ...


FirmwareLoader = Callable[[str], bytes]
EventSink = Callable[[dict[str, Any]], None]


@dataclass
class JobEntry:
    """一个活动作业：会话 + 易失的调度状态。"""

    session: OtaSession
    firmware_id: int
    firmware_path: str
    paused: bool = False
    last_tx_ms: float = 0.0
    last_phase: str = PHASE_PENDING
    pending_frames: list[bytes] | None = None


def new_job_id() -> str:
    return f"ota-{uuid.uuid4().hex[:12]}"


def _version_triplet(value: str) -> tuple[int, int, int] | None:
    """Normalize ``1.3.2`` and ``1.3.2.0`` to the same business version."""

    try:
        parts = [int(part) for part in value.strip().split(".")]
    except (AttributeError, ValueError):
        return None
    if len(parts) < 3 or any(part < 0 or part > 255 for part in parts[:3]):
        return None
    return parts[0], parts[1], parts[2]


class OtaCoordinator:
    """OTA 作业编排器。"""

    def __init__(
        self,
        *,
        database: Any,
        publisher: Publisher,
        firmware_loader: FirmwareLoader,
        clock: Callable[[], float] = time.monotonic,
        device_model: str = "STM32F407ZG",
        timeout_sec: float = DEFAULT_TIMEOUT_SEC,
        start_timeout_sec: float = DEFAULT_START_TIMEOUT_SEC,
        install_confirm_timeout_sec: float = DEFAULT_INSTALL_CONFIRM_TIMEOUT_SEC,
        max_retries: int = 5,
        event_sink: EventSink | None = None,
    ) -> None:
        self.database = database
        self.publisher = publisher
        self.firmware_loader = firmware_loader
        self.clock = clock
        self.device_model = device_model
        self.timeout_sec = timeout_sec
        self.start_timeout_sec = start_timeout_sec
        self.install_confirm_timeout_sec = install_confirm_timeout_sec
        self.max_retries = max_retries
        self.event_sink = event_sink
        self.jobs: dict[str, JobEntry] = {}

    # ------------------------------------------------------------------
    # 作业生命周期
    # ------------------------------------------------------------------

    def create_job(
        self,
        *,
        device_id: str,
        firmware_id: int,
        chunk_size: int = DEFAULT_CHUNK_SIZE,
        version: ImageVersion | None = None,
        firmware_path: str | None = None,
        start: bool = True,
    ) -> dict[str, Any]:
        """创建并（可选）立即下发一个 OTA 作业。

        版本号为 None 时从固件记录里解析；解析不出来就直接拒绝，绝不猜测——
        设备端会用版本号做 INSTALL 校验，猜错会让安装被寂静地拒绝。
        """

        active = [
            entry for entry in self.jobs.values()
            if entry.session.device_id == device_id and not entry.session.finished
        ]
        if active:
            raise ValueError(f"设备已有活动 OTA 作业：{active[0].session.request_id}")

        firmware = self.database.get_firmware(firmware_id)
        if firmware is None:
            raise ValueError("firmware not found")
        path = firmware_path or str(firmware["path"])
        try:
            blob = self.firmware_loader(path)
        except OSError as exc:
            # 归一成 ValueError：调用方（REST 层）按"输入有问题"返回 4xx，
            # 而不是把一次文件缺失暴露成 500 内部错误。
            raise ValueError(f"固件文件不可读：{exc}") from exc
        if not blob:
            raise ValueError("firmware file is empty or missing")

        if version is None:
            version = _parse_version(str(firmware.get("version", "")))
        if version is None:
            raise ValueError(
                f"无法从固件版本 '{firmware.get('version')}' 解析出 major.minor.patch.build"
            )

        job_id = new_job_id()
        session = OtaSession(
            device_id=device_id,
            request_id=job_id,
            firmware=blob,
            version=version,
            device_model=self.device_model,
            chunk_size=chunk_size,
            max_retries=self.max_retries,
        )
        self.database.create_ota_job_full(
            request_id=job_id,
            device_id=device_id,
            firmware_id=firmware_id,
            total_bytes=session.total_bytes,
            transfer_id=session.transfer_id,
            chunk_size=chunk_size,
            phase=session.phase,
            stage=session.stage,
            message=session.last_message,
        )
        entry = JobEntry(session=session, firmware_id=firmware_id, firmware_path=path)
        self.jobs[job_id] = entry

        if start:
            self._dispatch(entry, session.start())
        return self.get_job(job_id) or {}

    def restore(self, *, start: bool = True) -> list[str]:
        """后端重启后重建未完成的作业。

        只重建发送端；设备的可信进度由设备在收到 START 时回报，因此这里不需要
        （也不应该）信任数据库里的 ``next_seq``——那只是上一次的快照。
        """

        restored: list[str] = []
        for row in self.database.list_active_ota_jobs():
            job_id = str(row["request_id"])
            if job_id in self.jobs:
                continue
            firmware = self.database.get_firmware(int(row["firmware_id"]))
            if firmware is None:
                self._mark_failed(job_id, "重启恢复失败：固件记录不存在")
                continue
            try:
                blob = self.firmware_loader(str(firmware["path"]))
            except OSError as exc:
                self._mark_failed(job_id, f"重启恢复失败：固件文件不可读（{exc}）")
                continue
            version = _parse_version(str(firmware.get("version", "")))
            if not blob or version is None:
                self._mark_failed(job_id, "重启恢复失败：固件缺失或版本号无法解析")
                continue

            session = OtaSession(
                device_id=str(row["device_id"]),
                request_id=job_id,
                firmware=blob,
                version=version,
                device_model=self.device_model,
                chunk_size=int(row["chunk_size"] or DEFAULT_CHUNK_SIZE),
                transfer_id=int(row["transfer_id"]) or None,
                max_retries=self.max_retries,
            )
            entry = JobEntry(
                session=session,
                firmware_id=int(row["firmware_id"]),
                firmware_path=str(firmware["path"]),
                paused=bool(row.get("paused")),
            )
            restored_phase = str(row.get("phase", ""))
            if restored_phase in (PHASE_INSTALLING, PHASE_WAITING_CONFIRM):
                # 下载和安装已经发生；重启后台不能再次发送 START 擦除暂存区。
                session.phase = restored_phase
                session.install_sent = True
                session.committed_offset = min(int(row.get("received_bytes") or 0),
                                               session.total_bytes)
                session.next_seq = min(int(row.get("next_seq") or 0),
                                       session.total_chunks)
                session.last_message = str(row.get("message") or "等待设备启动确认")
                entry.last_tx_ms = self.clock() * 1000.0
            self.jobs[job_id] = entry
            restored.append(job_id)
            if (start and not entry.paused and
                    restored_phase not in (PHASE_INSTALLING, PHASE_WAITING_CONFIRM)):
                self._dispatch(entry, session.start())

        if restored:
            _log.info("已重建 %d 个未完成的 OTA 作业：%s", len(restored), ", ".join(restored))
        return restored

    def get_job(self, job_id: str) -> dict[str, Any] | None:
        row = self.database.get_ota_job(job_id)
        if row is None:
            return None
        entry = self.jobs.get(job_id)
        if entry is not None:
            # 以内存中的会话为准补充实时信息（数据库那行可能落后一次 tick）。
            row = {**row, **{
                "phase": entry.session.phase,
                "stage": entry.session.stage,
                "message": entry.session.last_message,
                "received_bytes": entry.session.committed_offset,
                "next_seq": entry.session.next_seq,
                "progress_pct": entry.session.progress_pct,
                "paused": 1 if entry.paused else 0,
                "stats": entry.session.stats.as_dict(),
                "live": True,
            }}
        else:
            row = {**row, "live": False, "progress_pct": _row_pct(row)}
        return row

    def list_jobs(self, device_id: str | None = None, limit: int = 50) -> list[dict[str, Any]]:
        rows = self.database.list_ota_jobs(device_id, limit=limit)
        out = []
        for row in rows:
            job_id = str(row["request_id"])
            if job_id in self.jobs:
                out.append(self.get_job(job_id) or row)
            else:
                out.append({**row, "live": False, "progress_pct": _row_pct(row)})
        return out

    # ------------------------------------------------------------------
    # 上行入口
    # ------------------------------------------------------------------

    def on_uplink(self, device_id: str, payload: bytes) -> bool:
        """处理一条设备上行载荷。

        :return: 是否被本模块消费。False 表示"不是 OTA 帧"，调用方可以继续按
                 其它协议（例如 JSON 遥测）处理同一主题上的消息。
        """

        if not looks_like_frame(payload):
            return False

        entry = self._find_entry(device_id, payload)
        if entry is None:
            # 会话号对不上或设备没在跑作业：静默丢弃。
            # 这条路径很正常——设备重启后会带着旧 transfer_id 的残留帧出现。
            return True

        outgoing = entry.session.on_raw_payload(payload)
        self._dispatch(entry, outgoing)
        self._sync_job(entry)
        return True

    def _find_entry(self, device_id: str, payload: bytes) -> JobEntry | None:
        """定位载荷所属的作业。

        三级匹配，按可靠性从高到低：
        1. 帧头 transfer_id 精确匹配（绝大多数上行帧走这里）；
        2. 同设备唯一的活动作业（复位后的 STATUS / BOOT_CONFIRM 用 transfer_id=0，
           只能按设备找）；
        3. 找不到就丢弃。
        """

        from .ota_protocol import peek_transfer_id

        transfer_id = peek_transfer_id(payload)
        if transfer_id != 0:
            for entry in self.jobs.values():
                if (
                    entry.session.device_id == device_id
                    and entry.session.transfer_id == transfer_id
                ):
                    return entry

        candidates = [
            entry for entry in self.jobs.values()
            if entry.session.device_id == device_id and not entry.session.finished
        ]
        if len(candidates) == 1:
            return candidates[0]
        if len(candidates) > 1:
            # 同一设备并发多个作业在协议上是歧义的：device 侧只有一份 RAM 会话，
            # 第二个作业会顶掉第一个。宁可拒绝也不能靠猜。
            _log.warning(
                "设备 %s 有 %d 个活动 OTA 作业，无法确定上行帧归属，已忽略",
                device_id, len(candidates),
            )
        return None

    # ------------------------------------------------------------------
    # 控制操作
    # ------------------------------------------------------------------

    def pause(self, job_id: str) -> dict[str, Any] | None:
        entry = self.jobs.get(job_id)
        if entry is None or entry.session.finished:
            return self.get_job(job_id)
        entry.paused = True
        entry.session.last_message = "已暂停，设备上的暂存进度会被保留"
        self._sync_job(entry, event="已暂停")
        return self.get_job(job_id)

    def resume(self, job_id: str) -> dict[str, Any] | None:
        entry = self.jobs.get(job_id)
        if entry is None:
            return self.get_job(job_id)
        if entry.session.finished:
            return self.get_job(job_id)
        entry.paused = False
        # 重新 START 而不是"接着上次的下一块发"：暂停期间设备可能被复位过，
        # 只有它自己知道当前可信进度。START 是幂等的，代价只是一次往返。
        self._dispatch(entry, entry.session.start())
        self._sync_job(entry, event="已恢复")
        return self.get_job(job_id)

    def cancel(self, job_id: str) -> dict[str, Any] | None:
        entry = self.jobs.get(job_id)
        if entry is None:
            row = self.database.get_ota_job(job_id)
            if row is None or str(row.get("phase")) in (
                    PHASE_SUCCESS, PHASE_FAILED, PHASE_CANCELLED):
                return self.get_job(job_id)
            # A backend reload may have lost the volatile entry while the database
            # still says INSTALLING. Closing it durably prevents another reload from
            # resurrecting the stale transfer and competing with the next OTA job.
            self.database.update_ota_progress(
                job_id,
                phase=PHASE_CANCELLED,
                stage="CANCELLED",
                message="已停止后台跟踪",
                received_bytes=int(row.get("received_bytes") or 0),
                next_seq=int(row.get("next_seq") or 0),
                error_code=int(row.get("error_code") or 0),
                stats={},
                paused=False,
                event="已取消",
            )
            return self.get_job(job_id)
        if entry.session.install_sent:
            entry.session.stop_install_tracking()
        else:
            self._dispatch(entry, entry.session.cancel())
        self._sync_job(entry, event="已取消")
        self.jobs.pop(job_id, None)
        return self.get_job(job_id)

    def query(self, job_id: str) -> dict[str, Any] | None:
        entry = self.jobs.get(job_id)
        if entry is not None and not entry.paused:
            self._dispatch(entry, entry.session.query())
        return self.get_job(job_id)

    def observe_device_version(self, device_id: str, firmware_version: str) -> None:
        """Use a matching V3 registration as redundant post-install confirmation."""

        observed = _version_triplet(firmware_version)
        if observed is None:
            return
        for entry in list(self.jobs.values()):
            session = entry.session
            expected = (session.image_version.major,
                        session.image_version.minor,
                        session.image_version.patch)
            if (session.device_id != device_id or observed != expected or
                    session.phase not in (PHASE_INSTALLING, PHASE_WAITING_CONFIRM)):
                continue
            session.confirm_running_version()
            self._sync_job(entry, event="目标版本已启动并注册")

    def install(self, job_id: str) -> dict[str, Any] | None:
        """请求设备安装。只有设备已回报 READY 时才会真正下发（见 OtaSession.install）。"""

        entry = self.jobs.get(job_id)
        if entry is None:
            return self.get_job(job_id)
        entry.paused = False
        self._dispatch(entry, entry.session.install())
        self._sync_job(entry)
        return self.get_job(job_id)

    # ------------------------------------------------------------------
    # 超时泵
    # ------------------------------------------------------------------

    def pump(self) -> int:
        """推进所有作业：对超时未回应的重传一次。

        :return: 本次实际做过重传的作业数（便于测试与观测）。
        """

        now = self.clock() * 1000.0
        acted = 0
        for entry in list(self.jobs.values())[:MAX_JOBS_PER_TICK]:
            if entry.paused or entry.session.finished:
                continue
            elapsed_ms = now - entry.last_tx_ms if entry.last_tx_ms else 0.0
            wait_sec = (self.start_timeout_sec
                        if entry.session.phase == PHASE_STARTING
                        else self.timeout_sec)
            if entry.last_tx_ms and elapsed_ms < wait_sec * 1000.0:
                continue
            if entry.session.phase in (PHASE_INSTALLING, PHASE_WAITING_CONFIRM):
                # Do not resend INSTALL, but also do not leave a dead job at 91%.
                if elapsed_ms >= self.install_confirm_timeout_sec * 1000.0:
                    entry.session.fail_install_confirmation(
                        "安装后未收到目标版本启动确认，设备可能已回滚"
                    )
                    self._sync_job(entry, event="安装确认超时")
                continue
            outgoing = entry.session.on_timeout()
            if outgoing:
                self._dispatch(entry, outgoing)
                acted += 1
            self._sync_job(entry)
            self._prune(entry)
        return acted

    # ------------------------------------------------------------------
    # 内部
    # ------------------------------------------------------------------

    def _dispatch(self, entry: JobEntry, outgoing: list[bytes]) -> None:
        """把会话产出的帧发给设备，并只记录本次 tick 的第一批待发帧。

        下发失败不改变会话状态：MQTT 断开时设备什么都没收到，会话理应继续认为
        "这一块还没被确认"，下一次 pump 会重传。把失败当成功才是灾难。
        """

        entry.last_tx_ms = self.clock() * 1000.0
        if not outgoing:
            entry.pending_frames = []
            return
        if entry.paused:
            # 暂停期间不发，但保留意图：resume 时用 START 重新同步，因此丢弃安全。
            entry.pending_frames = []
            return
        delivered = self.publisher(entry.session.device_id, list(outgoing))
        entry.pending_frames = [] if delivered else list(outgoing)

    def _sync_job(self, entry: JobEntry, event: str | None = None) -> None:
        session = entry.session
        if session.phase != entry.last_phase:
            # 阶段变化才记事件，避免每个块都写一条日志。
            event = event or PHASE_LABELS.get(session.phase, session.phase)
            entry.last_phase = session.phase
        self.database.update_ota_progress(
            session.request_id,
            phase=session.phase,
            stage=session.stage,
            message=session.last_message,
            received_bytes=session.committed_offset,
            next_seq=session.next_seq,
            error_code=session.stats.last_error_code,
            stats=session.stats.as_dict(),
            paused=entry.paused,
            event=event,
        )
        if self.event_sink is not None:
            self.event_sink({
                "type": "ota",
                "device_id": session.device_id,
                "payload": self.get_job(session.request_id),
            })
        self._prune(entry)

    def _prune(self, entry: JobEntry) -> None:
        """作业结束后保留在数据库里，但不必继续占用内存调度槽。"""

        session = entry.session
        if session.phase in (PHASE_SUCCESS, PHASE_FAILED, PHASE_CANCELLED):
            self.jobs.pop(session.request_id, None)

    def _mark_failed(self, job_id: str, message: str) -> None:
        _log.warning("OTA 作业 %s：%s", job_id, message)
        self.database.update_ota_progress(
            job_id,
            phase=PHASE_FAILED,
            stage="FAILED",
            message=message,
            received_bytes=0,
            next_seq=0,
            event=message,
        )


def _parse_version(text: str) -> ImageVersion | None:
    """Restore vX.Y.Z targets with build=0; retain legacy four-byte job records."""

    if re.fullmatch(r"v[0-9]+\.[0-9]+\.[0-9]+", text):
        parts = text[1:].split(".") + ["0"]
    else:
        parts = text.strip().split(".")
    if len(parts) != 4:
        return None
    try:
        values = [int(part) for part in parts]
    except ValueError:
        return None
    try:
        return ImageVersion(*values)
    except ValueError:
        return None


def _row_pct(row: dict[str, Any]) -> float:
    total = int(row.get("total_bytes") or 0)
    if total <= 0:
        return 0.0
    return round(100.0 * int(row.get("received_bytes") or 0) / total, 2)
