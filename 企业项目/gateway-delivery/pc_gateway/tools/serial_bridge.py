from __future__ import annotations

import argparse
import json
import math
import re
import sys
import time
import urllib.error
import urllib.request
from typing import Any

try:
    import serial
except ModuleNotFoundError:  # pragma: no cover - dependency hint for operator
    serial = None


TELEMETRY_RE = re.compile(r"CPU=(?P<cpu>\d+)%\s+TEMP=(?P<temp>-?\d+(?:\.\d+)?)C\s+HUM=(?P<hum>\d+(?:\.\d+)?)%")
DHT_ERROR_RE = re.compile(r"CPU=(?P<cpu>\d+)%\s+DHT_ERR=(?P<err>-?\d+)")
WIFI_TOKEN_RE = re.compile(r"\bWIFI=(?P<wifi>OK|ERR)\b")
VIB_TOKEN_RE = re.compile(r"\bVIB=(?P<vib>-?\d+(?:\.\d+)?)g\b")
VIB_AXIS_TOKEN_RE = re.compile(
    r"\bVIBX=(?P<x>-?\d+(?:\.\d+)?)g\s+VIBY=(?P<y>-?\d+(?:\.\d+)?)g\s+VIBZ=(?P<z>-?\d+(?:\.\d+)?)g\b"
)
AUD_RMS_TOKEN_RE = re.compile(r"\bAUD_RMS=(?P<rms>\d+(?:\.\d+)?)\b")


def parse_vibration_fields(text: str) -> dict[str, int]:
    """解析固件振动遥测，单位从 g 转为 mg，主页面总值和详情页三轴分开保存。"""

    fields: dict[str, int] = {}
    vib_match = VIB_TOKEN_RE.search(text)
    if vib_match:
        fields["noise_raw"] = int(round(float(vib_match.group("vib")) * 1000.0))

    axis_match = VIB_AXIS_TOKEN_RE.search(text)
    if axis_match:
        fields["vibration_x_mg"] = int(round(float(axis_match.group("x")) * 1000.0))
        fields["vibration_y_mg"] = int(round(float(axis_match.group("y")) * 1000.0))
        fields["vibration_z_mg"] = int(round(float(axis_match.group("z")) * 1000.0))
    return fields


def parse_audio_fields(text: str) -> dict[str, float]:
    """将固件输出的 PCM16 RMS 转为 dBFS。

    dBFS 是数字满量程相对电平，不等同于经过声学标定的 dB SPL。
    """

    match = AUD_RMS_TOKEN_RE.search(text)
    if not match:
        return {}
    pcm_rms = max(0.0, float(match.group("rms")))
    normalized_rms = pcm_rms / 32768.0
    return {"audio_rms_dbfs": round(20.0 * math.log10(max(normalized_rms, 1.0e-9)), 2)}


def post_json(base_url: str, path: str, payload: dict[str, Any]) -> bool:
    """使用标准库 POST JSON，避免串口桥接工具额外依赖 requests。"""

    body = json.dumps(payload, ensure_ascii=False).encode("utf-8")
    request = urllib.request.Request(
        f"{base_url.rstrip('/')}{path}",
        data=body,
        headers={"Content-Type": "application/json"},
        method="POST",
    )
    try:
        with urllib.request.urlopen(request, timeout=2.0) as response:
            response.read()
        return True
    except urllib.error.URLError as exc:
        print(f"[serial-bridge] backend post failed: {exc}", file=sys.stderr)
        return False


def publish_status(base_url: str, device_id: str, *, wifi_online: bool | None, wifi_ssid: str, uptime_ms: int) -> bool:
    payload: dict[str, Any] = {
        "online": True,
        "uptime_ms": uptime_ms,
    }
    if wifi_online is not None:
        payload["wifi_online"] = wifi_online
        payload["wifi_ssid"] = wifi_ssid if wifi_online else ""
    return post_json(base_url, f"/api/devices/{device_id}/status/serial", payload)


def handle_line(base_url: str, device_id: str, wifi_ssid: str, line: str, start_time: float, seq: int) -> int:
    """解析一行 STM32 串口日志，并将可识别的状态或遥测同步到后端。"""

    uptime_ms = int((time.monotonic() - start_time) * 1000)
    text = line.strip()
    if not text:
        return seq

    if "ESP WIFI OK" in text:
        publish_status(base_url, device_id, wifi_online=True, wifi_ssid=wifi_ssid, uptime_ms=uptime_ms)
        print(f"[serial-bridge] WiFi online: {wifi_ssid}")
        return seq
    if "ESP WIFI ERR" in text:
        publish_status(base_url, device_id, wifi_online=False, wifi_ssid="", uptime_ms=uptime_ms)
        print("[serial-bridge] WiFi offline")
        return seq

    wifi_match = WIFI_TOKEN_RE.search(text)
    if wifi_match:
        wifi_ok = wifi_match.group("wifi") == "OK"
        publish_status(base_url, device_id, wifi_online=wifi_ok, wifi_ssid=wifi_ssid if wifi_ok else "", uptime_ms=uptime_ms)

    vibration_fields = parse_vibration_fields(text)
    audio_fields = parse_audio_fields(text)

    match = TELEMETRY_RE.search(text)
    if match:
        seq += 1
        payload = {
            "seq": seq,
            "uptime_ms": uptime_ms,
            "temperature_c": float(match.group("temp")),
            "humidity_pct": float(match.group("hum")),
            "cpu_load_pct": float(match.group("cpu")),
            "fw_version": "",
            "mock": False,
        }
        payload.update(vibration_fields)
        payload.update(audio_fields)
        if post_json(base_url, f"/api/devices/{device_id}/telemetry/serial", payload):
            print(f"[serial-bridge] telemetry {payload['temperature_c']}C {payload['humidity_pct']}% CPU={payload['cpu_load_pct']}%")
        return seq

    match = DHT_ERROR_RE.search(text)
    if match:
        seq += 1
        payload = {
            "seq": seq,
            "uptime_ms": uptime_ms,
            "cpu_load_pct": float(match.group("cpu")),
            "fw_version": "",
            "mock": False,
        }
        payload.update(vibration_fields)
        payload.update(audio_fields)
        if post_json(base_url, f"/api/devices/{device_id}/telemetry/serial", payload):
            print(f"[serial-bridge] DHT error {match.group('err')} CPU={payload['cpu_load_pct']}%")
        return seq

    return seq


def main() -> int:
    parser = argparse.ArgumentParser(description="Bridge STM32 USART1 logs into the PC Web gateway backend.")
    parser.add_argument("--port", default="COM17")
    parser.add_argument("--baudrate", type=int, default=115200)
    parser.add_argument("--backend", default="http://127.0.0.1:8000")
    parser.add_argument("--device-id", default="F407_1")
    parser.add_argument("--wifi-ssid", default="YOUR_WIFI_SSID")
    args = parser.parse_args()

    if serial is None:
        print("pyserial is not installed. Run: pip install -r pc_gateway/backend/requirements.txt", file=sys.stderr)
        return 2

    seq = 0
    start_time = time.monotonic()
    try:
        with serial.Serial(args.port, args.baudrate, timeout=0.5) as port:
            print(f"[serial-bridge] listening {args.port} {args.baudrate}")
            publish_status(args.backend, args.device_id, wifi_online=None, wifi_ssid=args.wifi_ssid, uptime_ms=0)
            while True:
                raw = port.readline()
                if not raw:
                    continue
                line = raw.decode("utf-8", errors="replace")
                print(line.rstrip())
                seq = handle_line(args.backend, args.device_id, args.wifi_ssid, line, start_time, seq)
    except serial.SerialException as exc:
        print(f"[serial-bridge] serial open/read failed: {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
