from __future__ import annotations

import asyncio
import hashlib
import hmac
import math
import mimetypes
import re
import struct
import uuid
from datetime import datetime, timedelta, timezone
from pathlib import Path
from typing import Any

from fastapi import FastAPI, File, Form, HTTPException, Query, Request, UploadFile, WebSocket, WebSocketDisconnect
from fastapi.middleware.cors import CORSMiddleware
from fastapi.responses import FileResponse, RedirectResponse, Response

from .audio_wav import (
    AudioChunkError, assemble_wav_if_complete, decode_pcm_chunk_b64,
    read_wav_envelope, save_pcm_chunk,
)
from .audio_progress import audio_progress
from .config import settings
from .database import Database
from .mqtt_service import MqttService
from .ota_coordinator import OtaCoordinator
from .ota_protocol import ImageVersion, MAX_CHUNK_SIZE, MIN_CHUNK_SIZE
from .ota_session import PHASE_LABELS as OTA_LOCAL_PHASE_LABELS
from .storage import HistoryStorage, StorageConflict
from .v3_protocol import (
    ALARM, RUN_RESET, RUN_START, RUN_STOP, TARGET_ALL, TARGET_AUDIO, TARGET_NETWORK,
    TARGET_SENSOR, VIBRATION_CHUNK, VIBRATION_END,
)

app = FastAPI(title="STM32F407 工业环境监测网关 PC 管理平台", version="1.6.1")
app.add_middleware(
    CORSMiddleware,
    allow_origins=settings.cors_origins,
    allow_credentials=False,
    allow_methods=["*"],
    allow_headers=["*"],
)

db = Database(settings.database_path)
ws_clients: set[WebSocket] = set()
mqtt_service = MqttService(settings, db, lambda event: broadcast(event))


def _active_vibration_transfer() -> bool:
    with mqtt_service._vibration_commands_lock:
        states = list(mqtt_service._vibration_command_states.values())
        if mqtt_service._vibration_commands:
            return True
    for state in states:
        if state.status in {'REQUESTED', 'CAPTURING'}:
            with db.connect() as conn:
                if not conn.execute('''SELECT 1 FROM v3_records WHERE device_id=? AND command=? AND object_id=?
                    UNION ALL SELECT 1 FROM cleared_transfer_receipts WHERE device_id=? AND command=? AND object_id=?''',
                                    (state.device_id, VIBRATION_END, state.capture_id,
                                     state.device_id, VIBRATION_END, str(state.capture_id))).fetchone():
                    return True
    return False


history_storage = HistoryStorage(settings, db, _active_vibration_transfer)
_history_request_lock = asyncio.Lock()
_history_active_requests = 0


@app.middleware('http')
async def history_admission(request: Request, call_next):
    global _history_active_requests
    if request.url.path.startswith('/api/storage/'):
        return await call_next(request)
    while history_storage.db.history_gate.maintenance.is_set():
        await asyncio.sleep(0.02)
    _history_active_requests += 1
    try:
        return await call_next(request)
    finally:
        _history_active_requests -= 1


@app.get('/api/storage/stats')
def history_storage_stats():
    if history_storage.db.history_gate.maintenance.is_set():
        raise HTTPException(409, '正在清理历史数据')
    try:
        return history_storage.stats()
    except Exception as exc:
        raise HTTPException(503, f'无法统计历史存储: {exc}') from exc


@app.post('/api/storage/clear-history')
async def clear_server_history(request: Request, body: dict[str, Any]):
    token = settings.history_admin_token
    if len(token) < 6:
        raise HTTPException(503, '管理员密码未配置或不足 6 个字符')
    supplied = request.headers.get('Authorization', '')
    if not hmac.compare_digest(supplied.encode(), f'Bearer {token}'.encode()):
        raise HTTPException(401, '管理员密钥错误')
    origin = request.headers.get('origin')
    if origin and origin not in settings.cors_origins and origin != settings.http_base_url:
        raise HTTPException(403, '请求来源不受信任')
    if body != {'confirm': 'CLEAR_SERVER_HISTORY'}:
        raise HTTPException(400, '必须明确确认永久清空服务器历史数据')
    if _history_request_lock.locked():
        raise HTTPException(409, '已有历史清理任务正在执行')
    async with _history_request_lock:
        history_storage.db.history_gate.maintenance.set()
        try:
            while _history_active_requests:
                await asyncio.sleep(0.02)
            task = asyncio.create_task(asyncio.to_thread(history_storage.clear))
            try:
                result = await asyncio.shield(task)
            except asyncio.CancelledError:
                await task
                raise
            if result['committed']:
                await broadcast({'type': 'history_cleared', 'device_id': '', 'payload': result})
            if result['status'] != 'success':
                from fastapi.responses import JSONResponse
                return JSONResponse(status_code=500, content=result)
            return result
        except StorageConflict as exc:
            raise HTTPException(409, str(exc)) from exc
        finally:
            history_storage.db.history_gate.maintenance.clear()

#: 后端事件循环引用，供 MQTT 网络线程把事件安全地投递回 asyncio 侧。
_event_loop: asyncio.AbstractEventLoop | None = None

#: OTA 超时泵任务句柄；关闭时取消，避免退出阶段还在朝设备发包。
_ota_pump_task: asyncio.Task | None = None

#: MQTT 订阅自愈任务。Broker 重启后 TCP 可能已恢复，但旧订阅未必仍在。
_mqtt_watchdog_task: asyncio.Task | None = None


def _load_firmware_blob(path: str) -> bytes:
    """读取固件文件。

    加一道显式上限：固件来自 Web 上传，若 someday 有人替换成符号链接或超大文件，
    我们不希望在 MQTT 网络线程里一次性读进几十兆内存。
    """

    firmware_path = Path(path)
    size = firmware_path.stat().st_size
    if size > settings.max_firmware_bytes:
        raise ValueError(f"固件 {size} 字节超过上限 {settings.max_firmware_bytes}")
    return firmware_path.read_bytes()


def _ota_event_sink(event: dict[str, Any]) -> None:
    """把 OTA 作业事件推给实时页面。

    编排器跑在 MQTT 网络线程（同步），WebSocket 广播是协程，因此必须经由
    `run_coroutine_threadsafe` 回到事件循环；直接 await 会跨线程用错循环。
    """

    if _event_loop is None or _event_loop.is_closed():
        return
    asyncio.run_coroutine_threadsafe(broadcast(event), _event_loop)


ota_coordinator = OtaCoordinator(
    database=db,
    publisher=mqtt_service.publish_ota_down,
    firmware_loader=_load_firmware_blob,
    device_model=settings.ota_device_model,
    timeout_sec=settings.ota_timeout_sec,
    max_retries=settings.ota_max_retries,
    event_sink=_ota_event_sink,
)
mqtt_service.set_ota_uplink(ota_coordinator.on_uplink)
mqtt_service.set_device_version_handler(ota_coordinator.observe_device_version)

SERIAL_TELEMETRY_RE = re.compile(
    r"CPU=(?P<cpu>\d+)%\s+TEMP=(?P<temp>-?\d+(?:\.\d+)?)C\s+HUM=(?P<hum>\d+(?:\.\d+)?)%"
)
SERIAL_DHT_ERROR_RE = re.compile(r"CPU=(?P<cpu>\d+)%\s+DHT_ERR=(?P<err>-?\d+)")
SERIAL_WIFI_RE = re.compile(r"\bWIFI=(?P<wifi>OK|ERR)\b")
SERIAL_VIB_RE = re.compile(r"\bVIB=(?P<vib>-?\d+(?:\.\d+)?)g\b")
SERIAL_VIB_AXIS_RE = re.compile(
    r"\bVIBX=(?P<x>-?\d+(?:\.\d+)?)g\s+VIBY=(?P<y>-?\d+(?:\.\d+)?)g\s+VIBZ=(?P<z>-?\d+(?:\.\d+)?)g\b"
)
SERIAL_AUDIO_RMS_RE = re.compile(r"\bAUD_RMS=(?P<rms>\d+(?:\.\d+)?)\b")


def _is_recent(last_seen: str | None) -> bool:
    """判断设备最近是否仍在上报，避免旧数据库记录让页面误判在线。"""

    if not last_seen:
        return False
    try:
        ts = datetime.fromisoformat(last_seen.replace("Z", "+00:00"))
        if ts.tzinfo is None:
            ts = ts.replace(tzinfo=timezone.utc)
        age = (datetime.now(timezone.utc) - ts.astimezone(timezone.utc)).total_seconds()
        return age <= settings.device_online_timeout_sec
    except ValueError:
        return False


def _normalize_device_state(device: dict[str, Any]) -> dict[str, Any]:
    """返回给前端前统一处理在线超时和 Wi-Fi 状态。"""

    normalized = dict(device)
    recent = _is_recent(normalized.get("last_seen"))
    normalized["online"] = int(bool(normalized.get("online")) and recent)
    normalized["wifi_online"] = int(bool(normalized.get("wifi_online")) and recent)
    normalized.setdefault("wifi_ssid", "")
    return normalized


def _purge_expired_telemetry() -> int:
    """按配置清理超过 1 天的上传遥测数据。"""

    cutoff = datetime.now(timezone.utc) - timedelta(hours=settings.telemetry_retention_hours)
    return db.purge_old_telemetry(cutoff.isoformat())


def _parse_serial_vibration_fields(line: str) -> dict[str, int]:
    """解析固件串口振动字段，单位从 g 转为 mg，主值和三轴值分开存储。"""

    fields: dict[str, int] = {}
    vib_match = SERIAL_VIB_RE.search(line)
    if vib_match:
        fields["noise_raw"] = int(round(float(vib_match.group("vib")) * 1000.0))
    axis_match = SERIAL_VIB_AXIS_RE.search(line)
    if axis_match:
        fields["vibration_x_mg"] = int(round(float(axis_match.group("x")) * 1000.0))
        fields["vibration_y_mg"] = int(round(float(axis_match.group("y")) * 1000.0))
        fields["vibration_z_mg"] = int(round(float(axis_match.group("z")) * 1000.0))
    return fields


def _parse_serial_audio_fields(line: str) -> dict[str, float]:
    """解析 INMP441 诊断 RMS，并转换为 dBFS。

    固件当前输出的 `AUD_RMS` 是 PCM16 均方根幅值，范围按 0..32767 解释。
    dBFS 是数字满量程相对电平，不是经过标定的声压级 dB SPL。
    """

    match = SERIAL_AUDIO_RMS_RE.search(line)
    if not match:
        return {}

    pcm_rms = max(0.0, float(match.group("rms")))
    normalized_rms = pcm_rms / 32768.0
    dbfs = 20.0 * math.log10(max(normalized_rms, 1.0e-9))
    return {"audio_rms_dbfs": round(dbfs, 2)}


async def broadcast(event: dict[str, Any]) -> None:
    """向所有实时页面推送设备事件，断开的 WebSocket 会被清理。"""

    stale: list[WebSocket] = []
    for ws in ws_clients:
        try:
            await ws.send_json(event)
        except RuntimeError:
            stale.append(ws)
    for ws in stale:
        ws_clients.discard(ws)


@app.on_event("startup")
async def on_startup() -> None:
    global _event_loop, _ota_pump_task, _mqtt_watchdog_task

    settings.data_dir.mkdir(parents=True, exist_ok=True)
    settings.firmware_dir.mkdir(parents=True, exist_ok=True)
    settings.audio_dir.mkdir(parents=True, exist_ok=True)
    db.initialize()
    history_storage.recover()
    _purge_expired_telemetry()
    _event_loop = asyncio.get_running_loop()

    # 先重建未完成的作业：设备收到幂等的 OTA_START 后会回报它自己的可信进度，
    # 因此"后端重启"对设备而言只是又一次续传，不会重下已完成的字节。
    restored = ota_coordinator.restore()

    mqtt_service.start(_event_loop)
    _ota_pump_task = asyncio.create_task(_ota_pump_loop())
    _mqtt_watchdog_task = asyncio.create_task(_mqtt_watchdog_loop())
    if restored:
        await broadcast({
            "type": "ota",
            "device_id": "",
            "payload": {"event": "restored", "jobs": restored},
        })


@app.on_event("shutdown")
async def on_shutdown() -> None:
    global _ota_pump_task, _mqtt_watchdog_task

    if _ota_pump_task is not None:
        _ota_pump_task.cancel()
        try:
            await _ota_pump_task
        except asyncio.CancelledError:
            pass
        _ota_pump_task = None
    if _mqtt_watchdog_task is not None:
        _mqtt_watchdog_task.cancel()
        try:
            await _mqtt_watchdog_task
        except asyncio.CancelledError:
            pass
        _mqtt_watchdog_task = None
    mqtt_service.stop()


async def _ota_pump_loop() -> None:
    """周期性驱动 OTA 超时重传。

    放在 asyncio 侧而不是 MQTT 网络线程里，是为了让重传节奏不受网络回调频率
    影响，也避免在 paho 回调里做数据库写入阻塞收包。
    """

    interval = max(50, int(settings.ota_pump_interval_ms)) / 1000.0
    while True:
        try:
            await asyncio.sleep(interval)
            await asyncio.to_thread(ota_coordinator.pump)
        except asyncio.CancelledError:
            raise
        except Exception as exc:  # noqa: BLE001 - 泵不能因单次异常而停摆
            mqtt_service.state.last_error = f"OTA pump error: {exc}"


async def _mqtt_watchdog_loop() -> None:
    """重申订阅并做 MQTT 回环探测，自动修复“假在线”连接。"""

    while True:
        try:
            await asyncio.sleep(5.0)
            await asyncio.to_thread(mqtt_service.watchdog_tick)
        except asyncio.CancelledError:
            raise
        except Exception as exc:  # noqa: BLE001 - 单次订阅失败不应结束自愈任务
            mqtt_service.state.last_error = f"MQTT subscription watchdog error: {exc}"


@app.get("/", include_in_schema=False)
def open_dashboard() -> RedirectResponse:
    """访问后端根地址时跳转到 Vue 管理页面，减少本地端口混淆。"""

    return RedirectResponse(url="http://127.0.0.1:5173/", status_code=307)


@app.get("/api/health")
def health() -> dict[str, Any]:
    return {
        "status": "ok",
        "mode": "pc_mock_ready",
        # 启动器用绝对工程根目录识别当前服务，避免误连到 G:\\ARTOS2
        # 或另一个占用了相同端口的旧后台。
        "project_root": str(settings.project_root),
        "database": str(settings.database_path),
        "mqtt": {
            "enabled": mqtt_service.state.enabled,
            "connected": mqtt_service.state.connected,
            "last_error": mqtt_service.state.last_error,
            "broker": f"{settings.mqtt_host}:{settings.mqtt_port}",
            "messages_received": mqtt_service.state.messages_received,
            "last_message_topic": mqtt_service.state.last_message_topic,
            "subscription_refreshes": mqtt_service.state.subscription_refreshes,
            "reconnects": mqtt_service.state.reconnects,
            "ignored_messages": mqtt_service.state.ignored_messages,
        },
        "hardware_verified": False,
        # 前端使用同一阈值，保证 API 与浏览器对在线状态的判断一致。
        "device_online_timeout_sec": settings.device_online_timeout_sec,
        "telemetry_retention_hours": settings.telemetry_retention_hours,
    }


@app.get("/api/devices")
def list_devices() -> list[dict[str, Any]]:
    return [_normalize_device_state(device) for device in db.list_devices()]


@app.get("/api/devices/{device_id}")
def get_device(device_id: str) -> dict[str, Any]:
    device = db.get_device(device_id)
    if device is None:
        raise HTTPException(status_code=404, detail="device not found")
    return _normalize_device_state(device)


@app.get("/api/devices/{device_id}/telemetry")
def list_telemetry(device_id: str, limit: int = 200, since_hours: float | None = None) -> list[dict[str, Any]]:
    """查询设备遥测历史。

    `since_hours` 给前端详情页使用，最大不超过配置的遥测保留时间。当前项目
    默认只保留 24 小时数据，所以滚轮缩放回看不会查询到超过一天的历史。
    """

    _purge_expired_telemetry()
    since_iso: str | None = None
    if since_hours is not None:
        hours = max(1.0 / 60.0, min(float(since_hours), settings.telemetry_retention_hours))
        since_iso = (datetime.now(timezone.utc) - timedelta(hours=hours)).isoformat()
    return db.list_telemetry(device_id, limit=limit, since_iso=since_iso)


@app.post("/api/devices/{device_id}/telemetry/serial")
async def ingest_serial_telemetry(device_id: str, body: dict[str, Any]) -> dict[str, Any]:
    """接收本机串口桥接程序解析出的 STM32 实机遥测。

    该接口用于 ESP8266 MQTT 正式接入前的硬件联调：串口日志被 PC 端桥接到
    SQLite 和 WebSocket。它不代表 MQTT 链路已经打通。
    """

    payload = dict(body)
    payload["device_id"] = device_id
    payload["mock"] = False
    row = db.insert_telemetry(payload, mock=False)
    _purge_expired_telemetry()
    await broadcast({"type": "telemetry", "device_id": device_id, "payload": row})
    await broadcast({"type": "status", "device_id": device_id, "payload": _normalize_device_state(db.get_device(device_id) or {})})
    return row


@app.post("/api/devices/{device_id}/status/serial")
async def ingest_serial_status(device_id: str, body: dict[str, Any]) -> dict[str, Any]:
    """接收串口桥接程序解析出的设备运行和 Wi-Fi 状态。"""

    row = db.upsert_device(
        device_id,
        firmware_version=str(body.get("fw_version", body.get("firmware_version", ""))),
        online=bool(body.get("online", True)),
        rssi=body.get("rssi"),
        uptime_ms=int(body.get("uptime_ms", 0) or 0),
        mock=False,
        wifi_online=body.get("wifi_online"),
        wifi_ssid=str(body.get("wifi_ssid", "")),
    )
    normalized = _normalize_device_state(row)
    await broadcast({"type": "status", "device_id": device_id, "payload": normalized})
    return normalized


@app.post("/api/devices/{device_id}/serial-line")
async def ingest_serial_line(device_id: str, body: dict[str, Any]) -> dict[str, Any]:
    """接收一行原始串口文本并解析为设备状态/遥测。

    典型输入：`RX：CPU=0% TEMP=24C HUM=64% WIFI=OK`。该接口用于串口助手
    日志转发或人工调试；实时联调仍建议由 `serial_bridge.py` 独占打开 COM 口。
    """

    line = str(body.get("line", ""))
    uptime_ms = int(body.get("uptime_ms", 0) or 0)
    seq = body.get("seq")
    wifi_match = SERIAL_WIFI_RE.search(line)
    status_row: dict[str, Any] | None = None
    if wifi_match:
        wifi_online = wifi_match.group("wifi") == "OK"
        status_row = db.upsert_device(
            device_id,
            firmware_version=str(body.get("fw_version", body.get("firmware_version", ""))),
            online=True,
            uptime_ms=uptime_ms,
            mock=False,
            wifi_online=wifi_online,
            wifi_ssid=str(body.get("wifi_ssid", settings.__dict__.get("wifi_ssid", "YOUR_WIFI_SSID"))) if wifi_online else "",
        )

    payload: dict[str, Any] | None = None
    vibration_fields = _parse_serial_vibration_fields(line)
    audio_fields = _parse_serial_audio_fields(line)
    match = SERIAL_TELEMETRY_RE.search(line)
    if match:
        payload = {
            "device_id": device_id,
            "seq": seq,
            "uptime_ms": uptime_ms,
            "temperature_c": float(match.group("temp")),
            "humidity_pct": float(match.group("hum")),
            "cpu_load_pct": float(match.group("cpu")),
            "mock": False,
        }
        payload.update(vibration_fields)
        payload.update(audio_fields)
    else:
        match = SERIAL_DHT_ERROR_RE.search(line)
        if match:
            payload = {
                "device_id": device_id,
                "seq": seq,
                "uptime_ms": uptime_ms,
                "cpu_load_pct": float(match.group("cpu")),
                "mock": False,
            }
            payload.update(vibration_fields)
            payload.update(audio_fields)

    telemetry_row = db.insert_telemetry(payload, mock=False) if payload is not None else None
    _purge_expired_telemetry()
    if telemetry_row is not None:
        await broadcast({"type": "telemetry", "device_id": device_id, "payload": telemetry_row})
    if status_row is not None:
        await broadcast({"type": "status", "device_id": device_id, "payload": _normalize_device_state(status_row)})
    if telemetry_row is None and status_row is None:
        raise HTTPException(status_code=400, detail="serial line did not match supported gateway log format")
    return {"status": _normalize_device_state(status_row) if status_row else None, "telemetry": telemetry_row}


@app.get("/api/firmware")
def list_firmware() -> list[dict[str, Any]]:
    return db.list_firmwares()


@app.post("/api/firmware")
async def upload_firmware(
    file: UploadFile = File(...),
    version: str = Form(...),
    target: str = Form(settings.ota_target_default),
    signature: str = Form(""),
) -> dict[str, Any]:
    """接收 BIN 固件并计算 SHA-256。

    当前阶段只做 PC 仓库和模拟 OTA；真实 STM32 Bootloader 未接入前不会宣称实机升级成功。
    """

    parsed_version = _parse_target_version(version)
    if parsed_version is None:
        raise HTTPException(
            status_code=400,
            detail="target version must match ^v\\d+\\.\\d+\\.\\d+$ and each segment must be 0..255",
        )
    filename = Path(file.filename or "").name
    if not filename.lower().endswith(".bin"):
        raise HTTPException(status_code=400, detail="only .bin firmware is allowed")
    hasher = hashlib.sha256()
    content = bytearray()
    while chunk := await file.read(64 * 1024):
        content.extend(chunk)
        if len(content) > settings.max_firmware_bytes:
            raise HTTPException(status_code=413, detail="firmware exceeds configured size limit")
        hasher.update(chunk)
    if not content:
        raise HTTPException(status_code=400, detail="empty firmware")
    sha256 = hasher.hexdigest()
    safe_name = f"{sha256[:16]}_{filename}"
    path = settings.firmware_dir / safe_name
    settings.firmware_dir.mkdir(parents=True, exist_ok=True)
    path.write_bytes(content)
    try:
        return db.insert_firmware(
            version=version,
            target=target.strip(),
            size=len(content),
            sha256=sha256,
            signature=signature.strip(),
            path=path,
        )
    except Exception as exc:  # noqa: BLE001 - duplicate hash is returned as conflict
        if "UNIQUE" in str(exc).upper():
            raise HTTPException(status_code=409, detail="firmware with same sha256 already exists") from exc
        raise


@app.get("/api/firmware/{firmware_id}")
def get_firmware(firmware_id: int) -> dict[str, Any]:
    firmware = db.get_firmware(firmware_id)
    if firmware is None:
        raise HTTPException(status_code=404, detail="firmware not found")
    return firmware


@app.get("/api/firmware/{firmware_id}/download")
def download_firmware(firmware_id: int, request: Request) -> Response:
    firmware = db.get_firmware(firmware_id)
    if firmware is None:
        raise HTTPException(status_code=404, detail="firmware not found")
    path = Path(firmware["path"])
    if not path.exists():
        raise HTTPException(status_code=404, detail="firmware file missing")
    file_size = path.stat().st_size
    range_header = request.headers.get("range")
    media_type = mimetypes.guess_type(path.name)[0] or "application/octet-stream"
    if not range_header:
        return FileResponse(path, media_type=media_type, filename=path.name)
    if not range_header.startswith("bytes="):
        raise HTTPException(status_code=416, detail="unsupported range")
    start_s, _, end_s = range_header.removeprefix("bytes=").partition("-")
    start = int(start_s or 0)
    end = int(end_s) if end_s else file_size - 1
    if start < 0 or end < start or end >= file_size:
        raise HTTPException(status_code=416, detail="range out of bounds")
    with path.open("rb") as fh:
        fh.seek(start)
        body = fh.read(end - start + 1)
    return Response(
        body,
        status_code=206,
        media_type=media_type,
        headers={
            "Content-Range": f"bytes {start}-{end}/{file_size}",
            "Accept-Ranges": "bytes",
            "Content-Length": str(len(body)),
        },
    )


@app.post("/api/devices/{device_id}/ota")
def start_ota(device_id: str, body: dict[str, Any]) -> dict[str, Any]:
    """【历史遗留】旧版 HTTP 下载式 OTA。

    设备侧固件现在只接受 `gateway/{id}/ota/down` 上的 V1 二进制帧，**不再解析
    本接口下发的 JSON**。保留它仅为不破坏既有前端页面；请改用
    ``POST /api/devices/{id}/ota/jobs``。
    """

    firmware_id = int(body.get("firmware_id", 0))
    firmware = db.get_firmware(firmware_id)
    if firmware is None:
        raise HTTPException(status_code=404, detail="firmware not found")
    request_id = f"ota-{uuid.uuid4().hex[:12]}"
    job = db.create_ota_job(
        request_id=request_id,
        device_id=device_id,
        firmware_id=firmware_id,
        total_bytes=int(firmware["size"]),
    )
    command = {
        "request_id": request_id,
        "cmd": "upgrade",
        "version": firmware["version"],
        "url": f"{settings.http_base_url}/api/firmware/{firmware_id}/download",
        "size": firmware["size"],
        "sha256": firmware["sha256"],
        "signature": firmware.get("signature") or "INSECURE_DEV_MODE",
        "target": device_id,
    }
    published = mqtt_service.publish_ota_command(device_id, command)
    return {
        "job": job,
        "command": command,
        "mqtt_published": published,
        "hardware_verified": False,
        "deprecated": True,
        "use_instead": f"/api/devices/{device_id}/ota/jobs",
    }


# ---------------------------------------------------------------------------
# MQTT 分包 OTA 作业（设计书第 9 章）
# ---------------------------------------------------------------------------


def _require_device(device_id: str) -> None:
    if db.get_device(device_id) is None:
        raise HTTPException(status_code=404, detail="device not found")


def _require_job(device_id: str, job_id: str) -> dict[str, Any]:
    job = ota_coordinator.get_job(job_id)
    if job is None:
        raise HTTPException(status_code=404, detail="ota job not found")
    if str(job.get("device_id")) != device_id:
        # 作业号与设备号对不上时按"不存在"处理，避免跨设备探测作业号。
        raise HTTPException(status_code=404, detail="ota job not found")
    return job


@app.post("/api/devices/{device_id}/ota/jobs")
def create_ota_job(device_id: str, body: dict[str, Any]) -> dict[str, Any]:
    """上传已完成的固件记录并创建 MQTT 分包 OTA 作业。

    浏览器先把 `.bin` 传给 ``POST /api/firmware``（普通 HTTP 表单），这里只引用
    得到的 ``firmware_id``。设备不需要实现 HTTP —— 固件数据全程走 MQTT Stop-and-Wait。
    """

    _require_device(device_id)
    firmware_id = int(body.get("firmware_id", 0))
    if firmware_id <= 0:
        raise HTTPException(status_code=400, detail="firmware_id is required")
    firmware = db.get_firmware(firmware_id)
    if firmware is None:
        raise HTTPException(status_code=404, detail="firmware not found")

    # 只有"没传"才用默认值。显式传来一个非法 chunk_size 时必须报错，不能悄悄
    # 替换成默认值——否则调用方以为请求被拒绝，实际却以另一块大小启动了会话。
    raw_chunk_size = body.get("chunk_size")
    if raw_chunk_size is None:
        chunk_size = settings.ota_chunk_size
    else:
        try:
            chunk_size = int(raw_chunk_size)
        except (TypeError, ValueError) as exc:
            raise HTTPException(status_code=400, detail="chunk_size must be an integer") from exc
    if not MIN_CHUNK_SIZE <= chunk_size <= MAX_CHUNK_SIZE:
        raise HTTPException(
            status_code=400,
            detail=f"chunk_size must be within {MIN_CHUNK_SIZE}..{MAX_CHUNK_SIZE}",
        )

    stored_version = str(firmware.get("version") or "")
    requested_version = str(body.get("version", stored_version))
    if requested_version != stored_version:
        raise HTTPException(status_code=400, detail="target version must match the uploaded firmware record")
    version = _parse_target_version(stored_version)
    if version is None:
        raise HTTPException(
            status_code=400,
            detail=f"target version '{stored_version}' must match ^v\\d+\\.\\d+\\.\\d+$",
        )

    size = int(firmware.get("size") or 0)
    if size <= 0:
        raise HTTPException(status_code=400, detail="firmware record has no size")

    try:
        job = ota_coordinator.create_job(
            device_id=device_id,
            firmware_id=firmware_id,
            chunk_size=chunk_size,
            version=version,
            firmware_path=str(firmware["path"]),
        )
    except ValueError as exc:
        raise HTTPException(status_code=400, detail=str(exc)) from exc

    device = db.get_device(device_id) or {}
    _schedule_broadcast({"type": "ota", "device_id": device_id, "payload": job})
    return {
        "job": job,
        "device_online": bool(_normalize_device_state(device).get("online")),
        "chunk_size": chunk_size,
        "total_chunks": (size + chunk_size - 1) // chunk_size,
        "device_model": settings.ota_device_model,
        "hardware_verified": False,
    }


def _parse_target_version(text: str) -> ImageVersion | None:
    """Parse Web OTA metadata. The binary protocol keeps build=0 internally."""

    if not re.fullmatch(r"v\d+\.\d+\.\d+", text):
        return None
    try:
        values = [int(part) for part in text[1:].split(".")]
    except ValueError:
        return None
    try:
        return ImageVersion(*values, 0)
    except ValueError:
        return None


def _schedule_broadcast(event: dict[str, Any]) -> None:
    """从同步 REST 处理器里安排一次 WebSocket 广播。"""

    if _event_loop is None or _event_loop.is_closed():
        return
    asyncio.run_coroutine_threadsafe(broadcast(event), _event_loop)


@app.get("/api/devices/{device_id}/ota/jobs")
def list_ota_jobs(device_id: str, limit: int = 20) -> list[dict[str, Any]]:
    _require_device(device_id)
    return ota_coordinator.list_jobs(device_id, limit=limit)


@app.get("/api/devices/{device_id}/ota/jobs/{job_id}")
def get_ota_job_detail(device_id: str, job_id: str) -> dict[str, Any]:
    return _require_job(device_id, job_id)


@app.get("/api/devices/{device_id}/ota/jobs/{job_id}/events")
def get_ota_job_events(device_id: str, job_id: str) -> list[dict[str, Any]]:
    _require_job(device_id, job_id)
    return db.list_ota_events(job_id)


def _control_response(device_id: str, job_id: str, job: dict[str, Any] | None) -> dict[str, Any]:
    return {
        "job": job,
        "phase_label": OTA_LOCAL_PHASE_LABELS.get(str((job or {}).get("phase", "")), ""),
        "hardware_verified": False,
    }


@app.post("/api/devices/{device_id}/ota/jobs/{job_id}/pause")
def pause_ota_job(device_id: str, job_id: str) -> dict[str, Any]:
    """暂停作业。

    暂停只是**停止下发**；设备暂存区里的进度会被完整保留，恢复时会重新 START
    并让设备回报它自己的可信进度，因此暂停期间设备即使被复位也不会丢进度。
    """

    _require_job(device_id, job_id)
    return _control_response(device_id, job_id, ota_coordinator.pause(job_id))


@app.post("/api/devices/{device_id}/ota/jobs/{job_id}/resume")
def resume_ota_job(device_id: str, job_id: str) -> dict[str, Any]:
    _require_job(device_id, job_id)
    return _control_response(device_id, job_id, ota_coordinator.resume(job_id))


@app.post("/api/devices/{device_id}/ota/jobs/{job_id}/cancel")
def cancel_ota_job(device_id: str, job_id: str) -> dict[str, Any]:
    """取消尚未安装的作业。设备会把持久化状态置为 EMPTY，避免被误判成可续传。"""

    _require_job(device_id, job_id)
    return _control_response(device_id, job_id, ota_coordinator.cancel(job_id))


@app.post("/api/devices/{device_id}/ota/jobs/{job_id}/query")
def query_ota_job(device_id: str, job_id: str) -> dict[str, Any]:
    """主动查询设备可信进度（设备会以 OTA_STATUS 回应）。"""

    _require_job(device_id, job_id)
    return _control_response(device_id, job_id, ota_coordinator.query(job_id))


@app.post("/api/devices/{device_id}/ota/jobs/{job_id}/install")
def install_ota_job(device_id: str, job_id: str) -> dict[str, Any]:
    """请求设备安装已校验通过的镜像。

    只有当设备已经回报 `READY` 时才会真正下发；否则会话会拒绝并说明原因。
    设备接受后会把状态落盘为 INSTALL_PENDING 并复位，重启后由 Bootloader 完成安装。
    """

    job = _require_job(device_id, job_id)
    updated = ota_coordinator.install(job_id)
    settled = updated or job
    accepted = str(settled.get("phase")) in ("INSTALLING", "WAITING_CONFIRM", "SUCCESS")
    return {
        "accepted": accepted,
        "job": settled,
        "phase_label": OTA_LOCAL_PHASE_LABELS.get(str(settled.get("phase", "")), ""),
        "message": settled.get("message", ""),
        "hardware_verified": False,
    }


@app.get("/api/ota/{request_id}")
def get_ota_job(request_id: str) -> dict[str, Any]:
    job = db.get_ota_job(request_id)
    if job is None:
        raise HTTPException(status_code=404, detail="ota job not found")
    return job


@app.get("/api/ota/{request_id}/events")
def get_ota_events(request_id: str) -> list[dict[str, Any]]:
    return db.list_ota_events(request_id)


@app.post("/api/devices/{device_id}/audio/captures")
async def create_audio_capture(device_id: str, body: dict[str, Any]) -> dict[str, Any]:
    """创建水音采集请求。

    Web 端只创建会话和下发采集命令；只有收到设备上传的 PCM16 分包后，后台
    才会生成浏览器可播放的 WAV。RMS/dBFS 只用于趋势图，不能还原音频。
    """

    duration_sec = int(body.get("duration_sec", 10))
    if duration_sec not in settings.audio_allowed_durations_sec:
        raise HTTPException(status_code=400, detail="unsupported audio capture duration")
    # V3 header/payload use a 32-bit capture id. Keep its decimal text in SQLite so
    # existing REST routes and Vue keys remain backward compatible.
    capture_id = str(uuid.uuid4().int & 0xFFFFFFFF or 1)
    device = db.get_device(device_id)
    device_online = False
    if device is not None:
        device_online = bool(_normalize_device_state(device).get("online"))

    if not device_online:
        row = db.create_audio_capture(
            capture_id=capture_id,
            device_id=device_id,
            duration_sec=duration_sec,
            mqtt_published=False,
        )
        row = db.update_audio_capture_status(
            capture_id,
            status="FAILED",
            error_message="设备离线，未下发采集命令；请等待实时遥测恢复后重试",
        ) or row
        await broadcast({"type": "audio", "device_id": device_id, "payload": row})
        return {"capture": row, "command": None, "mqtt_published": False, "hardware_verified": False}

    command = {
        "cmd": "audio_capture",
        "capture_id": capture_id,
        "duration_ms": duration_sec * 1000,
        "sample_rate_hz": 16000,
        "sample_format": "PCM_S16_BE",
        "channels": 1,
        "protocol": "V3_0x8009_PCM_WAV",
    }
    row = db.create_audio_capture(
        capture_id=capture_id,
        device_id=device_id,
        duration_sec=duration_sec,
        mqtt_published=False,
    )
    published, command_sequence = mqtt_service.publish_v3_audio_capture(
        device_id, capture_id=int(capture_id), duration_ms=duration_sec * 1000
    )
    row = db.set_audio_capture_published(capture_id, published) or row
    command["sequence"] = command_sequence
    row = db.update_audio_capture_status(
        capture_id,
        status="REQUESTED",
        error_message="等待设备上传 PCM 分包，分包齐全后生成 WAV",
    ) or row
    await broadcast({"type": "audio", "device_id": device_id, "payload": row})
    return {"capture": row, "command": command, "mqtt_published": published, "hardware_verified": False}


@app.get("/api/devices/{device_id}/audio/captures")
def list_audio_captures(device_id: str, limit: int = 20) -> list[dict[str, Any]]:
    # 新固件会主动上报采集失败；该超时兜底用于处理升级前遗留记录、设备复位
    # 或最终状态帧丢失。后续分包若迟到，0x800A 处理仍会恢复为 UPLOADING。
    cutoff = datetime.now(timezone.utc) - timedelta(minutes=10)
    db.fail_stale_audio_captures(device_id, cutoff.isoformat())
    return [audio_progress(settings, row) for row in db.list_audio_captures(device_id, limit=limit)]


@app.get("/api/devices/{device_id}/alarms")
def list_device_alarms(device_id: str, limit: int = 100) -> list[dict[str, Any]]:
    """返回告警转换记录，并把水音触发事件与同 ID 的 WAV 关联起来。"""

    records = db.list_v3_records(device_id, ALARM, limit=limit)
    result: list[dict[str, Any]] = []
    for record in records:
        alarm = dict(record["metadata"])
        alarm["received_at"] = record["received_at"]
        alarm["capture"] = None
        if int(alarm.get("alarm_type", 0)) == 2 and int(alarm.get("state", 0)) == 1:
            alarm["capture"] = db.get_audio_capture(str(alarm.get("alarm_id", "")))
        result.append(alarm)
    return result


@app.post("/api/devices/{device_id}/vibration/captures")
async def create_vibration_capture(device_id: str,
                                   body: dict[str, Any]) -> dict[str, Any]:
    """Request one 100 Hz ADXL345 raw XYZ capture over V3 0x8006."""

    duration_sec = int(body.get("duration_sec", 10))
    if duration_sec not in {5, 10, 30, 60}:
        raise HTTPException(status_code=400, detail="unsupported vibration capture duration")
    device = db.get_device(device_id)
    if device is None or not bool(_normalize_device_state(device).get("online")):
        raise HTTPException(status_code=409, detail="device is offline")
    capture_id = uuid.uuid4().int & 0xFFFFFFFF or 1
    published, sequence = mqtt_service.publish_v3_vibration_capture(
        device_id, capture_id=capture_id, duration_ms=duration_sec * 1000,
    )
    if not published:
        raise HTTPException(status_code=503, detail="MQTT vibration request publish failed")
    result = {
        "capture_id": capture_id,
        "device_id": device_id,
        "duration_sec": duration_sec,
        "sample_rate_hz": 100,
        "range_g": 16,
        "status": "REQUESTED",
        "sequence": sequence,
    }
    await broadcast({"type": "vibration_capture", "device_id": device_id,
                     "payload": result})
    return result


def _require_online_device(device_id: str) -> None:
    device = db.get_device(device_id)
    if device is None or not bool(_normalize_device_state(device).get("online")):
        raise HTTPException(status_code=409, detail="device is offline")


@app.post("/api/devices/{device_id}/control")
def control_device(device_id: str, body: dict[str, Any]) -> dict[str, Any]:
    """Send V3 0x8002 start/stop/reset without dropping the MQTT control plane."""

    _require_online_device(device_id)
    action_name = str(body.get("action", "")).lower()
    action_map = {"start": RUN_START, "stop": RUN_STOP, "reset": RUN_RESET}
    target_map = {
        "sensor": TARGET_SENSOR, "audio": TARGET_AUDIO,
        "network": TARGET_NETWORK, "all": TARGET_ALL,
    }
    if action_name not in action_map:
        raise HTTPException(status_code=400, detail="action must be start, stop or reset")
    target = body.get("target", "all")
    if isinstance(target, int):
        target_mask = target
    else:
        try:
            target_mask = target_map[str(target).lower()]
        except KeyError as exc:
            raise HTTPException(status_code=400, detail="invalid control target") from exc
    published, sequence = mqtt_service.publish_v3_run_control(
        device_id, action=action_map[action_name], target_mask=target_mask,
        options=int(body.get("options", 0)),
    )
    if not published:
        raise HTTPException(status_code=503, detail="MQTT control publish failed")
    return {"device_id": device_id, "published": True, "sequence": sequence,
            "action": action_name, "target_mask": target_mask}


@app.post("/api/devices/{device_id}/config")
def configure_device(device_id: str, body: dict[str, Any]) -> dict[str, Any]:
    """Apply the runtime-safe subset of V3 0x8005 configuration."""

    _require_online_device(device_id)
    values = {
        "telemetry_period_ms": int(body.get("telemetry_period_ms", 2000)),
        "vibration_odr_hz": int(body.get("vibration_odr_hz", 100)),
        "vibration_watermark": int(body.get("vibration_watermark", 16)),
        "flags": int(body.get("flags", 0)),
        "vibration_threshold_mg": int(body.get("vibration_threshold_mg", 0)),
        "audio_threshold_pcm": int(body.get("audio_threshold_pcm", 0)),
    }
    if not 2000 <= values["telemetry_period_ms"] <= 60000:
        raise HTTPException(status_code=400, detail="telemetry_period_ms must be 2000..60000")
    if values["vibration_odr_hz"] != 100 or values["vibration_watermark"] != 16:
        raise HTTPException(status_code=400, detail="current firmware supports only 100 Hz / watermark 16")
    if values["flags"] != 0:
        raise HTTPException(status_code=400, detail="current firmware requires config flags=0")
    published, sequence = mqtt_service.publish_v3_config(device_id, **values)
    if not published:
        raise HTTPException(status_code=503, detail="MQTT config publish failed")
    return {"device_id": device_id, "published": True, "sequence": sequence,
            "config": values}


@app.post("/api/devices/{device_id}/history/query")
def query_device_history(device_id: str, body: dict[str, Any]) -> dict[str, Any]:
    """Request durable device history through V3 0x800C/0x800D."""

    _require_online_device(device_id)
    limit = int(body.get("limit", 100))
    if not 1 <= limit <= 1000:
        raise HTTPException(status_code=400, detail="limit must be 1..1000")
    values = {
        "from_timestamp_ms": int(body.get("from_timestamp_ms", 0)),
        "to_timestamp_ms": int(body.get("to_timestamp_ms", 0)),
        "record_type": int(body.get("record_type", 0)),
        "flags": int(body.get("flags", 0)),
        "limit": limit,
        "cursor": int(body.get("cursor", 0)),
    }
    if values["to_timestamp_ms"] and values["to_timestamp_ms"] < values["from_timestamp_ms"]:
        raise HTTPException(status_code=400, detail="invalid history time range")
    published, sequence = mqtt_service.publish_v3_history_query(device_id, **values)
    if not published:
        raise HTTPException(status_code=503, detail="MQTT history query publish failed")
    return {"device_id": device_id, "published": True, "sequence": sequence,
            "query": values}


@app.post("/api/devices/{device_id}/signal/calibration")
async def start_signal_calibration(device_id: str, windows: int = Query(30, ge=10, le=600)) -> dict[str, Any]:
    device = db.get_device(device_id)
    if device is None or not _normalize_device_state(device).get("online"):
        raise HTTPException(409, "设备离线")
    if str(device.get("firmware_version", "")).lstrip("v") not in {"1.6.1", "1.6.1.0"}:
        raise HTTPException(409, "设备需运行 v1.6.1 固件")
    boot_id = (db.get_diagnostics(device_id) or {}).get("boot_id")
    if type(boot_id) is not int or not 0 < boot_id <= 0xffffffff:
        raise HTTPException(409, "尚未收到当前启动编号")
    status, result = await asyncio.to_thread(mqtt_service.start_signal_calibration,
                                             device_id, boot_id, windows)
    if status == "busy":
        raise HTTPException(409, "本设备已有标定请求等待确认")
    if status != "acknowledged":
        raise HTTPException(504, "未收到设备确认，请查看标定状态后再试")
    if result not in (0, 1):
        raise HTTPException(409, f"设备拒绝标定，V3 结果码 {result}")
    return {"device_id": device_id, "boot_id": boot_id, "windows": windows,
            "status": "accepted"}


@app.post("/api/devices/{device_id}/signal/leak-trial/baseline")
def start_leak_trial_baseline(device_id: str) -> dict[str, Any]:
    _require_online_device(device_id)
    if not mqtt_service.leak_trial.start(device_id):
        raise HTTPException(status_code=409, detail="等待有效声振窗口，或当前标定尚未结束")
    return {"device_id": device_id, "started": True}


@app.get("/api/devices/{device_id}/diagnostics")
def get_device_diagnostics(device_id: str) -> dict[str, Any]:
    return {"device_id": device_id, "diagnostics": db.get_diagnostics(device_id)}


@app.get("/api/devices/{device_id}/faults")
def get_device_faults(device_id: str, page: int = Query(1, ge=1),
                      page_size: int = Query(20, ge=1, le=100),
                      severity: int | None = Query(None, ge=1, le=3)) -> dict[str, Any]:
    return db.list_fault_logs(device_id, page, page_size, severity)


@app.get("/api/devices/{device_id}/vibration/captures/{capture_id}")
def get_vibration_capture(device_id: str, capture_id: int) -> dict[str, Any]:
    """Return raw XYZ arrays after 0x8008 has passed length and CRC checks."""

    chunks = db.list_v3_object_records(device_id, VIBRATION_CHUNK, capture_id)
    completed = db.list_v3_object_records(device_id, VIBRATION_END, capture_id)
    if not chunks and not completed:
        command_state = mqtt_service.get_vibration_command_state(device_id, capture_id)
        if command_state is not None:
            return {**command_state, "sample_rate_hz": 100}
        return {"capture_id": capture_id, "device_id": device_id,
                "status": "CAPTURING", "sample_rate_hz": 100}
    if not completed:
        return {"capture_id": capture_id, "device_id": device_id,
                "status": "UPLOADING", "received_packets": len(chunks),
                "sample_rate_hz": 100}

    raw = b"".join(bytes(row["payload"]) for row in chunks)
    if len(raw) % 6:
        raise HTTPException(status_code=500, detail="stored vibration payload is misaligned")
    x: list[int] = []
    y: list[int] = []
    z: list[int] = []
    for x_value, y_value, z_value in struct.iter_unpack(">hhh", raw):
        x.append(x_value)
        y.append(y_value)
        z.append(z_value)
    metadata = completed[-1]["metadata"]
    return {
        "capture_id": capture_id,
        "device_id": device_id,
        "status": "READY",
        "sample_rate_hz": 100,
        "range_g": 16,
        "sample_count": len(x),
        "total_packets": int(metadata.get("total_packets", len(chunks))),
        "fifo_overrun": any(int(row["flags"]) & 1 for row in chunks),
        "x": x,
        "y": y,
        "z": z,
    }


@app.get("/api/audio/captures/{capture_id}")
def get_audio_capture(capture_id: str) -> dict[str, Any]:
    capture = db.get_audio_capture(capture_id)
    if capture is None:
        raise HTTPException(status_code=404, detail="audio capture not found")
    return audio_progress(settings, capture)


@app.post("/api/audio/captures/{capture_id}/pcm-chunks")
async def ingest_audio_pcm_chunk(capture_id: str, body: dict[str, Any]) -> dict[str, Any]:
    """接收一包 PCM16 原始音频，并在所有分包齐全后生成 WAV。

    该接口用于 PC 调试或后续固件 HTTP 回传。MQTT 入口使用相同字段：
    `seq`、`total_chunks`、`sample_rate_hz`、`sample_format`、`channels`、
    `data_b64`、`final`。这里不会接受 RMS 统计值生成音频。
    """

    capture = db.get_audio_capture(capture_id)
    if capture is None:
        raise HTTPException(status_code=404, detail="audio capture not found")
    try:
        seq = int(body.get("seq", -1))
        total_chunks = int(body.get("total_chunks", body.get("total", 0)) or 0)
        sample_rate_hz = int(body.get("sample_rate_hz", capture.get("sample_rate_hz", 16000)) or 16000)
        channels = int(body.get("channels", capture.get("channels", 1)) or 1)
        sample_format = str(body.get("sample_format", capture.get("sample_format", "PCM_S16_BE")))
        data = decode_pcm_chunk_b64(body)
        save_pcm_chunk(settings, capture_id, seq, data)
        row = db.update_audio_capture_status(
            capture_id,
            status="RECORDING",
            error_message=f"已接收 PCM 分包 {seq + 1}/{total_chunks if total_chunks > 0 else '?'}",
        ) or capture
        if bool(body.get("final", False)) and total_chunks <= 0:
            total_chunks = seq + 1
        if total_chunks > 0:
            result = assemble_wav_if_complete(
                settings,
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
                row = db.update_audio_capture_status(
                    capture_id,
                    status="READY",
                    wav_path=wav_path,
                    pcm_bytes=pcm_bytes,
                    error_message="WAV 音频文件已生成",
                ) or row
        await broadcast({"type": "audio", "device_id": str(capture["device_id"]), "payload": row})
        return row
    except (AudioChunkError, ValueError) as exc:
        row = db.update_audio_capture_status(capture_id, status="FAILED", error_message=str(exc))
        if row is not None:
            await broadcast({"type": "audio", "device_id": str(capture["device_id"]), "payload": row})
        raise HTTPException(status_code=400, detail=str(exc)) from exc


@app.get("/api/audio/captures/{capture_id}/wav")
def download_audio_capture(capture_id: str) -> FileResponse:
    capture = db.get_audio_capture(capture_id)
    if capture is None:
        raise HTTPException(status_code=404, detail="audio capture not found")
    path = Path(capture.get("wav_path") or "")
    if not path.exists():
        raise HTTPException(status_code=404, detail="wav file not ready")
    return FileResponse(path, media_type="audio/wav", filename=path.name)


@app.get("/api/audio/captures/{capture_id}/waveform")
def get_audio_capture_waveform(capture_id: str, points: int = 1200) -> dict[str, Any]:
    """返回真实 PCM16 WAV 的绘图包络，供告警详情页显示音频信号。"""

    capture = db.get_audio_capture(capture_id)
    if capture is None:
        raise HTTPException(status_code=404, detail="audio capture not found")
    path = Path(capture.get("wav_path") or "")
    if not path.exists():
        raise HTTPException(status_code=409, detail="wav file not ready")
    try:
        return {"capture_id": capture_id, **read_wav_envelope(path, points)}
    except AudioChunkError as exc:
        raise HTTPException(status_code=422, detail=str(exc)) from exc


@app.websocket("/ws/devices/{device_id}")
async def websocket_device(ws: WebSocket, device_id: str) -> None:
    await ws.accept()
    ws_clients.add(ws)
    try:
        await ws.send_json({"type": "hello", "device_id": device_id, "payload": {"mock_allowed": True}})
        while True:
            await ws.receive_text()
    except WebSocketDisconnect:
        ws_clients.discard(ws)
