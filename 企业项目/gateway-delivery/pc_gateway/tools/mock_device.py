"""MQTT 模拟设备（V1 二进制 OTA）。

它模拟 STM32F407 + ESP8266 的主题、遥测字段和 **V1 二进制 OTA 协议**，
用于在没有真实硬件时把 P1~P3 的链路在 PC 上完整跑通。

重要的边界说明，避免误用：

- **它可以被信任来验证"流程能跑通"，但不能被信任来证明"协议实现正确"。**
  本文件是 Python 重新实现了一遍设备行为；如果它和固件在同一处理解错了，
  两边会一起错而互相自洽。协议正确性由 `backend/tests/test_ota_interop.py`
  保证——那里编译的是**真实的固件源码**。
- 它不写 Flash、不做断电续传持久化、不做 SHA-256 复算，这些只存在于真机上。

主题与设计书 4.1 一致：
    下行  gateway/{id}/ota/down   PC -> MCU
    上行  gateway/{id}/ota/up     MCU -> PC
"""

from __future__ import annotations

import argparse
import hashlib
import json
import math
import threading
import time
from typing import Any

import paho.mqtt.client as mqtt

# 让脚本既能在 pc_gateway/tools 下直接跑，也能被当作包导入。
import sys
from pathlib import Path

_BACKEND_ROOT = Path(__file__).resolve().parents[1] / "backend"
if str(_BACKEND_ROOT) not in sys.path:
    sys.path.insert(0, str(_BACKEND_ROOT))

from app.ota_protocol import (  # noqa: E402
    Ack,
    BootConfirm,
    Cmd,
    Frame,
    OtaProtocolError,
    Phase,
    Result,
    StatusReport,
    decode_frame,
    encode_ack,
    encode_boot_confirm,
    encode_frame,
    encode_status,
    looks_like_frame,
)

#: 模拟的暂存区容量，够放测试固件即可。
STAGING_CAPACITY = 1024 * 1024


def publish_json(client: mqtt.Client, topic: str, payload: dict[str, Any], qos: int = 1) -> None:
    client.publish(topic, json.dumps(payload, ensure_ascii=False), qos=qos, retain=False)


class StagingArea:
    """内存暂存区，语义对齐 W25Q128：擦除后是全 0xFF。"""

    def __init__(self) -> None:
        self.buffer = bytearray(b"\xFF" * STAGING_CAPACITY)

    def erase(self, size: int) -> None:
        self.buffer = bytearray(b"\xFF" * STAGING_CAPACITY)
        self.buffer[:size] = b"\xFF" * size

    def write(self, offset: int, data: bytes) -> None:
        self.buffer[offset : offset + len(data)] = data

    def read(self, offset: int, length: int) -> bytes:
        return bytes(self.buffer[offset : offset + length])


class MockDevice:
    """MQTT 模拟设备（JSON 遥测 + V1 二进制 OTA）。"""

    def __init__(
        self,
        host: str,
        port: int,
        device_id: str,
        device_model: str,
        install_step_delay: float = 1.0,
    ):
        self.host = host
        self.port = port
        self.device_id = device_id
        self.device_model = device_model
        # 模拟"重启 + 试运行"每步的耗时；测试里传 0 以免白等 2 秒。
        self.install_step_delay = install_step_delay
        self.seq = 0
        self.fw_version = "1.0.0.0"
        self.start_ts = time.monotonic()

        self.client = mqtt.Client(mqtt.CallbackAPIVersion.VERSION2, client_id=f"{device_id}-mock")
        self.client.on_connect = self.on_connect
        self.client.on_message = self.on_message

        # ---- OTA 会话状态（对应固件里的 gw_ota_manager_t）----
        self._lock = threading.Lock()
        self.staging = StagingArea()
        self.transfer_id = 0
        self.active = False
        self.phase = Phase.EMPTY
        self.expected_seq = 0
        self.committed_offset = 0
        self.firmware_size = 0
        self.chunk_size = 512
        self.total_chunks = 0
        self.image_sha256 = b""
        self.image_crc32 = 0
        self.image_version = 0
        self.trial_attempts = 0

    # ------------------------------------------------------------------
    # MQTT
    # ------------------------------------------------------------------

    @property
    def up_topic(self) -> str:
        return f"gateway/{self.device_id}/ota/up"

    @property
    def down_topic(self) -> str:
        return f"gateway/{self.device_id}/ota/down"

    def on_connect(self, client: mqtt.Client, userdata: Any, flags: Any, reason_code: Any, properties: Any) -> None:
        client.subscribe(self.down_topic, qos=1)
        self.publish_status(online=True)

    def on_message(self, client: mqtt.Client, userdata: Any, message: Any) -> None:
        raw = bytes(message.payload)
        if not looks_like_frame(raw):
            payload = json.loads(raw.decode("utf-8"))
            if payload.get("cmd") == "upgrade":
                # 旧版 JSON 命令：明确拒绝并提示，而不是假装没收到。
                self._log("收到已废弃的 JSON OTA 命令，设备只接受 ota/down 上的 V1 二进制帧")
            return
        try:
            frame = decode_frame(raw)
        except OtaProtocolError as exc:
            # 固件对"是协议帧但非法"回 NACK_BAD_FRAME 并带上帧头里的会话号。
            from app.ota_protocol import peek_transfer_id

            self._log(f"下行帧非法：{exc}")
            self._send_ack(
                Ack(peek_transfer_id(raw), 0, self.expected_seq, self.committed_offset,
                    Result.NACK_BAD_FRAME)
            )
            return
        with self._lock:
            self._handle(frame)

    def _send_ack(self, ack: Ack) -> None:
        payload = encode_ack(ack)
        self.client.publish(
            self.up_topic,
            encode_frame(Cmd.ACK, ack.transfer_id, ack.acked_seq, ack.committed_offset, payload),
            qos=1,
            retain=False,
        )

    def _send_status(self) -> None:
        report = StatusReport(
            transfer_id=self.transfer_id,
            phase=int(self.phase),
            result_code=int(Result.OK),
            committed_offset=self.committed_offset,
            firmware_size=self.firmware_size,
            image_version=self.image_version,
        )
        self.client.publish(
            self.up_topic,
            encode_frame(Cmd.STATUS, report.transfer_id, 0, report.committed_offset,
                         encode_status(report)),
            qos=1,
            retain=False,
        )

    def _send_boot_confirm(self) -> None:
        payload = encode_boot_confirm(
            BootConfirm(image_version=self.image_version, trial_attempts=self.trial_attempts)
        )
        # transfer_id 传 0：与固件一致，复位后 RAM 会话已丢失。
        self.client.publish(
            self.up_topic,
            encode_frame(Cmd.BOOT_CONFIRM, 0, 0, 0, payload),
            qos=1,
            retain=False,
        )

    # ------------------------------------------------------------------
    # 协议处理
    # ------------------------------------------------------------------

    def _handle(self, frame: Frame) -> None:
        if frame.type == int(Cmd.START):
            self._on_start(frame)
        elif frame.type == int(Cmd.DATA):
            self._on_data(frame)
        elif frame.type == int(Cmd.FINISH):
            self._on_finish(frame)
        elif frame.type == int(Cmd.CANCEL):
            self._on_cancel(frame)
        elif frame.type == int(Cmd.QUERY):
            self._send_status()
        elif frame.type == int(Cmd.INSTALL):
            self._on_install(frame)
        else:
            self._log(f"忽略非法下行命令 0x{frame.type:02X}")

    def _on_start(self, frame: Frame) -> None:
        from app.ota_protocol import decode_manifest

        try:
            manifest = decode_manifest(frame.payload)
        except OtaProtocolError:
            self._send_ack(Ack(frame.transfer_id, 0, self.expected_seq, self.committed_offset,
                               Result.NACK_RANGE))
            return

        same_session = (
            self.active
            and self.transfer_id == frame.transfer_id
            and self.firmware_size == manifest.firmware_size
            and self.chunk_size == manifest.chunk_size
        )
        if not same_session:
            self.staging.erase(manifest.firmware_size)
            self.expected_seq = 0
            self.committed_offset = 0
            self.transfer_id = frame.transfer_id
            self.firmware_size = manifest.firmware_size
            self.chunk_size = manifest.chunk_size
            self.total_chunks = manifest.total_chunks
            self.image_sha256 = manifest.firmware_sha256
            self.image_crc32 = manifest.firmware_crc32
            self.image_version = manifest.version.packed
            self.trial_attempts = 0
            self.active = True
            self.phase = Phase.RECEIVING
            self._log(
                f"会话建立 transfer=0x{frame.transfer_id:08X} "
                f"v{manifest.version} size={manifest.firmware_size} chunk={manifest.chunk_size}"
            )
        else:
            self._log("重复 START：幂等确认，保留现有进度")

        self._send_ack(
            Ack(frame.transfer_id,
                self.expected_seq - 1 if self.expected_seq else 0,
                self.expected_seq,
                self.committed_offset,
                Result.OK)
        )

    def _expected_chunk_length(self) -> int:
        return min(self.chunk_size, self.firmware_size - self.committed_offset)

    def _on_data(self, frame: Frame) -> None:
        if not self.active or self.phase != Phase.RECEIVING:
            self._send_ack(Ack(frame.transfer_id, self.expected_seq, self.expected_seq,
                               self.committed_offset, Result.NACK_STATE))
            return
        if frame.transfer_id != self.transfer_id:
            self._send_ack(Ack(self.transfer_id, self.expected_seq, self.expected_seq,
                               self.committed_offset, Result.NACK_SESSION))
            return

        if frame.seq < self.expected_seq:
            # 重复块：内容一致才幂等确认，否则是冲突。
            stored = self.staging.read(frame.offset, frame.payload_length)
            result = Result.DUPLICATE if stored == frame.payload else Result.NACK_CONFLICT
            self._send_ack(Ack(self.transfer_id, frame.seq, self.expected_seq,
                               self.committed_offset, result))
            return
        if frame.seq > self.expected_seq:
            self._send_ack(Ack(self.transfer_id, self.expected_seq, self.expected_seq,
                               self.committed_offset, Result.NACK_SEQUENCE))
            return

        want = self._expected_chunk_length()
        if frame.offset != self.committed_offset or frame.payload_length != want:
            self._send_ack(Ack(self.transfer_id, self.expected_seq, self.expected_seq,
                               self.committed_offset, Result.NACK_RANGE))
            return

        self.staging.write(frame.offset, frame.payload)
        # 读回比较：与固件契约一致，"写调用返回"不等于"数据已落盘"。
        if self.staging.read(frame.offset, frame.payload_length) != frame.payload:
            self._send_ack(Ack(self.transfer_id, self.expected_seq, self.expected_seq,
                               self.committed_offset, Result.NACK_FLASH))
            return

        self.expected_seq += 1
        self.committed_offset += frame.payload_length
        self._send_ack(Ack(self.transfer_id, self.expected_seq - 1, self.expected_seq,
                           self.committed_offset, Result.OK))

    def _on_finish(self, frame: Frame) -> None:
        if not self.active or self.phase != Phase.RECEIVING:
            self._send_ack(Ack(frame.transfer_id, self.expected_seq, self.expected_seq,
                               self.committed_offset, Result.NACK_STATE))
            return
        if self.committed_offset != self.firmware_size:
            self._send_ack(Ack(self.transfer_id, self.expected_seq, self.expected_seq,
                               self.committed_offset, Result.NACK_RANGE))
            return

        digest = hashlib.sha256(self.staging.read(0, self.firmware_size)).digest()
        if digest != self.image_sha256:
            self.phase = Phase.FAILED
            self._send_ack(Ack(self.transfer_id, self.expected_seq, self.expected_seq,
                               self.committed_offset, Result.NACK_HASH))
            self._log("整镜像 SHA-256 校验失败")
            return

        self.phase = Phase.READY
        self._send_ack(Ack(self.transfer_id, self.expected_seq, self.expected_seq,
                           self.committed_offset, Result.OK))
        self._log(f"整镜像校验通过（{self.firmware_size} 字节），等待安装指令")

    def _on_cancel(self, frame: Frame) -> None:
        self.active = False
        self.phase = Phase.EMPTY
        self.expected_seq = 0
        self.committed_offset = 0
        self._send_ack(Ack(frame.transfer_id, 0, 0, 0, Result.OK))
        self._log("会话已取消")

    def _on_install(self, frame: Frame) -> None:
        from app.ota_protocol import decode_install_request

        try:
            requested = decode_install_request(frame.payload)
        except OtaProtocolError:
            self._send_ack(Ack(frame.transfer_id, 0, 0, 0, Result.NACK_RANGE))
            return
        if self.phase != Phase.READY:
            self._send_ack(Ack(frame.transfer_id, 0, 0, 0, Result.NACK_STATE))
            return
        if requested != self.image_version:
            # 版本不符说明服务器串了会话；装上去就是刷了份过期的固件。
            self._send_ack(Ack(frame.transfer_id, 0, 0, 0, Result.NACK_SESSION))
            return

        self._send_ack(Ack(frame.transfer_id, 0, 0, 0, Result.OK))
        threading.Thread(target=self._simulate_install, daemon=True).start()

    def _simulate_install(self) -> None:
        """模拟"落盘 INSTALL_PENDING -> 重启 -> 试运行 -> 自检确认"。"""

        with self._lock:
            self.phase = Phase.INSTALLING
        self._send_status()
        self._log("INSTALL_PENDING 已落盘，模拟重启")

        time.sleep(self.install_step_delay)
        with self._lock:
            self.phase = Phase.PENDING_CONFIRM
            # 试运行次数用计数而非标志：这里模拟第一次开机就成功。
            self.trial_attempts = 1
        self._send_status()

        time.sleep(self.install_step_delay)
        with self._lock:
            self.phase = Phase.CONFIRMED
            self.fw_version = str(
                f"{self.image_version >> 24}.{(self.image_version >> 16) & 0xFF}."
                f"{(self.image_version >> 8) & 0xFF}.{self.image_version & 0xFF}"
            )
            self.active = False
        # 先"落盘"再上报：设计书 7.4 步骤 8 要求本地确认先于联网确认。
        self._send_boot_confirm()
        self._send_status()
        self.publish_status(online=True)
        self._log(f"自检确认完成，当前固件版本 {self.fw_version}")

    # ------------------------------------------------------------------
    # JSON 遥测
    # ------------------------------------------------------------------

    def publish_status(self, *, online: bool) -> None:
        publish_json(
            self.client,
            f"gateway/{self.device_id}/status",
            {
                "device_id": self.device_id,
                "online": online,
                "fw_version": self.fw_version,
                "uptime_ms": int((time.monotonic() - self.start_ts) * 1000),
                "rssi": -42,
                "mock": True,
            },
        )

    def publish_telemetry(self) -> None:
        self.seq += 1
        phase = self.seq / 12.0
        vib_x = 420 + int(math.sin(phase * 0.9) * 60)
        vib_y = 360 + int(math.cos(phase * 0.7) * 45)
        vib_z = 280 + int(math.sin(phase * 1.3) * 35)
        vib_total = int(math.sqrt((vib_x * vib_x) + (vib_y * vib_y) + (vib_z * vib_z)))
        publish_json(
            self.client,
            f"gateway/{self.device_id}/telemetry",
            {
                "device_id": self.device_id,
                "seq": self.seq,
                "uptime_ms": int((time.monotonic() - self.start_ts) * 1000),
                "temperature_c": round(26.0 + math.sin(phase) * 2.0, 2),
                "humidity_pct": round(58.0 + math.cos(phase) * 6.0, 2),
                "noise_raw": vib_total,
                "vibration_x_mg": vib_x,
                "vibration_y_mg": vib_y,
                "vibration_z_mg": vib_z,
                "audio_rms_dbfs": round(-42.0 + math.sin(phase * 0.55) * 5.0, 2),
                "fw_version": self.fw_version,
                "rssi": -42,
                "mock": True,
            },
        )

    def _log(self, message: str) -> None:
        print(f"[{self.device_id}] OTA {message}", flush=True)

    def run(self) -> None:
        self.client.connect(self.host, self.port, keepalive=30)
        self.client.loop_start()
        try:
            while True:
                self.publish_status(online=True)
                self.publish_telemetry()
                time.sleep(2.0)
        finally:
            self.publish_status(online=False)
            self.client.loop_stop()
            self.client.disconnect()


def main() -> None:
    parser = argparse.ArgumentParser(description="STM32F407 网关 MQTT 模拟设备（V1 二进制 OTA）")
    parser.add_argument("--host", default="127.0.0.1")
    parser.add_argument("--port", type=int, default=1883)
    parser.add_argument("--device-id", default="F407_1")
    parser.add_argument("--device-model", default="STM32F407ZGT6")
    args = parser.parse_args()
    MockDevice(args.host, args.port, args.device_id, args.device_model).run()


if __name__ == "__main__":
    main()
