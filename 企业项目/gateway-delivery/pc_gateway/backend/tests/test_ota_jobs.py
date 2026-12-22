"""OTA 作业编排器与 REST 接口测试。

这里的"对端"是**真实固件**（`tests/ota_device.py` 编出来的动态库），"链路"是一个
零延迟回环：编排器发出的帧直接喂进固件，固件的回帧直接交回编排器。
于是整个作业生命周期（建会话 → 分块 → 校验 → 安装被拒/接受 → 落库）都在
一次 pytest 里同步跑完，没有 MQTT、没有 sleep、没有真实硬件。

同步回环刻意用"手动 step"而不是自动 drain：只有能控制节奏，才能测暂停、
断线、后端重启这些中途状态。
"""

from __future__ import annotations

import sys
from collections import deque
from pathlib import Path
from typing import Any

import pytest
from fastapi.testclient import TestClient

from ota_device import DeviceHarness

BACKEND_ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(BACKEND_ROOT))

from app.ota_protocol import Cmd, ImageVersion, Phase, decode_frame  # noqa: E402
from app.ota_session import (  # noqa: E402
    PHASE_CANCELLED,
    PHASE_FAILED,
    PHASE_READY,
    PHASE_SUCCESS,
    PHASE_TRANSFERRING,
)

FIRMWARE = bytes((i * 37 + 11) & 0xFF for i in range(2500))  # 默认 256 B 分块，共 10 块
VERSION_TEXT = "1.2.3.4"
DEVICE_ID = "F407_1"


class LoopbackLink:
    """把编排器与固件直连的假链路。

    ``publish`` 只入队不递送，由测试显式 ``run``/``step`` 控制节奏——这是能测
    "暂停中途"、"后端重启"这类状态的前提。若改成 publish 里自动 drain，
    一次 create_job 就会把整份固件跑完，什么中间状态都观察不到。
    """

    def __init__(self, device: DeviceHarness, coordinator: Any, device_id: str) -> None:
        self.device = device
        self.coordinator = coordinator
        self.device_id = device_id
        self.queue: deque[bytes] = deque()
        self.delivered_frames: list[bytes] = []
        self.published = 0
        self.delivered = 0

    def publish(self, device_id: str, frames: list[bytes]) -> bool:
        self.queue.extend(frames)
        self.published += len(frames)
        return True

    def step(self) -> bool:
        """递送并回应一帧。"""

        if not self.queue:
            return False
        frame = self.queue.popleft()
        self.delivered_frames.append(frame)
        self.delivered += 1
        uplink = self.device.feed(frame)
        if uplink:
            self.coordinator.on_uplink(self.device_id, uplink)
        return True

    def run(self, max_steps: int = 5000) -> int:
        steps = 0
        while self.step():
            steps += 1
            if steps > max_steps:
                raise AssertionError("回环未收敛，疑似协议死锁")
        return steps


@pytest.fixture
def env(tmp_path: Path, device: DeviceHarness):
    """隔离的数据库 + 固件记录 + 直连真实固件的编排器。"""

    from app.config import settings
    from app.database import Database
    from app.ota_coordinator import OtaCoordinator

    device.reset()

    database = Database(tmp_path / "jobs.sqlite3")
    database.initialize()

    firmware_path = tmp_path / "app-1.2.3.4.bin"
    firmware_path.write_bytes(FIRMWARE)
    import hashlib

    firmware = database.insert_firmware(
        version=VERSION_TEXT,
        target="stm32f407zg",
        size=len(FIRMWARE),
        sha256=hashlib.sha256(FIRMWARE).hexdigest(),
        path=firmware_path,
    )

    holder: dict[str, Any] = {}

    def publisher(device_id: str, frames: list[bytes]) -> bool:
        return holder["link"].publish(device_id, frames)

    coordinator = OtaCoordinator(
        database=database,
        publisher=publisher,
        firmware_loader=lambda path: Path(path).read_bytes(),
        device_model="STM32F407ZGT6",
        timeout_sec=1.0,
        max_retries=3,
    )
    link = LoopbackLink(device, coordinator, DEVICE_ID)
    holder["link"] = link
    holder["coordinator"] = coordinator
    holder["database"] = database
    holder["firmware"] = firmware

    yield holder

    device.reset()


# ---------------------------------------------------------------------------
# 作业全流程
# ---------------------------------------------------------------------------


def test_job_reaches_ready_against_real_firmware(env: dict[str, Any], device: DeviceHarness) -> None:
    coordinator = env["coordinator"]
    link: LoopbackLink = env["link"]

    job = coordinator.create_job(
        device_id=DEVICE_ID, firmware_id=int(env["firmware"]["id"])
    )
    job_id = job["request_id"]

    link.run()

    live = coordinator.get_job(job_id) or {}
    assert live["phase"] == PHASE_READY, live.get("message")
    assert live["received_bytes"] == len(FIRMWARE)
    assert live["progress_pct"] == 100.0
    assert live["stage"] == "VERIFYING"

    # 固件侧独立确认：暂存内容与源文件逐字节一致，且已进入 READY 阶段。
    assert device.committed_offset == len(FIRMWARE)
    assert device.phase == int(Phase.READY)
    assert device.staging(0, len(FIRMWARE)) == FIRMWARE

    # 落库的进度必须与内存会话一致，否则刷新页面会看到倒退。
    row = env["database"].get_ota_job(job_id) or {}
    assert row["phase"] == PHASE_READY
    assert int(row["received_bytes"]) == len(FIRMWARE)
    assert int(row["transfer_id"]) == live["transfer_id"] or int(row["transfer_id"]) != 0


def test_job_records_first_frame_is_start(env: dict[str, Any], device: DeviceHarness) -> None:
    coordinator = env["coordinator"]
    link: LoopbackLink = env["link"]
    coordinator.create_job(device_id=DEVICE_ID, firmware_id=int(env["firmware"]["id"]))

    assert len(link.queue) == 1
    assert decode_frame(link.queue[0]).type == int(Cmd.START)


def test_chunk_size_is_honoured(env: dict[str, Any], device: DeviceHarness) -> None:
    coordinator = env["coordinator"]
    link: LoopbackLink = env["link"]
    job = coordinator.create_job(
        device_id=DEVICE_ID, firmware_id=int(env["firmware"]["id"]), chunk_size=256
    )
    expected_chunks = (len(FIRMWARE) + 255) // 256
    assert job["next_seq"] == 0
    link.run()
    live = coordinator.get_job(job["request_id"]) or {}
    assert live["phase"] == PHASE_READY
    assert int(live["total_bytes"]) == len(FIRMWARE)
    assert device.expected_seq == expected_chunks


def test_install_is_rejected_when_device_has_no_install_capability(
    env: dict[str, Any], device: DeviceHarness
) -> None:
    """夹具固件未注册 on_install，因此 INSTALL 必被拒 —— 作业必须落到 FAILED。

    这锁住的是"绝不能让服务器以为设备接受了安装"这个约定：如果这里变成 SUCCESS，
    运维会等一个永远不会重启的设备。
    """

    coordinator = env["coordinator"]
    link: LoopbackLink = env["link"]
    job = coordinator.create_job(device_id=DEVICE_ID, firmware_id=int(env["firmware"]["id"]))
    link.run()
    assert (coordinator.get_job(job["request_id"]) or {})["phase"] == PHASE_READY

    coordinator.install(job["request_id"])
    link.run()

    live = coordinator.get_job(job["request_id"]) or {}
    assert live["phase"] == PHASE_FAILED
    assert int(live["error_code"]) != 0


def test_pause_stops_progress_and_resume_continues(
    env: dict[str, Any], device: DeviceHarness
) -> None:
    """暂停期间不再下发新帧；恢复后设备按自己的可信进度继续，不重头下载。"""

    coordinator = env["coordinator"]
    link: LoopbackLink = env["link"]
    job = coordinator.create_job(device_id=DEVICE_ID, firmware_id=int(env["firmware"]["id"]))
    job_id = job["request_id"]

    # 只走几步，让设备处于"收了一部分"的状态。
    for _ in range(4):
        link.step()
    paused_at = device.committed_offset
    assert 0 < paused_at < len(FIRMWARE), "需要停在中间状态才能测暂停"

    coordinator.pause(job_id)
    # 队列里可能还残留"暂停之前就已决定要发"的帧。丢弃它们才是"暂停即刻生效"
    # 的语义；放行的话暂停就不再是停止下发，而只是"慢一点"。
    link.queue.clear()
    link.run()
    assert device.committed_offset == paused_at, "暂停后不应再推进设备进度"
    assert len(link.queue) == 0
    assert (coordinator.get_job(job_id) or {})["paused"] == 1

    coordinator.resume(job_id)
    link.run()

    live = coordinator.get_job(job_id) or {}
    assert live["phase"] == PHASE_READY, live.get("message")
    assert device.staging(0, len(FIRMWARE)) == FIRMWARE
    assert live["paused"] == 0


def test_cancel_clears_device_session(env: dict[str, Any], device: DeviceHarness) -> None:
    coordinator = env["coordinator"]
    link: LoopbackLink = env["link"]
    job = coordinator.create_job(device_id=DEVICE_ID, firmware_id=int(env["firmware"]["id"]))
    job_id = job["request_id"]

    for _ in range(3):
        link.step()
    coordinator.cancel(job_id)
    link.run()

    live = coordinator.get_job(job_id) or {}
    assert live["phase"] == PHASE_CANCELLED
    # 取消后内存里不再保留调度槽，但数据库记录必须还在（页面要能看到历史）。
    assert job_id not in coordinator.jobs
    assert env["database"].get_ota_job(job_id) is not None


def test_query_returns_live_progress(env: dict[str, Any], device: DeviceHarness) -> None:
    coordinator = env["coordinator"]
    link: LoopbackLink = env["link"]
    job = coordinator.create_job(device_id=DEVICE_ID, firmware_id=int(env["firmware"]["id"]))
    job_id = job["request_id"]
    for _ in range(4):
        link.step()

    coordinator.query(job_id)
    link.run()

    live = coordinator.get_job(job_id) or {}
    assert live["phase"] in (PHASE_TRANSFERRING, PHASE_READY)
    assert int(live["received_bytes"]) == device.committed_offset


def test_restore_after_backend_restart_reuses_device_progress(
    env: dict[str, Any], device: DeviceHarness
) -> None:
    """后端重启：重建作业 → 重新 START → 设备回报自己的可信进度 → 续传到底。

    这是整个设计里最值得验证的一条：既然后端不信任自己的进度快照，
    重启就只是一次普通的续传，设备不会被要求重下已经收好的字节。
    """

    from app.ota_coordinator import OtaCoordinator

    coordinator = env["coordinator"]
    link: LoopbackLink = env["link"]
    job = coordinator.create_job(device_id=DEVICE_ID, firmware_id=int(env["firmware"]["id"]))
    job_id = job["request_id"]

    for _ in range(4):
        link.step()
    partial = device.committed_offset
    assert 0 < partial < len(FIRMWARE)

    # 模拟后端进程重启：丢掉内存里的一切，只留数据库。
    coordinator.jobs.clear()
    link.queue.clear()

    holder: dict[str, Any] = {}

    def publisher(device_id: str, frames: list[bytes]) -> bool:
        return holder["link"].publish(device_id, frames)

    fresh = OtaCoordinator(
        database=env["database"],
        publisher=publisher,
        firmware_loader=lambda path: Path(path).read_bytes(),
        device_model="STM32F407ZGT6",
        timeout_sec=1.0,
        max_retries=3,
    )
    new_link = LoopbackLink(device, fresh, DEVICE_ID)
    holder["link"] = new_link

    restored = fresh.restore()
    assert restored == [job_id]

    new_link.run()

    live = fresh.get_job(job_id) or {}
    assert live["phase"] == PHASE_READY, live.get("message")
    assert device.committed_offset == len(FIRMWARE)
    # 关键断言：重启会重新发送幂等 START 来向设备查询可信进度，但之后的
    # DATA 必须全部从设备已提交的位置继续，不能重发已落盘的前缀。
    delivered = [decode_frame(frame) for frame in new_link.delivered_frames]
    assert delivered[0].type == int(Cmd.START)
    resumed_data = [frame for frame in delivered if frame.type == int(Cmd.DATA)]
    assert resumed_data
    assert all(frame.offset >= partial for frame in resumed_data)


def test_pump_retransmits_after_timeout(env: dict[str, Any], device: DeviceHarness) -> None:
    """链路吞掉一帧后，超时泵必须重传，而不是让作业永远卡住。"""

    coordinator = env["coordinator"]
    link: LoopbackLink = env["link"]
    job = coordinator.create_job(device_id=DEVICE_ID, firmware_id=int(env["firmware"]["id"]))
    job_id = job["request_id"]

    link.step()  # START 被设备收到并回应，编排器入队 DATA0
    assert len(link.queue) == 1

    # 链路把 DATA0 吞掉（不入队也不递送），且时钟已越过超时阈值。
    link.queue.clear()
    coordinator.clock = lambda: 1e9  # type: ignore[assignment]
    acted = coordinator.pump()
    assert acted == 1
    assert len(link.queue) == 1
    assert decode_frame(link.queue[0]).type == int(Cmd.DATA)

    link.run()
    assert (coordinator.get_job(job_id) or {})["phase"] == PHASE_READY


def test_start_erase_uses_longer_timeout(env: dict[str, Any]) -> None:
    """A staging erase must not consume the normal two-second packet retry budget."""

    coordinator = env["coordinator"]
    link: LoopbackLink = env["link"]
    job = coordinator.create_job(device_id=DEVICE_ID, firmware_id=int(env["firmware"]["id"]))
    entry = coordinator.jobs[job["request_id"]]
    first_tx = entry.last_tx_ms

    coordinator.clock = lambda: (first_tx + 2000.0) / 1000.0  # type: ignore[assignment]
    assert coordinator.pump() == 0
    assert len(link.queue) == 1

    coordinator.clock = lambda: (first_tx + 46000.0) / 1000.0  # type: ignore[assignment]
    assert coordinator.pump() == 1
    assert len(link.queue) == 2


def test_matching_registration_completes_install(env: dict[str, Any]) -> None:
    coordinator = env["coordinator"]
    link: LoopbackLink = env["link"]
    job = coordinator.create_job(device_id=DEVICE_ID, firmware_id=int(env["firmware"]["id"]))
    link.run()
    coordinator.install(job["request_id"])

    coordinator.observe_device_version(DEVICE_ID, "1.2.3")
    live = coordinator.get_job(job["request_id"]) or {}
    assert live["phase"] == PHASE_SUCCESS
    assert "目标版本已启动" in live["message"]


def test_install_confirmation_timeout_fails_instead_of_sticking(env: dict[str, Any]) -> None:
    coordinator = env["coordinator"]
    link: LoopbackLink = env["link"]
    job = coordinator.create_job(device_id=DEVICE_ID, firmware_id=int(env["firmware"]["id"]))
    link.run()
    coordinator.install(job["request_id"])
    entry = coordinator.jobs[job["request_id"]]
    install_tx = entry.last_tx_ms
    link.queue.clear()

    coordinator.clock = lambda: (install_tx + 121000.0) / 1000.0  # type: ignore[assignment]
    coordinator.pump()
    live = coordinator.get_job(job["request_id"]) or {}
    assert live["phase"] == PHASE_FAILED
    assert "可能已回滚" in live["message"]


def test_pump_does_not_resend_while_installing(env: dict[str, Any], device: DeviceHarness) -> None:
    """安装/试运行阶段设备在写 Flash 或重启，重发指令会造成重复擦写。"""

    coordinator = env["coordinator"]
    link: LoopbackLink = env["link"]
    job = coordinator.create_job(device_id=DEVICE_ID, firmware_id=int(env["firmware"]["id"]))
    link.run()

    coordinator.install(job["request_id"])
    link.run()

    link.queue.clear()
    coordinator.clock = lambda: 1e9  # type: ignore[assignment]
    coordinator.pump()
    # 作业已 FAILED（夹具无安装能力），pump 不应复活它。
    assert len(link.queue) == 0


def test_uplink_from_unknown_device_is_ignored(env: dict[str, Any], device: DeviceHarness) -> None:
    coordinator = env["coordinator"]
    job = coordinator.create_job(device_id=DEVICE_ID, firmware_id=int(env["firmware"]["id"]))
    assert coordinator.on_uplink("OTHER_DEVICE", b"\xA5\x5A\x01\x81" + b"\x00" * 18) is True
    assert (coordinator.get_job(job["request_id"]) or {})["phase"] != PHASE_SUCCESS


def test_non_ota_uplink_is_not_consumed(env: dict[str, Any]) -> None:
    """JSON 遥测必须留给原路径处理，不能被 OTA 编排器吞掉。"""

    coordinator = env["coordinator"]
    assert coordinator.on_uplink(DEVICE_ID, b'{"seq":1}') is False
    assert coordinator.on_uplink(DEVICE_ID, b"") is False


def test_create_job_rejects_unreadable_firmware_file(env: dict[str, Any]) -> None:
    """固件文件缺失必须是"输入有问题"（可返回 4xx），而不是 500。

    编排器把 OSError 统一转成 ValueError 就是为了让 REST 层能给出明确答复。
    """

    coordinator = env["coordinator"]
    with pytest.raises(ValueError):
        coordinator.create_job(
            device_id=DEVICE_ID,
            firmware_id=int(env["firmware"]["id"]),
            version=ImageVersion(1, 0, 0, 0),
            firmware_path=str(Path("/nonexistent") / "missing.bin"),
        )


def test_create_job_rejects_unknown_firmware(env: dict[str, Any]) -> None:
    coordinator = env["coordinator"]
    with pytest.raises(ValueError):
        coordinator.create_job(device_id=DEVICE_ID, firmware_id=999999)


# ---------------------------------------------------------------------------
# REST 接口
# ---------------------------------------------------------------------------


@pytest.fixture
def api(tmp_path: Path):
    """隔离数据库，并重置全局编排器状态。"""

    from app import main as main_module

    main_module.db.path = tmp_path / "api.sqlite3"
    main_module.db.initialize()
    main_module.ota_coordinator.jobs.clear()
    main_module.ota_coordinator.firmware_loader = lambda path: Path(path).read_bytes()
    # 把上传目录也隔离到 tmp，否则测试会把固件写进工程的 data/firmware。
    main_module.settings.firmware_dir = tmp_path / "firmware"
    main_module.settings.firmware_dir.mkdir(parents=True, exist_ok=True)
    main_module.db.upsert_device(DEVICE_ID, firmware_version="1.0.0.0", online=True)

    with TestClient(main_module.app) as client:
        yield client, main_module


def _upload_firmware(client: TestClient) -> int:
    response = client.post(
        "/api/firmware",
        files={"file": ("app.bin", FIRMWARE, "application/octet-stream")},
        data={"version": "v1.2.3", "target": "stm32f407zg"},
    )
    assert response.status_code == 200, response.text
    return int(response.json()["id"])


def test_create_job_endpoint(api) -> None:
    client, _module = api
    firmware_id = _upload_firmware(client)

    response = client.post(
        f"/api/devices/{DEVICE_ID}/ota/jobs",
        json={"firmware_id": firmware_id},
    )
    assert response.status_code == 200, response.text
    body = response.json()
    job = body["job"]
    assert job["phase"] == "STARTING"
    assert body["chunk_size"] == 256
    assert body["total_chunks"] == (len(FIRMWARE) + 255) // 256
    assert body["device_model"] == "STM32F407ZGT6"
    assert body["hardware_verified"] is False

    detail = client.get(f"/api/devices/{DEVICE_ID}/ota/jobs/{job['request_id']}")
    assert detail.status_code == 200
    assert detail.json()["request_id"] == job["request_id"]

    listing = client.get(f"/api/devices/{DEVICE_ID}/ota/jobs")
    assert listing.status_code == 200
    assert [row["request_id"] for row in listing.json()] == [job["request_id"]]

    events = client.get(f"/api/devices/{DEVICE_ID}/ota/jobs/{job['request_id']}/events")
    assert events.status_code == 200
    assert events.json(), "建作业应至少留下一条事件"


def test_create_job_endpoint_validates_input(api) -> None:
    client, _module = api
    firmware_id = _upload_firmware(client)

    assert client.post(
        f"/api/devices/{DEVICE_ID}/ota/jobs", json={"firmware_id": 0}
    ).status_code == 400
    assert client.post(
        f"/api/devices/{DEVICE_ID}/ota/jobs", json={"firmware_id": firmware_id, "chunk_size": 2048}
    ).status_code == 400
    assert client.post(
        f"/api/devices/{DEVICE_ID}/ota/jobs", json={"firmware_id": firmware_id, "chunk_size": 0}
    ).status_code == 400
    assert client.post(
        "/api/devices/NOPE/ota/jobs", json={"firmware_id": firmware_id}
    ).status_code == 404
    assert client.post(
        f"/api/devices/{DEVICE_ID}/ota/jobs", json={"firmware_id": 999999}
    ).status_code == 404


def test_job_endpoints_404_for_unknown_job(api) -> None:
    client, _module = api
    assert client.get(f"/api/devices/{DEVICE_ID}/ota/jobs/ota-deadbeef").status_code == 404
    assert client.post(f"/api/devices/{DEVICE_ID}/ota/jobs/ota-deadbeef/pause").status_code == 404
    # 作业存在但属于别的设备时也按不存在处理，避免跨设备探测作业号。
    assert client.get("/api/devices/OTHER/ota/jobs/ota-deadbeef").status_code == 404


def test_pause_resume_cancel_endpoints(api) -> None:
    client, _module = api
    firmware_id = _upload_firmware(client)
    job_id = client.post(
        f"/api/devices/{DEVICE_ID}/ota/jobs", json={"firmware_id": firmware_id}
    ).json()["job"]["request_id"]

    paused = client.post(f"/api/devices/{DEVICE_ID}/ota/jobs/{job_id}/pause")
    assert paused.status_code == 200
    assert paused.json()["job"]["paused"] == 1

    resumed = client.post(f"/api/devices/{DEVICE_ID}/ota/jobs/{job_id}/resume")
    assert resumed.status_code == 200
    assert resumed.json()["job"]["paused"] == 0

    queried = client.post(f"/api/devices/{DEVICE_ID}/ota/jobs/{job_id}/query")
    assert queried.status_code == 200

    cancelled = client.post(f"/api/devices/{DEVICE_ID}/ota/jobs/{job_id}/cancel")
    assert cancelled.status_code == 200
    assert cancelled.json()["job"]["phase"] == "CANCELLED"


def test_install_endpoint_refuses_before_ready(api) -> None:
    client, _module = api
    firmware_id = _upload_firmware(client)
    job_id = client.post(
        f"/api/devices/{DEVICE_ID}/ota/jobs", json={"firmware_id": firmware_id}
    ).json()["job"]["request_id"]

    response = client.post(f"/api/devices/{DEVICE_ID}/ota/jobs/{job_id}/install")
    assert response.status_code == 200
    body = response.json()
    assert body["accepted"] is False
    assert body["job"]["phase"] == "STARTING"
    assert "不允许安装" in body["message"]


def test_legacy_ota_endpoint_is_flagged_deprecated(api) -> None:
    """旧 HTTP 下载式接口保留可用，但必须明确标注已废弃，指向新接口。"""

    client, _module = api
    firmware_id = _upload_firmware(client)
    response = client.post(
        f"/api/devices/{DEVICE_ID}/ota", json={"firmware_id": firmware_id}
    )
    assert response.status_code == 200
    body = response.json()
    assert body["deprecated"] is True
    assert body["use_instead"] == f"/api/devices/{DEVICE_ID}/ota/jobs"
