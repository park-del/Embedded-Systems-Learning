"""Device diagnostics: reset bitmask and versioned persistent fault records."""
from __future__ import annotations

import re
from typing import Any

RESET_REASONS = ((1, "独立看门狗"), (2, "窗口看门狗"), (4, "软件复位"),
                 (8, "复位引脚"), (16, "上电/掉电复位"), (32, "低功耗复位"))
FAULT_EVENTS = {1: "启动/复位", 2: "任务心跳超时", 3: "WiFi 状态",
                4: "MQTT 状态", 5: "ESP 硬复位", 6: "任务栈不足", 7: "运行指标快照"}


def reset_reason_labels(reason: int) -> list[str]:
    labels = [label for bit, label in RESET_REASONS if reason & bit]
    if reason & ~63:
        labels.append(f"未知标志 0x{reason & ~63:X}")
    return labels or ["未捕获复位标志"]


def decode_fault_record(data: bytes, severity: int) -> dict[str, Any]:
    event_code = 0
    if data.startswith(b"F\x01") and len(data) >= 4:
        event_code = int.from_bytes(data[2:4], "big")
        data = data[4:]
    message = data.decode("utf-8", errors="replace").rstrip("\x00")
    reset = re.search(r"BOOT reset reason=0x([0-9A-Fa-f]+)", message)
    reason = int(reset.group(1), 16) if reset else None
    if reset and not event_code:
        event_code = 1
    return {"event_code": event_code, "event": FAULT_EVENTS.get(event_code, "设备日志"),
            "severity": severity, "message": message, "reset_reason": reason,
            "reset_labels": reset_reason_labels(reason) if reason is not None else []}
