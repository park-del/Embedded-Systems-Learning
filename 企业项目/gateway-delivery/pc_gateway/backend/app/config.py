from __future__ import annotations

import os
from pathlib import Path
from pydantic import BaseModel


class Settings(BaseModel):
    """集中管理 PC 平台运行参数，便于后续 STM32 实机接入时统一修改。"""

    project_root: Path = Path(__file__).resolve().parents[3]
    data_dir: Path = project_root / "pc_gateway" / "data"
    firmware_dir: Path = data_dir / "firmware"
    audio_dir: Path = data_dir / "audio"
    database_path: Path = data_dir / "gateway.sqlite3"
    mqtt_host: str = "127.0.0.1"
    mqtt_port: int = 1883
    # Client ID 必须在 Broker 内唯一；带项目后缀可避免旧工程后台抢占本实例连接。
    mqtt_client_id: str = "pc-gateway-backend-rtos"
    http_base_url: str = os.environ.get("GW_HTTP_BASE_URL", "http://127.0.0.1:8000")
    cors_origins: list[str] = [
        "http://127.0.0.1:5173",
        "http://localhost:5173",
    ]
    max_firmware_bytes: int = 1024 * 1024
    ota_target_default: str = "stm32f407zg"
    device_online_timeout_sec: int = 10
    telemetry_retention_hours: int = 24
    history_admin_token: str = os.environ.get("GW_HISTORY_ADMIN_TOKEN") or "123456"
    history_reference_bytes: int = int(os.environ.get("GW_HISTORY_REFERENCE_BYTES", str(5 * 1024**3)))
    history_maintenance_seconds: float = max(1.0, min(30.0, float(os.environ.get("GW_HISTORY_MAINTENANCE_SECONDS", "8"))))
    # 当前固件的 SRAM 快照和可靠上传闭环均按固定 10 秒录音验收。
    audio_allowed_durations_sec: list[int] = [10]
    audio_group_commit: bool = os.environ.get("GW_AUDIO_GROUP_COMMIT", "1") == "1"
    audio_group_packets: int = 8
    audio_group_delay_ms: int = 50
    # 队列无积压时直接持久化；关闭后恢复包数/定时提交。
    audio_group_flush_on_idle: bool = os.environ.get("GW_AUDIO_GROUP_FLUSH_ON_IDLE", "1") == "1"

    # MQTT 分包 OTA 参数，与设备端 V1 OTA 协议保持一致。
    ota_device_model: str = "STM32F407ZGT6"
    ota_chunk_size: int = 256
    ota_timeout_sec: float = 5.0
    ota_max_retries: int = 5
    ota_pump_interval_ms: int = 300
    # START/DATA/FINISH 通过统一 V3 命令 0x8010..0x8012 下发；
    # QUERY/CANCEL/INSTALL 暂沿用专用 OTA V1 控制帧，因为正式命令表未为它们分配编号。
    ota_v3_downlink_enabled: bool = os.environ.get("GW_OTA_V3_DOWNLINK", "1") != "0"


settings = Settings()
