"""pytest 共享夹具。

隔离服务数据目录与真实 MQTT 连接，并提供"设备侧固件动态库"夹具：
由真实 `App/Core` 源码编译，供互通测试与作业编排测试共用。

无 gcc 的环境会自动 skip 依赖它的测试，不会把套件变红。
"""

from __future__ import annotations

import sys
from pathlib import Path
from typing import Iterator

import pytest

BACKEND_ROOT = Path(__file__).resolve().parents[1]
if str(BACKEND_ROOT) not in sys.path:
    sys.path.insert(0, str(BACKEND_ROOT))

from ota_device import DeviceHarness, build_device_library, find_gcc  # noqa: E402


@pytest.fixture(autouse=True)
def isolate_server_resources(tmp_path, monkeypatch):
    """API lifespan tests must never connect to the real broker or use real files."""
    from app import main
    from app.mqtt_service import MqttService

    data = tmp_path / 'server-data'
    data.mkdir()
    monkeypatch.setattr(main.settings, 'data_dir', data)
    monkeypatch.setattr(main.settings, 'audio_dir', data / 'audio')
    monkeypatch.setattr(main.settings, 'firmware_dir', data / 'firmware')
    monkeypatch.setattr(main.settings, 'database_path', data / 'gateway.sqlite3')
    monkeypatch.setattr(main.db, 'path', data / 'gateway.sqlite3')
    monkeypatch.setattr(MqttService, 'start', lambda self, loop: None)


@pytest.fixture(scope="session")
def device(tmp_path_factory: pytest.TempPathFactory) -> Iterator[DeviceHarness]:
    """编译并加载设备侧固件动态库。

    会话级作用域：编译一次即可，各测试自行调用 ``reset()`` 隔离状态。
    """

    if find_gcc() is None:
        pytest.skip("未找到 gcc，跳过需要真实固件的测试")

    build_dir = tmp_path_factory.mktemp("ota_device")
    library_path = build_device_library(build_dir / "ota_device.dll")
    harness = DeviceHarness(library_path)
    yield harness
    harness.reset()
