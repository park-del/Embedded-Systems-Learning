"""设备侧固件夹具：把 App/Core 下的 OTA 源码编译成动态库并包装成"假设备"。

抽出本模块是为了让多个测试文件共用同一份夹具构建逻辑（互通测试、作业编排
测试都要用），避免出现"两处各编一份、参数不一致"的分叉。

为什么值得这么做：给 Python 写一个"仿设备"只能证明"我的假设备和我的驱动
互相一致"；直接编译固件源码才能证明**PC 与真实固件**能对话。
"""

from __future__ import annotations

import ctypes
import os
import shutil
import subprocess
from pathlib import Path

#: 本文件位于 <root>/pc_gateway/backend/tests/，因此向上四级是工程根。
PROJECT_ROOT = Path(__file__).resolve().parents[3]

GCC_CANDIDATES = (
    r"E:\msys64\mingw64\bin\gcc.exe",
    r"C:\msys64\mingw64\bin\gcc.exe",
)

DEVICE_SOURCES = (
    "pc_gateway/tools/ota_device_harness.c",
    "App/Core/gw_ota_transport.c",
    "App/Core/gw_ota_manager.c",
    "App/Core/gw_ota_protocol.c",
    "App/Core/gw_sha256.c",
    "App/Core/gw_crc.c",
)


def find_gcc() -> str | None:
    for candidate in GCC_CANDIDATES:
        if Path(candidate).exists():
            return candidate
    return shutil.which("gcc")


def gcc_env(gcc: str) -> dict[str, str]:
    """构造子进程环境：必须把 gcc 所在目录放进 PATH。

    MinGW 的 cc1.exe / as.exe 由 gcc.exe 按 PATH 查找运行时 DLL；只给绝对路径
    调用 gcc 而不改 PATH 时，编译会**静默失败**（退出码非 0、输出为空），
    排查成本极高。这条坑在本项目已经踩过一次，这里做硬防护。
    """

    env = dict(os.environ)
    env["PATH"] = str(Path(gcc).resolve().parent) + os.pathsep + env.get("PATH", "")
    return env


def build_device_library(destination: Path) -> Path:
    """编译设备夹具动态库，返回库路径。失败时抛 RuntimeError 并带上诊断信息。"""

    gcc = find_gcc()
    if gcc is None:
        raise RuntimeError("未找到 gcc")

    command = [
        gcc,
        "-shared",
        "-fPIC",
        "-std=c11",
        "-Wall",
        "-Wextra",
        "-I",
        str(PROJECT_ROOT / "App" / "Inc"),
        "-I",
        str(PROJECT_ROOT / "Shared"),
        *[str(PROJECT_ROOT / source) for source in DEVICE_SOURCES],
        "-o",
        str(destination),
    ]
    env = gcc_env(gcc)
    result = subprocess.run(command, capture_output=True, text=True, env=env)
    if result.returncode != 0:
        raise RuntimeError(
            "设备夹具编译失败：\n"
            f"命令：{' '.join(command)}\n"
            f"stdout：{result.stdout}\n"
            f"stderr：{result.stderr}"
        )
    return destination


class DeviceHarness:
    """把固件动态库包装成一个"只会收帧、回帧"的假设备。

    刻意不在这里实现任何协议判断：所有判断都由固件完成，本类只负责
    ctypes 参数封送与"取回一帧上行"的循环。
    """

    MAX_UPLINK = 4096

    def __init__(self, library_path: Path) -> None:
        self._lib = ctypes.CDLL(str(library_path))
        self._lib.ota_harness_reset.restype = None
        self._lib.ota_harness_feed.restype = ctypes.c_uint32
        self._lib.ota_harness_feed.argtypes = [
            ctypes.c_char_p,
            ctypes.c_uint32,
            ctypes.c_char_p,
            ctypes.c_uint32,
        ]
        self._lib.ota_harness_committed_offset.restype = ctypes.c_uint32
        self._lib.ota_harness_expected_seq.restype = ctypes.c_uint32
        self._lib.ota_harness_phase.restype = ctypes.c_uint32
        self._lib.ota_harness_flash_read.restype = ctypes.c_uint32
        self._lib.ota_harness_flash_read.argtypes = [
            ctypes.c_uint32,
            ctypes.c_char_p,
            ctypes.c_uint32,
        ]
        self._lib.ota_harness_transport_frames_in.restype = ctypes.c_uint32
        self._lib.ota_harness_transport_frames_invalid.restype = ctypes.c_uint32
        self.reset()

    def reset(self) -> None:
        self._lib.ota_harness_reset()

    def feed(self, frame: bytes) -> bytes:
        """喂一帧，返回设备产生的上行帧（可能为空）。"""

        out = ctypes.create_string_buffer(self.MAX_UPLINK)
        length = self._lib.ota_harness_feed(frame, len(frame), out, self.MAX_UPLINK)
        assert length <= self.MAX_UPLINK
        return out.raw[:length]

    @property
    def committed_offset(self) -> int:
        return int(self._lib.ota_harness_committed_offset())

    @property
    def expected_seq(self) -> int:
        return int(self._lib.ota_harness_expected_seq())

    @property
    def phase(self) -> int:
        return int(self._lib.ota_harness_phase())

    @property
    def frames_in(self) -> int:
        return int(self._lib.ota_harness_transport_frames_in())

    @property
    def frames_invalid(self) -> int:
        return int(self._lib.ota_harness_transport_frames_invalid())

    def staging(self, offset: int, length: int) -> bytes:
        out = ctypes.create_string_buffer(length)
        got = self._lib.ota_harness_flash_read(offset, out, length)
        assert got == length, f"暂存区回读失败：要 {length} 实际 {got}"
        return out.raw[:length]
