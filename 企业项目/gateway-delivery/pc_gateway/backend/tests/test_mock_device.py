"""模拟设备（演示用对端）与 PC 会话驱动的端到端测试。

与 `test_ota_interop.py` 的分工必须说清楚，否则容易高估这里的结果：

- `test_ota_interop.py` 编译**真实固件源码**，证明协议实现正确；
- 本文件驱动的是 `pc_gateway/tools/mock_device.py`，它与 PC 侧共用
  `ota_protocol.py`。**它能证明"演示链路能跑通"，不能证明"协议正确"**——
  两边共用一套编解码，理解错了会一起错。

写这条测试的理由是另一件事：mock 设备是给别人演示/联调用的，一旦它悄悄坏掉，
"演示走不通"会被误判成"固件有问题"。所以它自己也要有人看着。
"""

from __future__ import annotations

import sys
from collections import namedtuple
from pathlib import Path
from typing import Any

import pytest

BACKEND_ROOT = Path(__file__).resolve().parents[1]
TOOLS_ROOT = BACKEND_ROOT.parent / "tools"
PROJECT_ROOT = BACKEND_ROOT.parent.parent
for path in (str(BACKEND_ROOT), str(TOOLS_ROOT)):
    if path not in sys.path:
        sys.path.insert(0, path)

from app.ota_protocol import Cmd, ImageVersion, Phase, decode_frame  # noqa: E402
from app.ota_session import PHASE_FAILED, PHASE_READY, PHASE_SUCCESS, OtaSession  # noqa: E402
from mock_device import MockDevice  # noqa: E402

FakeMessage = namedtuple("FakeMessage", "topic payload")

FIRMWARE = bytes((i * 41 + 7) & 0xFF for i in range(1800))  # 4 块，末块 264 B
VERSION = ImageVersion(2, 3, 4, 5)
DEVICE_ID = "F407_1"


class FakeBroker:
    """记录模拟设备"发出来"的帧，供测试转交给 PC 会话。"""

    def __init__(self) -> None:
        self.frames: list[bytes] = []

    def publish(self, topic: str, payload: Any, qos: int = 0, retain: bool = False) -> Any:
        # JSON 遥测也走同一个 publish，这里只收集二进制帧。
        if isinstance(payload, (bytes, bytearray)) and payload[:2] == b"\xA5\x5A":
            self.frames.append(bytes(payload))
        return namedtuple("Info", "rc")(0)


def make_pair() -> tuple[MockDevice, OtaSession, FakeBroker]:
    mock = MockDevice("127.0.0.1", 1883, DEVICE_ID, "STM32F407ZGT6", install_step_delay=0.0)
    mock.client = FakeBroker()
    session = OtaSession(
        device_id=DEVICE_ID,
        request_id="job-mock",
        firmware=FIRMWARE,
        version=VERSION,
        device_model="STM32F407ZGT6",
        chunk_size=512,
        max_retries=3,
    )
    return mock, session, mock.client  # type: ignore[return-value]


def deliver(mock: MockDevice, session: OtaSession, outgoing: list[bytes]) -> list[bytes]:
    """把 PC 的帧交给模拟设备，再把设备的回帧交回 PC。"""

    broker: FakeBroker = mock.client  # type: ignore[assignment]
    next_outgoing: list[bytes] = []
    for frame in outgoing:
        mock.on_message(mock.client, None, FakeMessage(mock.down_topic, frame))
    for uplink in broker.frames:
        next_outgoing.extend(session.on_raw_payload(uplink))
    broker.frames.clear()
    return next_outgoing


def run(mock: MockDevice, session: OtaSession, outgoing: list[bytes], max_steps: int = 500) -> None:
    for _ in range(max_steps):
        if not outgoing:
            return
        outgoing = deliver(mock, session, outgoing)
    raise AssertionError("模拟设备链路未收敛")


def test_mock_device_full_download_and_install() -> None:
    """从建会话一路走到自检确认，验证演示链路的完整闭环。"""

    mock, session, broker = make_pair()

    run(mock, session, session.start())
    assert session.phase == PHASE_READY, session.last_message
    assert session.committed_offset == len(FIRMWARE)
    assert mock.committed_offset == len(FIRMWARE)
    # 模拟设备的暂存内容必须与源固件一致，否则 FINISH 的 SHA 校验早就失败了。
    assert mock.staging.read(0, len(FIRMWARE)) == FIRMWARE

    # 安装：模拟设备会跑完 INSTALLING -> PENDING_CONFIRM -> CONFIRMED。
    run(mock, session, session.install())

    # 安装过程在子线程里模拟重启，等它把 BOOT_CONFIRM 与 STATUS 都发出来。
    # 必须**按顺序喂全部**上行帧：BOOT_CONFIRM 才是携带试运行次数的那一帧，
    # 只喂最后一条 STATUS 也能判定成功，但会丢掉试运行次数这个信息。
    import time

    for _ in range(200):
        if len(broker.frames) >= 2:
            break
        time.sleep(0.02)
    for uplink in list(broker.frames):
        session.on_raw_payload(uplink)
    broker.frames.clear()

    assert session.phase == PHASE_SUCCESS, session.last_message
    assert session.trial_attempts == 1
    assert mock.fw_version == "2.3.4.5"
    assert mock.phase == Phase.CONFIRMED


def test_mock_device_accepts_manifest_with_custom_chunk_size() -> None:
    mock, _session, _broker = make_pair()
    session = OtaSession(
        device_id=DEVICE_ID,
        request_id="job-mock-2",
        firmware=FIRMWARE,
        version=VERSION,
        device_model="STM32F407ZGT6",
        chunk_size=256,
    )
    run(mock, session, session.start())
    assert session.phase == PHASE_READY, session.last_message
    assert mock.staging.read(0, len(FIRMWARE)) == FIRMWARE


def test_mock_device_rejects_install_before_ready() -> None:
    """没下载完就安装，模拟设备必须拒绝（NACK_STATE），PC 必须落到 FAILED。"""

    mock, session, _broker = make_pair()
    session.start()
    # 手动构造一帧 INSTALL 并直接下发。
    from app.ota_protocol import encode_frame, encode_install_request

    install_frame = encode_frame(
        Cmd.INSTALL, session.transfer_id, 0, 0,
        encode_install_request(VERSION.packed),
    )
    mock.on_message(mock.client, None, FakeMessage(mock.down_topic, install_frame))
    broker: FakeBroker = mock.client  # type: ignore[assignment]
    assert broker.frames, "模拟设备应当回一帧 NACK"
    session.on_raw_payload(broker.frames[-1])
    assert session.phase == PHASE_FAILED


def test_mock_device_handles_duplicate_block() -> None:
    """重复块必须回 DUPLICATE 且不改写内容（与固件同语义）。"""

    from app.ota_protocol import Result, decode_ack

    mock, session, broker = make_pair()
    outgoing = deliver(mock, session, session.start())
    assert len(outgoing) == 1
    assert decode_frame(outgoing[0]).type == int(Cmd.DATA)

    # 同一个 DATA 帧投递两次。
    mock.on_message(mock.client, None, FakeMessage(mock.down_topic, outgoing[0]))
    first = decode_ack(decode_frame(broker.frames[-1]).payload)
    assert first.result_code == int(Result.OK)
    assert mock.committed_offset == 512

    mock.on_message(mock.client, None, FakeMessage(mock.down_topic, outgoing[0]))
    second = decode_ack(decode_frame(broker.frames[-1]).payload)
    assert second.result_code == int(Result.DUPLICATE)
    assert mock.committed_offset == 512


def test_mock_device_nacks_non_binary_downlink_gracefully() -> None:
    """下行收到 JSON 时不能崩（它可能是别的系统发的），也不能当 OTA 帧处理。"""

    mock, _session, broker = make_pair()
    mock.on_message(None, None, FakeMessage(mock.down_topic, b'{"cmd":"upgrade"}'))
    assert broker.frames == []


def test_mock_device_nacks_malformed_binary_frame() -> None:
    """是协议帧但 CRC 坏了：必须回 NACK_BAD_FRAME 并带上会话号，而不是静默丢弃。"""

    from app.ota_protocol import Result, decode_ack, encode_frame

    mock, session, broker = make_pair()
    damaged = bytearray(encode_frame(Cmd.DATA, session.transfer_id, 0, 0, b"\x00" * 8))
    damaged[-1] ^= 0xFF
    mock.on_message(mock.client, None, FakeMessage(mock.down_topic, bytes(damaged)))

    assert broker.frames, "坏帧也必须回一帧 NACK"
    ack = decode_ack(decode_frame(broker.frames[-1]).payload)
    assert ack.result_code == int(Result.NACK_BAD_FRAME)
    assert ack.transfer_id == session.transfer_id


@pytest.mark.skipif(not PROJECT_ROOT.exists(), reason="工程根目录不存在")
def test_project_root_is_sane() -> None:
    """占位断言，确保上面的路径推导没写错（跑错了会静默 skip 一堆测试）。"""

    assert (PROJECT_ROOT / "App" / "Core").is_dir()
    assert (BACKEND_ROOT / "app" / "ota_protocol.py").is_file()
