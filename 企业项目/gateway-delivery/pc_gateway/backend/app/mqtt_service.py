from __future__ import annotations

import asyncio
import json
import logging
import math
import secrets
import struct
import threading
import time
import zlib
from types import SimpleNamespace
from dataclasses import dataclass
from typing import Any, Awaitable, Callable

from .audio_wav import (
    AudioChunkError,
    assemble_wav_if_complete,
    decode_pcm_chunk_b64,
    first_missing_pcm_chunk,
    reset_pcm_chunks_for_new_geometry,
    save_pcm_chunk,
    verify_ready_pcm_chunk,
)
from .audio_progress import audio_progress
from .audio_spectrum import validated_spectrum
from .leak_trial import LeakTrial
from .signal_features import SIGNAL_CALIBRATION, SIGNAL_SUMMARY, decode_signal_summary
from .audio_upload_metrics import AudioUploadMetrics, clock
from .audio_group_commit import AudioWriter
from .config import Settings
from .database import Database, utc_now
from .ota_protocol import (
    Ack as OtaAck,
    Cmd as OtaCmd,
    Result as OtaResult,
    decode_frame as decode_ota_frame,
    decode_manifest,
    encode_ack as encode_ota_ack,
    encode_frame as encode_ota_frame,
    looks_like_frame,
)
from .v3_protocol import (
    ACK, ACK_REQUIRED, ALARM, AUDIO_CHUNK, AUDIO_END, AUDIO_REQUEST,
    AUDIO_SAMPLES_PER_CHUNK, CAN_DATA,
    CONFIG, ERROR_FRAME, HEARTBEAT, HISTORY_DATA, HISTORY_QUERY, OFFLINE_COMPLETE, OFFLINE_PROGRESS,
    OTA_CHUNK, OTA_END, OTA_START, REGISTER, RUN_CONTROL, TELEMETRY, VIBRATION_CHUNK,
    VIBRATION_END, VIBRATION_REQUEST,
    Frame, PCM_S16_BE, RESPONSE, ERROR, V3ProtocolError, decode_audio_chunk,
    decode_ack, decode_alarm, decode_audio_end, decode_can_data, decode_frame,
    decode_heartbeat, decode_history_data, decode_offline_query, decode_register,
    decode_telemetry, decode_vibration_chunk, decode_vibration_end, encode_ack,
    encode_audio_request, encode_config, encode_error, encode_frame, encode_history_query,
    encode_offline_complete, encode_run_control,
    encode_ota_chunk, encode_ota_end, encode_ota_start, encode_vibration_request,
    looks_like_v3_frame,
)

try:
    import paho.mqtt.client as mqtt
except ModuleNotFoundError:  # pragma: no cover - dependency check path
    mqtt = None


Broadcast = Callable[[dict[str, Any]], Awaitable[None]]
#: OTA 上行载荷处理回调；返回 True 表示已消费该载荷。
OtaUplinkHandler = Callable[[str, bytes], bool]
DeviceVersionHandler = Callable[[str, str], None]

#: 设备订阅的下行主题（PC -> MCU），与设计书 4.1 一致。
OTA_DOWN_TOPIC = "gateway/{device_id}/ota/down"
#: 设备发布的上行主题（MCU -> PC）。
OTA_UP_TOPIC = "gateway/{device_id}/ota/up"


@dataclass
class MqttRuntimeState:
    enabled: bool = False
    connected: bool = False
    last_error: str = ""
    messages_received: int = 0
    last_message_topic: str = ""
    last_message_monotonic: float = 0.0
    subscription_refreshes: int = 0
    reconnects: int = 0
    ignored_messages: int = 0


@dataclass
class PendingAudioCommand:
    device_id: str
    capture_id: int
    duration_ms: int
    sequence: int
    sent_monotonic: float
    retries: int = 0


@dataclass
class PendingVibrationCommand:
    device_id: str
    capture_id: int
    duration_ms: int
    sequence: int
    sent_monotonic: float
    retries: int = 0


@dataclass
class VibrationCommandState:
    device_id: str
    capture_id: int
    status: str
    result_code: int | None
    error_message: str
    updated_monotonic: float


class MqttService:
    """后台 MQTT 接入服务。

    该类只负责协议入口和出口：订阅设备上报 Topic，将 JSON payload 显式写入 SQLite，
    并把升级命令发布到设备 Topic。耗时的数据库操作保持短小，避免阻塞 MQTT 网络线程。
    """

    _SUBSCRIPTIONS = (
        ("gateway/+/telemetry", 1),
        ("gateway/+/status", 1),
        ("gateway/+/ota/up", 1),
        ("gateway/+/ota/progress", 1),
        ("gateway/+/ota/result", 1),
        ("gateway/+/up", 1),
        ("gateway/+/audio/result", 1),
        ("gateway/+/audio/chunk", 1),
        ("gateway/+/log", 0),
        ("gateway/backend/health", 0),
    )

    def __init__(self, settings: Settings, database: Database, broadcaster: Broadcast):
        self.settings = settings
        self.database = database
        self.broadcaster = broadcaster
        self.state = MqttRuntimeState(enabled=mqtt is not None)
        self._loop: asyncio.AbstractEventLoop | None = None
        self._client: Any | None = None
        self._log = logging.getLogger("gateway.mqtt")
        self._audio_metrics = AudioUploadMetrics(logging.getLogger("uvicorn.error"))
        self._audio_writer = AudioWriter(self)
        self.leak_trial = LeakTrial()
        self._calibration_lock = threading.Lock()
        self._calibration_pending: dict[str, tuple[int, int, threading.Event]] = {}
        self._calibration_results: dict[str, int] = {}
        self._ota_uplink: OtaUplinkHandler | None = None
        self._device_version_handler: DeviceVersionHandler | None = None
        self._last_subscription_refresh = 0.0
        self._connected_monotonic = 0.0
        self._disconnected_monotonic = time.monotonic()
        self._last_reconnect_attempt = 0.0
        self._last_probe_monotonic = 0.0
        self._restart_lock = threading.Lock()
        self._v3_sequence = secrets.randbits(31) or 1
        self._v3_lock = threading.Lock()
        self._audio_commands_lock = threading.Lock()
        self._audio_commands: dict[int, PendingAudioCommand] = {}
        self._vibration_commands_lock = threading.Lock()
        self._vibration_commands: dict[int, PendingVibrationCommand] = {}
        self._vibration_command_states: dict[int, VibrationCommandState] = {}
        self._ota_v3_manifests: dict[int, Any] = {}
        self._ota_v3_pending: dict[int, tuple[Any, Any]] = {}

    def set_ota_uplink(self, handler: OtaUplinkHandler) -> None:
        """注册 OTA 上行处理回调。

        用 setter 而不是构造参数，是因为编排器需要反向调用本类来下发帧，
        构造参数会形成循环依赖；注册顺序则固定在启动阶段，不存在竞态。
        """

        self._ota_uplink = handler

    def set_device_version_handler(self, handler: DeviceVersionHandler) -> None:
        """Register the fallback OTA confirmation hook used by V3 REGISTER."""

        self._device_version_handler = handler

    def start(self, loop: asyncio.AbstractEventLoop) -> None:
        if mqtt is None:
            self.state.last_error = "paho-mqtt 未安装，MQTT 接入未启动"
            return
        self._loop = loop
        self._client = mqtt.Client(
            mqtt.CallbackAPIVersion.VERSION2,
            client_id=self.settings.mqtt_client_id,
            protocol=mqtt.MQTTv311,
        )
        self._client.on_connect = self._on_connect
        self._client.on_disconnect = self._on_disconnect
        self._client.on_message = self._on_message
        self._client.reconnect_delay_set(min_delay=1, max_delay=10)
        try:
            self._client.connect_async(self.settings.mqtt_host, self.settings.mqtt_port, keepalive=30)
            self._client.loop_start()
        except Exception as exc:  # noqa: BLE001 - startup error is reported through health API
            self.state.last_error = str(exc)

    def stop(self) -> None:
        self._audio_writer.close()
        self._audio_writer = AudioWriter(self)
        client = self._client
        self._client = None
        self.state.connected = False
        if client is not None:
            try:
                client.disconnect()
            finally:
                client.loop_stop()

    def restart(self, reason: str) -> None:
        """重建 Paho 客户端，修复 TCP 尚在但回调线程不再收包的假连接。"""

        if self._loop is None or not self._restart_lock.acquire(blocking=False):
            return
        try:
            loop = self._loop
            self.stop()
            self.state.reconnects += 1
            self.state.last_error = reason
            self.start(loop)
        finally:
            self._restart_lock.release()

    def watchdog_tick(
        self,
        *,
        stale_after_sec: float = 45.0,
        probe_interval_sec: float = 15.0,
        reconnect_interval_sec: float = 10.0,
    ) -> bool:
        """验证 MQTT 收发回环；连接假死时返回 True 并执行重连。"""

        now = time.monotonic()
        if self._client is None:
            return False

        # Paho normally reconnects by itself, but its network thread can leave the
        # client disconnected indefinitely after a local broker restart. Rebuild the
        # client at a bounded rate so the web service recovers without being restarted.
        if not self.state.connected:
            if (now - self._last_reconnect_attempt) < reconnect_interval_sec:
                return False
            self._last_reconnect_attempt = now
            self.restart(
                f"MQTT disconnected for {int(now - self._disconnected_monotonic)} s; reconnecting"
            )
            return True

        self._pump_audio_commands()
        self._pump_vibration_commands()

        self.refresh_subscriptions()
        if (now - self._last_probe_monotonic) >= probe_interval_sec:
            payload = json.dumps({"ts": time.time()}, separators=(",", ":"))
            info = self._client.publish("gateway/backend/health", payload, qos=0, retain=False)
            if info.rc == mqtt.MQTT_ERR_SUCCESS:
                self._last_probe_monotonic = now

        reference = max(self.state.last_message_monotonic, self._connected_monotonic)
        if reference > 0.0 and (now - reference) >= stale_after_sec:
            self.restart(f"MQTT receive loop stalled for {int(now - reference)} s; reconnecting")
            return True
        return False

    def publish_ota_command(self, device_id: str, payload: dict[str, Any]) -> bool:
        """发布旧版 HTTP 下载式 OTA 命令（JSON）。

        **这是历史遗留接口**：设备侧固件现在只认 `ota/down` 上的 V1 二进制帧，
        不再解析这里的 JSON。保留它只是为了不破坏现有前端页面；
        新的 OTA 流程请走 `publish_ota_down`。
        """

        if self._client is None or not self.state.connected:
            self.state.last_error = "MQTT 未连接，OTA 命令未发布"
            return False
        topic = f"gateway/{device_id}/ota/cmd"
        info = self._client.publish(topic, json.dumps(payload, ensure_ascii=False), qos=1, retain=False)
        return info.rc == 0

    def publish_ota_down(self, device_id: str, frames: list[bytes]) -> bool:
        """下发 OTA 帧；数据面优先封装为 V3 0x8010..0x8012。

        QoS 1 但 **retain=False**：设计书 4.1 明确要求 OTA 数据不 retain，
        否则设备重连后会被投递一帧过期的固件块。
        只要有一帧发布失败就返回 False，让编排器在下一个 tick 重传——
        宁可重复发送（设备对重复块是幂等的），也不能漏发。
        """

        if self._client is None or not self.state.connected:
            self.state.last_error = "MQTT 未连接，OTA 下行帧未发布"
            return False

        ok = True
        for raw_v1 in frames:
            topic = OTA_DOWN_TOPIC.format(device_id=device_id)
            wire = raw_v1
            if self.settings.ota_v3_downlink_enabled:
                ota = decode_ota_frame(raw_v1)
                command = ota.command
                v3_payload: bytes | None = None
                v3_command = 0
                if command == OtaCmd.START:
                    manifest = decode_manifest(ota.payload)
                    self._ota_v3_manifests[ota.transfer_id] = manifest
                    v3_command = OTA_START
                    v3_payload = encode_ota_start(ota.transfer_id, ota.payload)
                elif command == OtaCmd.DATA:
                    v3_command = OTA_CHUNK
                    v3_payload = encode_ota_chunk(ota.transfer_id, ota.seq, ota.offset, ota.payload)
                elif command == OtaCmd.FINISH:
                    manifest = self._ota_v3_manifests.get(ota.transfer_id)
                    if manifest is not None:
                        v3_command = OTA_END
                        v3_payload = encode_ota_end(
                            ota.transfer_id, manifest.firmware_size,
                            manifest.firmware_crc32, manifest.firmware_sha256,
                        )
                if v3_payload is not None:
                    topic = f"gateway/{device_id}/down"
                    v3_sequence = self._next_v3_sequence()
                    wire = encode_frame(Frame(
                        ACK_REQUIRED, self._numeric_device_id(device_id),
                        v3_sequence, v3_command, v3_payload,
                    ))
                    self._ota_v3_pending[v3_sequence] = (
                        ota, self._ota_v3_manifests.get(ota.transfer_id)
                    )
            info = self._client.publish(topic, wire, qos=1, retain=False)
            if info.rc != 0:
                ok = False
                self.state.last_error = f"OTA 下行发布失败 rc={info.rc}"
        return ok

    def publish_audio_capture_command(self, device_id: str, payload: dict[str, Any]) -> bool:
        """发布水音采集命令。

        当前 PC 阶段使用 JSON MQTT 作为调试入口；后续 STM32 V3 二进制协议接入时，
        这里会替换为 `0x8009` 帧编码后的二进制 payload。
        """

        if self._client is None or not self.state.connected:
            self.state.last_error = "MQTT 未连接，水音采集命令未发布"
            return False
        topic = f"gateway/{device_id}/audio/cmd"
        info = self._client.publish(topic, json.dumps(payload, ensure_ascii=False), qos=1, retain=False)
        return info.rc == 0

    @staticmethod
    def _numeric_device_id(device_id: str) -> int:
        try:
            return int(device_id.rsplit("_", 1)[1])
        except (IndexError, ValueError) as exc:
            raise V3ProtocolError(f"device id has no numeric suffix: {device_id}") from exc

    def start_signal_calibration(self, device_id: str, boot_id: int, windows: int) -> tuple[str, int | None]:
        sequence = self._next_v3_sequence()
        frame = encode_frame(Frame(ACK_REQUIRED, self._numeric_device_id(device_id), sequence,
                                   SIGNAL_CALIBRATION, struct.pack(">BBHI", 1, 1, windows, boot_id)))
        received = threading.Event()
        with self._calibration_lock:
            if device_id in self._calibration_pending:
                return "busy", None
            self._calibration_pending[device_id] = (sequence, boot_id, received)
        try:
            published = self._publish_confirmed(f"gateway/{device_id}/down", frame)
            if published:
                received.wait(5.0)
            with self._calibration_lock:
                result = self._calibration_results.get(device_id)
            if result is not None:
                return "acknowledged", result
            return "unconfirmed", None
        finally:
            with self._calibration_lock:
                self._calibration_pending.pop(device_id, None)
                self._calibration_results.pop(device_id, None)


    def _next_v3_sequence(self) -> int:
        with self._v3_lock:
            self._v3_sequence = (self._v3_sequence + 1) & 0xFFFFFFFF
            if self._v3_sequence == 0:
                self._v3_sequence = 1
            return self._v3_sequence

    def _publish_confirmed(self, topic: str, payload: bytes, *, timeout_sec: float = 2.0) -> bool:
        """Publish QoS1 data and require the broker PUBACK before reporting success.

        ``MQTT_ERR_SUCCESS`` only means Paho accepted the message into its local queue.  A
        wedged network loop can therefore make the HTTP API claim success while no packet
        reaches the broker or device.  Command entry points run outside Paho's callback
        thread, so waiting briefly for PUBACK is safe here.  ACK responses generated inside
        ``_on_message`` intentionally keep using the non-blocking publish path.
        """

        client = self._client
        if client is None or not self.state.connected:
            return False
        is_connected = getattr(client, "is_connected", None)
        if callable(is_connected) and not bool(is_connected()):
            self.state.last_error = "MQTT socket is disconnected"
            return False
        info = client.publish(topic, payload, qos=1, retain=False)
        if info.rc != mqtt.MQTT_ERR_SUCCESS:
            self.state.last_error = f"MQTT publish failed rc={info.rc}"
            return False
        try:
            info.wait_for_publish(timeout=timeout_sec)
            published = bool(info.is_published())
        except (RuntimeError, ValueError) as exc:
            published = False
            self.state.last_error = f"MQTT PUBACK failed: {exc}"
        if not published:
            self.state.last_error = self.state.last_error or "MQTT PUBACK timeout"
            self.restart(self.state.last_error)
        return published

    def publish_v3_audio_capture(self, device_id: str, *, capture_id: int,
                                 duration_ms: int) -> tuple[bool, int]:
        """Publish the normative V3 0x8009 request, never a JSON surrogate."""

        sequence = self._next_v3_sequence()
        frame = encode_frame(Frame(
            ACK_REQUIRED,
            self._numeric_device_id(device_id),
            sequence,
            AUDIO_REQUEST,
            encode_audio_request(capture_id, duration_ms),
        ))
        if self._client is None or not self.state.connected:
            self.state.last_error = "MQTT 未连接，V3 水音采集命令未发布"
            return False, sequence
        published = self._publish_confirmed(f"gateway/{device_id}/down", frame)
        if published:
            with self._audio_commands_lock:
                self._audio_commands[capture_id] = PendingAudioCommand(
                    device_id, capture_id, duration_ms, sequence, time.monotonic()
                )
        return published, sequence

    def publish_v3_vibration_capture(self, device_id: str, *, capture_id: int,
                                     duration_ms: int) -> tuple[bool, int]:
        """Publish a fixed-ODR ADXL345 raw XYZ capture request (V3 0x8006)."""

        sequence = self._next_v3_sequence()
        payload = encode_vibration_request(
            capture_id, duration_ms, sample_rate_hz=100,
            range_g=16, sample_format=1,
        )
        frame = encode_frame(Frame(
            ACK_REQUIRED, self._numeric_device_id(device_id), sequence,
            VIBRATION_REQUEST, payload,
        ))
        if self._client is None or not self.state.connected:
            self.state.last_error = "MQTT 未连接，V3 振动采集命令未发布"
            return False, sequence
        published = self._publish_confirmed(f"gateway/{device_id}/down", frame)
        if published:
            with self._vibration_commands_lock:
                self._vibration_commands[capture_id] = PendingVibrationCommand(
                    device_id, capture_id, duration_ms, sequence, time.monotonic()
                )
                self._vibration_command_states[capture_id] = VibrationCommandState(
                    device_id, capture_id, "REQUESTED", None,
                    "等待设备确认采集命令", time.monotonic(),
                )
                if len(self._vibration_command_states) > 128:
                    oldest = min(
                        self._vibration_command_states.values(),
                        key=lambda item: item.updated_monotonic,
                    )
                    self._vibration_command_states.pop(oldest.capture_id, None)
        return published, sequence

    def publish_v3_run_control(self, device_id: str, *, action: int,
                               target_mask: int, options: int = 0) -> tuple[bool, int]:
        sequence = self._next_v3_sequence()
        frame = encode_frame(Frame(
            ACK_REQUIRED, self._numeric_device_id(device_id), sequence,
            RUN_CONTROL, encode_run_control(action, target_mask, options),
        ))
        return self._publish_confirmed(f"gateway/{device_id}/down", frame), sequence

    def publish_v3_config(self, device_id: str, *, telemetry_period_ms: int,
                          vibration_odr_hz: int, vibration_watermark: int,
                          flags: int, vibration_threshold_mg: int,
                          audio_threshold_pcm: int) -> tuple[bool, int]:
        sequence = self._next_v3_sequence()
        payload = encode_config(
            telemetry_period_ms, vibration_odr_hz, vibration_watermark, flags,
            vibration_threshold_mg, audio_threshold_pcm,
        )
        frame = encode_frame(Frame(
            ACK_REQUIRED, self._numeric_device_id(device_id), sequence, CONFIG, payload,
        ))
        return self._publish_confirmed(f"gateway/{device_id}/down", frame), sequence

    def publish_v3_history_query(self, device_id: str, *, from_timestamp_ms: int,
                                 to_timestamp_ms: int, record_type: int,
                                 flags: int, limit: int,
                                 cursor: int) -> tuple[bool, int]:
        sequence = self._next_v3_sequence()
        payload = encode_history_query(from_timestamp_ms, to_timestamp_ms,
                                       record_type, flags, limit, cursor)
        frame = encode_frame(Frame(
            ACK_REQUIRED, self._numeric_device_id(device_id), sequence,
            HISTORY_QUERY, payload,
        ))
        return self._publish_confirmed(f"gateway/{device_id}/down", frame), sequence

    def get_vibration_command_state(self, device_id: str,
                                    capture_id: int) -> dict[str, Any] | None:
        """Return the latest device ACK state for one raw vibration capture."""

        with self._vibration_commands_lock:
            state = self._vibration_command_states.get(capture_id)
            if state is None or state.device_id != device_id:
                return None
            return {
                "capture_id": state.capture_id,
                "device_id": state.device_id,
                "status": state.status,
                "result_code": state.result_code,
                "error_message": state.error_message,
            }

    def _pump_audio_commands(self) -> None:
        """Retry unacknowledged 0x8009 commands without creating a second capture."""

        if self._client is None or not self.state.connected:
            return
        now = time.monotonic()
        with self._audio_commands_lock:
            pending = list(self._audio_commands.values())
        for command in pending:
            if now - command.sent_monotonic < 2.0:
                continue
            if command.retries >= 3:
                with self._audio_commands_lock:
                    self._audio_commands.pop(command.capture_id, None)
                self.database.update_audio_capture_status(
                    str(command.capture_id), status="FAILED",
                    error_message="设备未确认 V3 采集命令，已停止重试",
                )
                continue
            raw = encode_frame(Frame(
                ACK_REQUIRED | 0x08, self._numeric_device_id(command.device_id),
                command.sequence, AUDIO_REQUEST,
                encode_audio_request(command.capture_id, command.duration_ms),
            ))
            if self._publish_confirmed(f"gateway/{command.device_id}/down", raw):
                command.retries += 1
                command.sent_monotonic = now

    def _pump_vibration_commands(self) -> None:
        """Retry 0x8006 with the original sequence until the device ACKs it."""

        if self._client is None or not self.state.connected:
            return
        now = time.monotonic()
        with self._vibration_commands_lock:
            pending = list(self._vibration_commands.values())
        for command in pending:
            if now - command.sent_monotonic < 2.0:
                continue
            if command.retries >= 3:
                with self._vibration_commands_lock:
                    self._vibration_commands.pop(command.capture_id, None)
                    self._vibration_command_states[command.capture_id] = VibrationCommandState(
                        command.device_id, command.capture_id, "FAILED", 9,
                        "设备未在重试期限内确认采集命令", now,
                    )
                continue
            raw = encode_frame(Frame(
                ACK_REQUIRED | 0x08, self._numeric_device_id(command.device_id),
                command.sequence, VIBRATION_REQUEST,
                encode_vibration_request(
                    command.capture_id, command.duration_ms,
                    sample_rate_hz=100, range_g=16, sample_format=1,
                ),
            ))
            if self._publish_confirmed(f"gateway/{command.device_id}/down", raw):
                command.retries += 1
                command.sent_monotonic = now

    def _publish_v3_ack(self, device_id: str, incoming: Frame, *, object_id: int,
                        packet_seq: int, result_code: int = 0,
                        ack_type: int = 0) -> bool:
        if self._client is None or not self.state.connected:
            return False
        payload = encode_ack(incoming.command, incoming.sequence, ack_type, result_code,
                             object_id, packet_seq)
        frame = encode_frame(Frame(RESPONSE, self._numeric_device_id(device_id),
                                   self._next_v3_sequence(), ACK, payload))
        info = self._client.publish(f"gateway/{device_id}/down", frame, qos=1, retain=False)
        return info.rc == mqtt.MQTT_ERR_SUCCESS

    def _publish_v3_error(self, device_id: str, incoming: Frame,
                          error_code: int) -> bool:
        if self._client is None or not self.state.connected:
            return False
        payload = encode_error(incoming.command, incoming.sequence, error_code)
        frame = encode_frame(Frame(RESPONSE | ERROR, self._numeric_device_id(device_id),
                                   self._next_v3_sequence(), ERROR_FRAME, payload))
        info = self._client.publish(f"gateway/{device_id}/down", frame,
                                    qos=1, retain=False)
        return info.rc == mqtt.MQTT_ERR_SUCCESS

    def _publish_v3_response(self, device_id: str, command: int, payload: bytes) -> bool:
        """Publish a non-ACK V3 response such as 0x8016 offline progress."""

        if self._client is None or not self.state.connected:
            return False
        raw = encode_frame(Frame(RESPONSE, self._numeric_device_id(device_id),
                                 self._next_v3_sequence(), command, payload))
        info = self._client.publish(f"gateway/{device_id}/down", raw, qos=1, retain=False)
        return info.rc == mqtt.MQTT_ERR_SUCCESS

    def _on_connect(self, client: Any, userdata: Any, flags: Any, reason_code: Any, properties: Any) -> None:
        self.state.connected = reason_code == 0
        if not self.state.connected:
            self.state.last_error = f"MQTT connect rejected: {reason_code}"
            return
        self.state.last_error = ""
        self._connected_monotonic = time.monotonic()
        self._last_reconnect_attempt = 0.0
        self._last_probe_monotonic = 0.0
        self.refresh_subscriptions(force=True)

    def _on_disconnect(self, client: Any, userdata: Any, flags: Any, reason_code: Any, properties: Any) -> None:
        self.state.connected = False
        self._disconnected_monotonic = time.monotonic()
        self.state.last_error = f"MQTT disconnected: {reason_code}"

    def _on_message(self, client: Any, userdata: Any, message: Any) -> None:
        message = SimpleNamespace(topic=str(message.topic), payload=bytes(message.payload),
                                  received_clock=clock(), received_at=utc_now())
        if looks_like_v3_frame(message.payload):
            try:
                frame = decode_frame(message.payload)
                if frame.command == AUDIO_END or (self.settings.audio_group_commit and frame.command == AUDIO_CHUNK):
                    self._audio_writer.submit(self._process_message, client, userdata, message)
                    return
            except Exception as exc:
                self.state.last_error = str(exc)
                self._log.exception("Audio writer ingress rejected")
                return
        self.database.history_gate.dispatch(self._process_message, client, userdata, message)

    def _process_message(self, client: Any, userdata: Any, message: Any) -> None:
        try:
            self.state.messages_received += 1
            self.state.last_message_topic = str(message.topic)
            self.state.last_message_monotonic = time.monotonic()
            raw = bytes(message.payload)
            if not raw.strip():
                self.state.ignored_messages += 1
                self._log.warning("Ignoring empty MQTT payload on %s", message.topic)
                return
            topic_parts = message.topic.split("/")
            if len(topic_parts) < 3 or topic_parts[0] != "gateway":
                return
            device_id = topic_parts[1]
            kind = "/".join(topic_parts[2:])

            # OTA 二进制帧必须先于 JSON 解析分流：固件块里出现 0x00/非 UTF-8 字节是
            # 常态，先 decode("utf-8") 会抛异常并把合法的 OTA 帧判成坏消息。
            if looks_like_frame(raw):
                if self._ota_uplink is not None and self._ota_uplink(device_id, raw):
                    return
                # 没有编排器、或不是本模块要处理的帧：静默丢弃，绝不回包。
                return

            if looks_like_v3_frame(raw):
                event = self._handle_v3_frame(device_id, raw,
                    received_clock=getattr(message, "received_clock", None),
                    received_at=getattr(message, "received_at", None))
                if event and self._loop is not None:
                    asyncio.run_coroutine_threadsafe(self.broadcaster(event), self._loop)
                return

            payload = json.loads(raw.decode("utf-8"))
            event = self._handle_payload(device_id, kind, payload)
            if event and self._loop is not None:
                asyncio.run_coroutine_threadsafe(self.broadcaster(event), self._loop)
        except Exception as exc:  # noqa: BLE001 - MQTT callback must not crash network loop
            self.state.last_error = str(exc)
            self._log.exception("MQTT message handling failed")
            try:
                failed_frame = decode_frame(bytes(message.payload))
                if failed_frame.command in {AUDIO_CHUNK, AUDIO_END}:
                    capture_id = str(int.from_bytes(failed_frame.payload[:4], 'big'))
                    self._audio_metrics.finish((message.topic.split('/')[1], capture_id), 'FAILED')
                    if isinstance(exc, AudioChunkError) and 'conflicting' in str(exc):
                        self._publish_v3_error(message.topic.split('/')[1], failed_frame, 3)
            except Exception:
                pass

    def _handle_v3_frame(self, device_id: str, raw: bytes, *, received_clock=None, received_at=None) -> dict[str, Any] | None:
        """Validate and persist one V3 uplink before acknowledging it."""

        received_at = received_at or utc_now()
        received_clock = clock() if received_clock is None else received_clock
        frame = decode_frame(raw)
        if frame.device_id != self._numeric_device_id(device_id):
            raise V3ProtocolError("topic/header device id mismatch")
        from .storage import cleared_receipt_ack
        receipt = cleared_receipt_ack(self.database, device_id, frame)
        if receipt is not None:
            if frame.flags & ACK_REQUIRED or frame.command in {AUDIO_CHUNK, AUDIO_END, VIBRATION_CHUNK, VIBRATION_END}:
                self._publish_v3_ack(device_id, frame, **receipt, result_code=1)
            return None
        if frame.command == REGISTER:
            registration = decode_register(frame.payload)
            self.leak_trial.register(device_id, registration['boot_id'])
            self.database.save_diagnostics(device_id, {
                "boot_id": registration["boot_id"], "reset_reason": registration["reset_reason"],
            }, registration=True)
            packed = int(registration["firmware_version"])
            firmware = f"{(packed >> 24) & 0xFF}.{(packed >> 16) & 0xFF}.{(packed >> 8) & 0xFF}.{packed & 0xFF}"
            row = self.database.upsert_device(device_id, firmware_version=firmware,
                                              online=True, wifi_online=True)
            if self._device_version_handler is not None:
                self._device_version_handler(device_id, firmware)
            if frame.flags & ACK_REQUIRED:
                self._publish_v3_ack(device_id, frame, object_id=frame.device_id,
                                     packet_seq=0, ack_type=0)
            return {"type": "status", "device_id": device_id, "payload": row}
        if frame.command == HEARTBEAT:
            heartbeat = decode_heartbeat(frame.payload)
            diagnostics = None
            if "diagnostics_schema" in heartbeat:
                diagnostics = self.database.save_diagnostics(device_id, heartbeat)
            row = self.database.upsert_device(
                device_id, online=True, wifi_online=bool(heartbeat["wifi_online"]),
                uptime_ms=int(heartbeat["uptime_ms"]),
            )
            return {"type": "status", "device_id": device_id, "payload": row,
                    "diagnostics": diagnostics}
        if frame.command == SIGNAL_SUMMARY:
            values = decode_signal_summary(frame.payload, received_at)
            if values['signal_schema'] == 1:
                values['leak_trial'] = self.leak_trial.observe(device_id, values['signal_features']['fusion'])
            return {"type": "audio_spectrum", "device_id": device_id,
                    "payload": {"device_id": device_id, "server_ts": received_at, **values}}
        if frame.command == TELEMETRY:
            values = decode_telemetry(frame.payload)
            payload = {
                "device_id": device_id,
                "seq": frame.sequence,
                "uptime_ms": values["timestamp_ms"],
                "temperature_c": values["temperature_centi_c"] / 100.0,
                "humidity_pct": values["humidity_centi_pct"] / 100.0,
                "cpu_load_pct": values["cpu_centi_pct"] / 100.0,
                "vibration_x_mg": values["vibration_x_mg"],
                "vibration_y_mg": values["vibration_y_mg"],
                "vibration_z_mg": values["vibration_z_mg"],
                # noise_raw 是旧版网页沿用的“振动合成 RMS（mg）”字段。
                # V3 帧已经携带同义的 vibration_total_mg，入库时保留兼容映射。
                "noise_raw": values["vibration_total_mg"],
                "audio_rms_pcm": values["audio_rms_pcm"],
                "audio_peak_pcm": values["audio_peak_pcm"],
                "audio_samples": values["audio_samples"],
                "mock": False,
            }
            self._normalize_audio_fields(payload)
            row = self.database.insert_telemetry(payload, mock=False)
            return {"type": "telemetry", "device_id": device_id, "payload": row}
        if frame.command == AUDIO_CHUNK:
            chunk = decode_audio_chunk(frame.payload)
            capture_id = str(chunk["capture_id"])
            capture = self.database.get_audio_capture(capture_id)
            if capture is None:
                if chunk['total_packets'] > 1 and chunk['packet_seq'] == chunk['total_packets'] - 1:
                    raise V3ProtocolError('audio session unknown; replay a non-final chunk before the tail')
                # 设备可能在 PC 后台重启后继续发送 W25Q128 中尚未确认的录音，
                # 或 AUDIO_CHUNK 因 MQTT 调度先于 ALARM 到达。首包携带的格式和
                # 总包数足以重建接收会话，不能因内存态会话丢失而拒绝可靠补传。
                sample_rate_hz = int(chunk["sample_rate_hz"])
                estimated_samples = int(chunk["total_packets"]) * int(chunk["sample_count"])
                duration_sec = max(1, round(estimated_samples / sample_rate_hz))
                capture = self.database.create_audio_capture(
                    capture_id=capture_id,
                    device_id=device_id,
                    duration_sec=duration_sec,
                    sample_rate_hz=sample_rate_hz,
                    sample_format="PCM_S16_BE",
                    channels=1,
                    mqtt_published=True,
                )
                self._log.warning(
                    "recovered audio capture session from chunk: device=%s capture=%s",
                    device_id, capture_id,
                )
            if capture.get("device_id") != device_id:
                raise V3ProtocolError("audio capture belongs to another device")
            if chunk["sample_format"] != PCM_S16_BE or chunk["channels"] != 1:
                raise V3ProtocolError("unsupported PCM format")
            packet_seq = int(chunk["packet_seq"])
            pcm_chunk = bytes(chunk["pcm_be"])
            if capture.get('status') == 'READY':
                verify_ready_pcm_chunk(capture, packet_seq, int(chunk['total_packets']), pcm_chunk)
                self._publish_v3_ack(device_id, frame, object_id=int(capture_id),
                                     packet_seq=packet_seq, ack_type=1, result_code=1)
                return {"type": "audio", "device_id": device_id, "payload": audio_progress(self.settings, capture)}
            if self.settings.audio_group_commit:
                group = self._audio_writer.capture(device_id, capture_id, int(chunk["total_packets"]),
                    int(capture["duration_sec"]) * int(capture["sample_rate_hz"]) * 2, packet_seq, pcm_chunk)
                def committed(persisted):
                    row = capture
                    if capture.get("status") != "READY":
                        row = self.database.update_audio_capture_status(capture_id, status="UPLOADING",
                            packet_timing=(packet_seq, int(chunk["total_packets"]), received_at),
                            error_message=f"已可靠接收分包 {packet_seq + 1}/{chunk['total_packets']}")
                    ok = self._publish_v3_ack(device_id, frame, object_id=int(capture_id),
                                             packet_seq=packet_seq, ack_type=1)
                    if ok:
                        self._audio_metrics.packet((device_id, capture_id), received_clock, persisted, clock(), packet_seq)
                    if row and self._loop is not None:
                        asyncio.run_coroutine_threadsafe(self.broadcaster(
                            {"type": "audio", "device_id": device_id,
                             "payload": audio_progress(self.settings, row, durable=group.durable)}), self._loop)
                group.stage(packet_seq, pcm_chunk, committed)
                return None

            geometry_reset = (packet_seq == 0 and capture.get("status") != "READY" and
                              reset_pcm_chunks_for_new_geometry(self.settings, capture_id, pcm_chunk))
            if geometry_reset:
                self._log.warning(
                    "restarted incomplete audio upload after chunk geometry change: "
                    "device=%s capture=%s total_packets=%s chunk_bytes=%s",
                    device_id, capture_id, chunk["total_packets"], len(pcm_chunk),
                )
            save_pcm_chunk(self.settings, capture_id, packet_seq, pcm_chunk)
            persisted = clock()
            row = self.database.update_audio_capture_status(
                capture_id, status="UPLOADING",
                packet_timing=(packet_seq, int(chunk["total_packets"]), received_at),
                reset_packet_timing=geometry_reset,
                error_message=f"已可靠接收分包 {packet_seq + 1}/{chunk['total_packets']}",
            )
            if self._publish_v3_ack(device_id, frame, object_id=int(capture_id),
                                    packet_seq=packet_seq, ack_type=1):
                self._audio_metrics.packet((device_id, capture_id), received_clock, persisted, clock(), packet_seq)
            return {"type": "audio", "device_id": device_id, "payload": audio_progress(self.settings, row or capture)}
        if frame.command == AUDIO_END:
            end_started = clock()
            end = decode_audio_end(frame.payload)
            capture_id = str(end["capture_id"])
            capture = self.database.get_audio_capture(capture_id)
            if capture is None:
                duration_sec = max(1, round(int(end["total_samples"]) / 16000))
                capture = self.database.create_audio_capture(
                    capture_id=capture_id,
                    device_id=device_id,
                    duration_sec=duration_sec,
                    sample_rate_hz=16000,
                    sample_format="PCM_S16_BE",
                    channels=1,
                    mqtt_published=True,
                )
            if capture.get("device_id") != device_id:
                raise V3ProtocolError("audio capture belongs to another device")
            expected = int(capture["duration_sec"]) * 16000 * 2
            if end["pcm_bytes"] != expected or end["total_samples"] * 2 != expected:
                raise V3ProtocolError("audio end metadata mismatch")
            # The device retransmits AUDIO_END when our previous ACK was lost. A READY
            # capture is already durably complete, so acknowledge it idempotently instead
            # of requiring chunk files that were intentionally removed after WAV commit.
            if capture.get("status") == "READY" and capture.get("wav_path"):
                self._publish_v3_ack(device_id, frame, object_id=int(capture_id),
                                     packet_seq=int(end["total_packets"]), result_code=1,
                                     ack_type=0)
                return {"type": "audio", "device_id": device_id, "payload": audio_progress(self.settings, capture)}
            if self.settings.audio_group_commit:
                group = self._audio_writer.captures.get((device_id, capture_id))
                if group is None:
                    directory = self.settings.audio_dir / f"{device_id}_{capture_id}_group"
                    metadata = directory / "received.json"
                    if metadata.exists():
                        obj = json.loads(metadata.read_text(encoding="utf-8"))
                        from .audio_group_commit import GroupCapture
                        group = GroupCapture(directory, obj['total'], obj['size'], obj['stride'])
                        self._audio_writer.captures[(device_id, capture_id)] = group
                if group is not None:
                    if group.total != int(end["total_packets"]) or group.size != expected:
                        raise V3ProtocolError("audio end group geometry mismatch")
                    missing_seq = group.export(self.settings.audio_dir / f"{capture_id}_chunks")
                else:
                    missing_seq = 0
            else:
                missing_seq = first_missing_pcm_chunk(self.settings, capture_id, int(end["total_packets"]))
            if missing_seq is not None:
                self._publish_v3_ack(device_id, frame, object_id=int(capture_id),
                                     packet_seq=missing_seq, result_code=5, ack_type=0)
                return None
            checked = clock()
            result = assemble_wav_if_complete(
                self.settings, capture_id=capture_id,
                total_chunks=int(end["total_packets"]), sample_rate_hz=16000,
                channels=1, sample_format="PCM_S16_BE", expected_pcm_bytes=expected,
                expected_pcm_crc32=int(end["pcm_crc32"]),
            )
            if result is None:
                raise V3ProtocolError("audio end received before all chunks")
            wav_path, pcm_bytes = result
            assembled = clock()
            row = self.database.update_audio_capture_status(
                capture_id, status="READY", wav_path=wav_path, pcm_bytes=pcm_bytes,
                error_message="V3 分包校验完成，WAV 已生成",
            )
            committed = clock()
            self._publish_v3_ack(device_id, frame, object_id=int(capture_id),
                                 packet_seq=int(end["total_packets"]), ack_type=0)
            self._audio_metrics.end((device_id, capture_id), received_clock, end_started,
                                    checked, assembled, committed, clock())
            self._audio_metrics.finish((device_id, capture_id), "READY")
            group = self._audio_writer.captures.pop((device_id, capture_id), None)
            if group is not None:
                group.close()
            return {"type": "audio", "device_id": device_id, "payload": audio_progress(self.settings, row or capture)}
        if frame.command == VIBRATION_CHUNK:
            chunk = decode_vibration_chunk(frame.payload)
            capture_id = int(chunk["capture_id"])
            packet_seq = int(chunk["packet_seq"])
            row, inserted = self.database.insert_v3_record(
                device_id=device_id, command=VIBRATION_CHUNK,
                object_id=capture_id, packet_seq=packet_seq,
                record_type=1, flags=int(chunk["flags"]),
                payload=bytes(chunk["xyz_be"]),
                metadata={"sample_count": int(chunk["sample_count"]),
                          "total_packets": int(chunk["total_packets"])},
            )
            expected_metadata = {
                "sample_count": int(chunk["sample_count"]),
                "total_packets": int(chunk["total_packets"]),
            }
            if (not inserted and
                    (bytes(row["payload"]) != bytes(chunk["xyz_be"]) or
                     int(row["flags"]) != int(chunk["flags"]) or
                     row["metadata"] != expected_metadata)):
                raise V3ProtocolError("conflicting duplicate vibration chunk")
            self._publish_v3_ack(device_id, frame, object_id=capture_id,
                                 packet_seq=packet_seq, ack_type=1,
                                 result_code=0 if inserted else 1)
            return {"type": "vibration", "device_id": device_id,
                    "payload": {"capture_id": capture_id, "packet_seq": packet_seq}}
        if frame.command == VIBRATION_END:
            end = decode_vibration_end(frame.payload)
            capture_id = int(end["capture_id"])
            chunks = self.database.list_v3_object_records(device_id, VIBRATION_CHUNK, capture_id)
            if len(chunks) != int(end["total_packets"]):
                raise V3ProtocolError("vibration end received before all chunks")
            expected_sequences = list(range(int(end["total_packets"])))
            actual_sequences = [int(row["packet_seq"]) for row in chunks]
            if actual_sequences != expected_sequences:
                raise V3ProtocolError("vibration packet sequence has gaps")
            if any(int(row["metadata"].get("total_packets", -1)) != int(end["total_packets"])
                   for row in chunks):
                raise V3ProtocolError("vibration total packet count conflicts")
            raw = b"".join(bytes(row["payload"]) for row in chunks)
            if len(raw) != int(end["data_bytes"]) or len(raw) != int(end["total_samples"]) * 6:
                raise V3ProtocolError("vibration end metadata mismatch")
            if (zlib.crc32(raw) & 0xFFFFFFFF) != int(end["data_crc32"]):
                raise V3ProtocolError("vibration CRC32 mismatch")
            row, inserted = self.database.insert_v3_record(
                device_id=device_id, command=VIBRATION_END,
                object_id=capture_id, record_type=1,
                metadata=end,
            )
            if not inserted and row["metadata"] != end:
                raise V3ProtocolError("conflicting duplicate vibration end")
            self._publish_v3_ack(device_id, frame, object_id=capture_id,
                                 packet_seq=int(end["total_packets"]), ack_type=0,
                                 result_code=0 if inserted else 1)
            return {"type": "vibration", "device_id": device_id,
                    "payload": {**end, "status": "READY"}}
        if frame.command == HISTORY_DATA:
            record = decode_history_data(frame.payload)
            record_id = int(record["record_id"])
            row, inserted = self.database.insert_v3_record(
                device_id=device_id, command=HISTORY_DATA, object_id=record_id,
                record_type=int(record["record_type"]),
                device_timestamp_ms=int(record["timestamp_ms"]),
                flags=int(record["flags"]), payload=bytes(record["data"]),
            )
            if not inserted and (bytes(row["payload"]) != bytes(record["data"]) or
                                 row["record_type"] != record["record_type"] or
                                 row["flags"] != record["flags"] or
                                 row["device_timestamp_ms"] != record["timestamp_ms"]):
                raise V3ProtocolError("conflicting duplicate history record")
            self._publish_v3_ack(device_id, frame, object_id=record_id,
                                 packet_seq=0, ack_type=2,
                                 result_code=0 if inserted else 1)
            return {"type": "fault_log" if record["record_type"] == 5 else "history", "device_id": device_id,
                    "payload": {"record_id": record_id, "record_type": record["record_type"]}}
        if frame.command == ALARM:
            alarm = decode_alarm(frame.payload)
            alarm_id = int(alarm["alarm_id"])
            _, inserted = self.database.insert_v3_record(
                device_id=device_id, command=ALARM, object_id=alarm_id,
                record_type=3, device_timestamp_ms=int(alarm["timestamp_ms"]),
                metadata=alarm,
            )
            # 水音越阈时 MCU 使用 alarm_id 作为自动录音 capture_id。先建立接收会话，
            # 后续 0x800A/0x800B PCM 分包即可沿用手动录音的可靠上传与 WAV 生成链路。
            if (inserted and int(alarm["alarm_type"]) == 2 and int(alarm["state"]) == 1):
                capture_id = str(alarm_id)
                if self.database.get_audio_capture(capture_id) is None:
                    self.database.create_audio_capture(
                        capture_id=capture_id,
                        device_id=device_id,
                        duration_sec=10,
                        sample_rate_hz=16000,
                        sample_format="PCM_S16_BE",
                        channels=1,
                        mqtt_published=True,
                    )
                self.database.update_audio_capture_status(
                    capture_id,
                    status="CAPTURING",
                    error_message="-40 dBFS 水音阈值触发，设备自动采集 10 秒",
                )
            elif int(alarm["alarm_type"]) == 2 and int(alarm["state"]) == 0:
                # 告警恢复和采集失败都沿用触发时的 alarm_id/capture_id。
                # READY 说明完整 WAV 已提交，此时恢复帧不能把成功记录改成失败；
                # 其余状态若仍未收到 PCM，则结束无限“等待 PCM”。
                capture_id = str(alarm_id)
                capture = self.database.get_audio_capture(capture_id)
                if capture is not None and capture.get("status") != "READY":
                    self.database.update_audio_capture_status(
                        capture_id,
                        status="FAILED",
                        error_message="设备结束本次自动采集，未生成完整 PCM",
                    )
            if frame.flags & ACK_REQUIRED:
                self._publish_v3_ack(device_id, frame, object_id=alarm_id,
                                     packet_seq=0, ack_type=0,
                                     result_code=0 if inserted else 1)
            return {"type": "alarm", "device_id": device_id, "payload": alarm}
        if frame.command == CAN_DATA:
            can = decode_can_data(frame.payload)
            object_id = frame.sequence
            _, inserted = self.database.insert_v3_record(
                device_id=device_id, command=CAN_DATA, object_id=object_id,
                record_type=4, device_timestamp_ms=int(can["timestamp_ms"]),
                flags=int(can["flags"]), payload=bytes(can["data"]),
                metadata={"can_id": int(can["can_id"])},
            )
            if frame.flags & ACK_REQUIRED:
                self._publish_v3_ack(device_id, frame, object_id=object_id,
                                     packet_seq=0, ack_type=0,
                                     result_code=0 if inserted else 1)
            return {"type": "can", "device_id": device_id,
                    "payload": {"can_id": can["can_id"], "data_length": len(can["data"])}}
        if frame.command == OFFLINE_PROGRESS:
            query = decode_offline_query(frame.payload)
            record_type = int(query["record_type"])
            first = int(query["first_record_id"])
            count = int(query["record_count"])
            confirmed, missing = self.database.get_v3_offline_progress(
                device_id, record_type, first, count,
            )
            response = encode_offline_complete(record_type, 0, confirmed,
                                               max(first, confirmed + 1), missing)
            self._publish_v3_response(device_id, OFFLINE_COMPLETE, response)
            return {"type": "offline", "device_id": device_id,
                    "payload": {"record_type": record_type,
                                "confirmed_record_id": confirmed,
                                "missing_count": missing}}
        if frame.command == ACK:
            ack = decode_ack(frame.payload)
            if ack["original_command"] == SIGNAL_CALIBRATION:
                with self._calibration_lock:
                    pending = self._calibration_pending.get(device_id)
                    if (pending is not None and ack["original_sequence"] == pending[0]
                            and ack["object_id"] == pending[1] and ack["ack_type"] == 0
                            and ack["packet_seq"] == 0 and device_id not in self._calibration_results):
                        self._calibration_results[device_id] = ack["result_code"]
                        pending[2].set()
                return None
            if ack["ack_type"] == 3:
                pending = self._ota_v3_pending.pop(int(ack["original_sequence"]), None)
                if pending is not None and self._ota_uplink is not None:
                    ota, manifest = pending
                    next_seq = int(ack["packet_seq"])
                    if manifest is not None:
                        committed = min(next_seq * int(manifest.chunk_size),
                                        int(manifest.firmware_size))
                    else:
                        committed = int(ota.offset)
                    result_map = {
                        0: int(OtaResult.OK),
                        1: int(OtaResult.DUPLICATE),
                        2: int(OtaResult.NACK_BUSY),
                        3: int(OtaResult.NACK_RANGE),
                        4: int(OtaResult.NACK_FLASH),
                        5: int(OtaResult.NACK_SEQUENCE),
                        6: int(OtaResult.NACK_CRC),
                        8: int(OtaResult.NACK_STATE),
                    }
                    result = result_map.get(int(ack["result_code"]), int(OtaResult.NACK_BAD_FRAME))
                    ota_ack = OtaAck(
                        transfer_id=int(ota.transfer_id),
                        acked_seq=int(ota.seq),
                        next_expected_seq=next_seq,
                        committed_offset=committed,
                        result_code=result,
                    )
                    raw_ack = encode_ota_frame(
                        OtaCmd.ACK, int(ota.transfer_id), int(ota.seq), committed,
                        encode_ota_ack(ota_ack),
                    )
                    self._ota_uplink(device_id, raw_ack)
                return None
            if ack["original_command"] == VIBRATION_REQUEST:
                result_code = int(ack["result_code"])
                accepted = result_code <= 1
                with self._vibration_commands_lock:
                    self._vibration_commands.pop(int(ack["object_id"]), None)
                    self._vibration_command_states[int(ack["object_id"])] = VibrationCommandState(
                        device_id, int(ack["object_id"]),
                        "CAPTURING" if accepted else "FAILED", result_code,
                        ("设备已确认采集命令" if accepted
                         else f"设备拒绝采集命令，结果码 {result_code}"),
                        time.monotonic(),
                    )
                return {
                    "type": "vibration_capture",
                    "device_id": device_id,
                    "payload": {
                        "capture_id": int(ack["object_id"]),
                        "accepted": accepted,
                        "result_code": result_code,
                    },
                }
            if ack["original_command"] == AUDIO_REQUEST:
                capture_id = str(ack["object_id"])
                with self._audio_commands_lock:
                    self._audio_commands.pop(int(ack["object_id"]), None)
                capture = self.database.get_audio_capture(capture_id)
                if capture is not None:
                    status = "CAPTURING" if ack["result_code"] <= 1 else "FAILED"
                    row = self.database.update_audio_capture_status(
                        capture_id, status=status,
                        error_message=("设备已确认采集命令" if status == "CAPTURING"
                                       else f"设备拒绝采集命令，结果码 {ack['result_code']}"),
                    )
                    return {"type": "audio", "device_id": device_id, "payload": audio_progress(self.settings, row or capture)}
            return None
        if frame.command == ERROR_FRAME:
            self._log.warning("Device %s reported V3 error", device_id)
            return None
        self._publish_v3_error(device_id, frame, error_code=7)
        self._log.warning("Unsupported V3 uplink command from %s: 0x%04X",
                          device_id, frame.command)
        return None

    def refresh_subscriptions(self, *, force: bool = False) -> bool:
        """幂等刷新后台订阅，修复 broker 重连后连接在但订阅丢失的情况。"""

        if self._client is None or not self.state.connected:
            return False
        now = time.monotonic()
        if not force and (now - self._last_subscription_refresh) < 15.0:
            return True

        for topic, qos in self._SUBSCRIPTIONS:
            result, _mid = self._client.subscribe(topic, qos=qos)
            if result != mqtt.MQTT_ERR_SUCCESS:
                self.state.last_error = f"MQTT subscribe failed: topic={topic} rc={result}"
                return False
        self._last_subscription_refresh = now
        self.state.subscription_refreshes += 1
        return True

    def _handle_payload(self, device_id: str, kind: str, payload: dict[str, Any]) -> dict[str, Any] | None:
        payload.setdefault("device_id", device_id)
        mock = bool(payload.get("mock", False))
        if kind == "telemetry":
            self._normalize_audio_fields(payload)
            row = self.database.insert_telemetry(payload, mock=mock)
            spectrum = validated_spectrum(payload.get("audio_spectrum"))
            if spectrum is not None:
                row["audio_spectrum"] = spectrum
            return {"type": "telemetry", "device_id": device_id, "payload": row}
        if kind == "status":
            row = self.database.upsert_device(
                device_id,
                firmware_version=str(payload.get("fw_version", payload.get("firmware_version", ""))),
                online=bool(payload.get("online", True)),
                rssi=payload.get("rssi"),
                uptime_ms=int(payload.get("uptime_ms", 0) or 0),
                mock=mock,
                wifi_online=payload.get("wifi_online"),
                wifi_ssid=str(payload.get("wifi_ssid", "")),
            )
            return {"type": "status", "device_id": device_id, "payload": row}
        if kind in {"ota/progress", "ota/result"}:
            request_id = str(payload.get("request_id", ""))
            if not request_id:
                return None
            phase = str(payload.get("phase", "SUCCESS" if kind == "ota/result" else "UNKNOWN"))
            row = self.database.update_ota_job(request_id, phase, payload)
            return {"type": "ota", "device_id": device_id, "payload": row or payload}
        if kind == "audio/result":
            capture_id = str(payload.get("capture_id", ""))
            if not capture_id:
                return None
            status = str(payload.get("status", "READY"))
            row = self.database.update_audio_capture_status(
                capture_id,
                status=status,
                pcm_bytes=int(payload.get("pcm_bytes", -1)) if payload.get("pcm_bytes") is not None else None,
                error_message=str(payload.get("message", "")),
            )
            return {"type": "audio", "device_id": device_id, "payload": row or payload}
        if kind == "audio/chunk":
            return self._handle_audio_chunk(device_id, payload)
        if kind == "log":
            return {"type": "log", "device_id": device_id, "payload": payload}
        return None

    def _handle_audio_chunk(self, device_id: str, payload: dict[str, Any]) -> dict[str, Any] | None:
        """接收水音 PCM 分包，并在分包齐全后生成 WAV。

        这是 Web 可播放音频文件的唯一生成路径。RMS/dBFS 只能作为趋势数据，不能
        还原波形，因此不会在这里被用于合成声音。
        """

        capture_id = str(payload.get("capture_id", ""))
        if not capture_id:
            return None

        capture = self.database.get_audio_capture(capture_id)
        if capture is None:
            return None
        if capture.get("device_id") != device_id:
            self.database.update_audio_capture_status(
                capture_id,
                status="FAILED",
                error_message="audio chunk device_id mismatch",
            )
            return {"type": "audio", "device_id": device_id, "payload": self.database.get_audio_capture(capture_id)}

        try:
            seq = int(payload.get("seq", -1))
            total_chunks = int(payload.get("total_chunks", payload.get("total", 0)) or 0)
            sample_rate_hz = int(payload.get("sample_rate_hz", capture.get("sample_rate_hz", 16000)) or 16000)
            channels = int(payload.get("channels", capture.get("channels", 1)) or 1)
            sample_format = str(payload.get("sample_format", capture.get("sample_format", "PCM_S16_BE")))
            data = decode_pcm_chunk_b64(payload)
            save_pcm_chunk(self.settings, capture_id, seq, data)
            row = self.database.update_audio_capture_status(
                capture_id,
                status="RECORDING",
                error_message=f"已接收 PCM 分包 {seq + 1}/{total_chunks if total_chunks > 0 else '?'}",
            )
            if bool(payload.get("final", False)) and total_chunks <= 0:
                total_chunks = seq + 1
            if total_chunks > 0:
                result = assemble_wav_if_complete(
                    self.settings,
                    capture_id=capture_id,
                    total_chunks=total_chunks,
                    sample_rate_hz=sample_rate_hz,
                    channels=channels,
                    sample_format=sample_format,
                    expected_pcm_bytes=(
                        int(capture.get("duration_sec", 0)) * sample_rate_hz * channels * 2
                    ),
                )
                if result is not None:
                    wav_path, pcm_bytes = result
                    row = self.database.update_audio_capture_status(
                        capture_id,
                        status="READY",
                        wav_path=wav_path,
                        pcm_bytes=pcm_bytes,
                        error_message="WAV 音频文件已生成",
                    )
            return {"type": "audio", "device_id": device_id, "payload": audio_progress(self.settings, row or capture)}
        except (AudioChunkError, ValueError) as exc:
            row = self.database.update_audio_capture_status(
                capture_id,
                status="FAILED",
                error_message=str(exc),
            )
            return {"type": "audio", "device_id": device_id, "payload": audio_progress(self.settings, row or capture)}

    @staticmethod
    def _normalize_audio_fields(payload: dict[str, Any]) -> None:
        """兼容 MCU MQTT 水音字段，并统一换算成数据库使用的 dBFS。

        STM32 侧为了降低周期任务开销，优先上传 `audio_rms_pcm` 原始 PCM16 RMS。
        PC 端在入库前换算为 `audio_rms_dbfs`；如果将来设备已经直接上传
        `audio_rms_dbfs`，这里会保留设备值。
        """

        if payload.get("audio_rms_dbfs") is not None:
            return

        raw_rms = payload.get("audio_rms_pcm", payload.get("AUD_RMS"))
        if raw_rms is None:
            return

        try:
            pcm_rms = max(0.0, float(raw_rms))
        except (TypeError, ValueError):
            return

        normalized_rms = pcm_rms / 32768.0
        payload["audio_rms_dbfs"] = round(20.0 * math.log10(max(normalized_rms, 1.0e-9)), 2)
