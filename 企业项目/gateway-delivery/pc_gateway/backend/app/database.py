from __future__ import annotations

import json
import sqlite3
from contextlib import contextmanager
from datetime import datetime, timezone
from pathlib import Path
from typing import Any, Iterator

from .diagnostics import decode_fault_record, reset_reason_labels
from .history_gate import HistoryGate


def utc_now() -> str:
    """返回 ISO-8601 UTC 时间字符串，数据库和 WebSocket 统一使用该格式。"""

    return datetime.now(timezone.utc).isoformat()


class Database:
    """SQLite 数据访问层。

    后端 MQTT 回调、REST API 和测试都通过此类访问数据库，避免业务代码散落 SQL。
    每次操作使用独立连接，降低 MQTT 线程与 FastAPI 请求线程之间的共享状态风险。
    """

    def __init__(self, path: Path):
        self.path = path
        self.path.parent.mkdir(parents=True, exist_ok=True)
        self.history_gate = HistoryGate()

    @contextmanager
    def connect(self) -> Iterator[sqlite3.Connection]:
        with self.history_gate.lock:
            conn = sqlite3.connect(self.path, timeout=10.0)
            conn.row_factory = sqlite3.Row
            try:
                yield conn
                conn.commit()
            except BaseException:
                conn.rollback()
                raise
            finally:
                conn.close()

    def initialize(self) -> None:
        """创建阶段 A/B/C 需要的表和索引，重复执行安全。"""

        with self.connect() as conn:
            conn.executescript(
                """
                PRAGMA journal_mode=WAL;
                CREATE TABLE IF NOT EXISTS devices (
                    id TEXT PRIMARY KEY,
                    firmware_version TEXT NOT NULL DEFAULT '',
                    online INTEGER NOT NULL DEFAULT 0,
                    last_seen TEXT,
                    rssi INTEGER,
                    uptime_ms INTEGER NOT NULL DEFAULT 0,
                    mock INTEGER NOT NULL DEFAULT 0,
                    wifi_online INTEGER,
                    wifi_ssid TEXT NOT NULL DEFAULT ''
                );
                CREATE TABLE IF NOT EXISTS telemetry (
                    id INTEGER PRIMARY KEY AUTOINCREMENT,
                    device_id TEXT NOT NULL,
                    server_ts TEXT NOT NULL,
                    device_uptime_ms INTEGER NOT NULL,
                    temperature_c REAL,
                    humidity_pct REAL,
                    noise_raw INTEGER,
                    vibration_x_mg INTEGER,
                    vibration_y_mg INTEGER,
                    vibration_z_mg INTEGER,
                    noise_db REAL,
                    audio_rms_dbfs REAL,
                    audio_rms_pcm INTEGER,
                    audio_peak_pcm INTEGER,
                    audio_samples INTEGER,
                    audio_raw_nonzero INTEGER,
                    audio_left_nonzero INTEGER,
                    audio_right_nonzero INTEGER,
                    audio_slot TEXT,
                    audio_decode_variant INTEGER,
                    audio_i2s_error INTEGER,
                    cpu_load_pct REAL,
                    fw_version TEXT,
                    seq INTEGER,
                    mock INTEGER NOT NULL DEFAULT 0
                );
                CREATE INDEX IF NOT EXISTS idx_telemetry_device_ts
                    ON telemetry(device_id, server_ts);
                CREATE TABLE IF NOT EXISTS firmwares (
                    id INTEGER PRIMARY KEY AUTOINCREMENT,
                    version TEXT NOT NULL,
                    target TEXT NOT NULL,
                    size INTEGER NOT NULL,
                    sha256 TEXT NOT NULL UNIQUE,
                    signature TEXT,
                    path TEXT NOT NULL,
                    uploaded_at TEXT NOT NULL
                );
                CREATE TABLE IF NOT EXISTS ota_jobs (
                    request_id TEXT PRIMARY KEY,
                    device_id TEXT NOT NULL,
                    firmware_id INTEGER NOT NULL,
                    phase TEXT NOT NULL,
                    received_bytes INTEGER NOT NULL DEFAULT 0,
                    total_bytes INTEGER NOT NULL DEFAULT 0,
                    error_code TEXT NOT NULL DEFAULT '',
                    created_at TEXT NOT NULL,
                    updated_at TEXT NOT NULL,
                    confirmed_at TEXT
                );
                CREATE INDEX IF NOT EXISTS idx_ota_jobs_device
                    ON ota_jobs(device_id, updated_at);
                CREATE TABLE IF NOT EXISTS ota_events (
                    id INTEGER PRIMARY KEY AUTOINCREMENT,
                    request_id TEXT NOT NULL,
                    ts TEXT NOT NULL,
                    phase TEXT NOT NULL,
                    message TEXT NOT NULL,
                    payload TEXT NOT NULL DEFAULT '{}'
                );
                CREATE INDEX IF NOT EXISTS idx_ota_events_request
                    ON ota_events(request_id, id);
                CREATE TABLE IF NOT EXISTS audio_captures (
                    capture_id TEXT PRIMARY KEY,
                    device_id TEXT NOT NULL,
                    duration_sec INTEGER NOT NULL,
                    sample_rate_hz INTEGER NOT NULL,
                    sample_format TEXT NOT NULL,
                    channels INTEGER NOT NULL,
                    status TEXT NOT NULL,
                    mqtt_published INTEGER NOT NULL DEFAULT 0,
                    wav_path TEXT NOT NULL DEFAULT '',
                    pcm_bytes INTEGER NOT NULL DEFAULT 0,
                    error_message TEXT NOT NULL DEFAULT '',
                    created_at TEXT NOT NULL,
                    updated_at TEXT NOT NULL
                );
                CREATE INDEX IF NOT EXISTS idx_audio_captures_device
                    ON audio_captures(device_id, created_at);
                CREATE TABLE IF NOT EXISTS v3_records (
                    device_id TEXT NOT NULL,
                    command INTEGER NOT NULL,
                    object_id INTEGER NOT NULL,
                    packet_seq INTEGER NOT NULL DEFAULT 0,
                    record_type INTEGER NOT NULL DEFAULT 0,
                    device_timestamp_ms INTEGER NOT NULL DEFAULT 0,
                    flags INTEGER NOT NULL DEFAULT 0,
                    payload BLOB NOT NULL DEFAULT X'',
                    metadata_json TEXT NOT NULL DEFAULT '{}',
                    received_at TEXT NOT NULL,
                    PRIMARY KEY(device_id, command, object_id, packet_seq)
                );
                CREATE INDEX IF NOT EXISTS idx_v3_records_type_id
                    ON v3_records(device_id, record_type, object_id);
                CREATE INDEX IF NOT EXISTS idx_v3_faults_level
                    ON v3_records(device_id, command, record_type, flags, object_id);
                CREATE TABLE IF NOT EXISTS device_diagnostics (
                    device_id TEXT PRIMARY KEY,
                    payload_json TEXT NOT NULL,
                    received_at TEXT NOT NULL
                );
                CREATE TABLE IF NOT EXISTS storage_cleanup_jobs (
                    id TEXT PRIMARY KEY, state TEXT NOT NULL, manifest TEXT NOT NULL,
                    created_at TEXT NOT NULL, error TEXT NOT NULL DEFAULT ''
                );
                CREATE TABLE IF NOT EXISTS cleared_transfer_receipts (
                    device_id TEXT NOT NULL, command INTEGER NOT NULL,
                    object_id TEXT NOT NULL, packet_seq INTEGER NOT NULL DEFAULT 0,
                    digest TEXT NOT NULL, metadata_json TEXT NOT NULL DEFAULT '{}',
                    PRIMARY KEY(device_id, command, object_id, packet_seq)
                );
                """
            )
            self._ensure_column(conn, "audio_captures", "packet_started_at", "TEXT")
            self._ensure_column(conn, "audio_captures", "packet_last_received_at", "TEXT")
            self._ensure_column(conn, "audio_captures", "packet_elapsed_ms", "INTEGER")
            self._ensure_column(conn, "audio_captures", "packet_total", "INTEGER")
            self._ensure_column(conn, "audio_captures", "packet_seen_hex", "TEXT")
            self._ensure_column(conn, "audio_captures", "upload_started_at", "TEXT")
            self._ensure_column(conn, "audio_captures", "upload_completed_at", "TEXT")
            self._ensure_column(conn, "audio_captures", "upload_elapsed_ms", "INTEGER")
            self._ensure_column(conn, "devices", "wifi_online", "INTEGER")
            self._ensure_column(conn, "devices", "wifi_ssid", "TEXT NOT NULL DEFAULT ''")
            self._ensure_column(conn, "telemetry", "cpu_load_pct", "REAL")
            self._ensure_column(conn, "telemetry", "vibration_x_mg", "INTEGER")
            self._ensure_column(conn, "telemetry", "vibration_y_mg", "INTEGER")
            self._ensure_column(conn, "telemetry", "vibration_z_mg", "INTEGER")
            self._ensure_column(conn, "telemetry", "audio_rms_dbfs", "REAL")
            # ---- MQTT 分包 OTA 作业（设计书第 9 章）----
            # 这些列让"后端重启后继续未完成的作业"成为可能：transfer_id/chunk_size
            # 与 firmware_id 一起足以重建发送端会话，next_seq/committed_offset
            # 则记录了上次的可信进度（设备侧也会再报一次，两边以设备为准）。
            self._ensure_column(conn, "ota_jobs", "transfer_id", "INTEGER NOT NULL DEFAULT 0")
            self._ensure_column(conn, "ota_jobs", "chunk_size", "INTEGER NOT NULL DEFAULT 256")
            self._ensure_column(conn, "ota_jobs", "stage", "TEXT NOT NULL DEFAULT ''")
            self._ensure_column(conn, "ota_jobs", "message", "TEXT NOT NULL DEFAULT ''")
            self._ensure_column(conn, "ota_jobs", "next_seq", "INTEGER NOT NULL DEFAULT 0")
            self._ensure_column(conn, "ota_jobs", "stats_json", "TEXT NOT NULL DEFAULT '{}'")
            self._ensure_column(conn, "ota_jobs", "paused", "INTEGER NOT NULL DEFAULT 0")
            self._ensure_column(conn, "telemetry", "audio_rms_pcm", "INTEGER")
            self._ensure_column(conn, "telemetry", "audio_peak_pcm", "INTEGER")
            self._ensure_column(conn, "telemetry", "audio_samples", "INTEGER")
            self._ensure_column(conn, "telemetry", "audio_raw_nonzero", "INTEGER")
            self._ensure_column(conn, "telemetry", "audio_left_nonzero", "INTEGER")
            self._ensure_column(conn, "telemetry", "audio_right_nonzero", "INTEGER")
            self._ensure_column(conn, "telemetry", "audio_slot", "TEXT")
            self._ensure_column(conn, "telemetry", "audio_decode_variant", "INTEGER")
            self._ensure_column(conn, "telemetry", "audio_i2s_error", "INTEGER")

    def insert_v3_record(
        self,
        *,
        device_id: str,
        command: int,
        object_id: int,
        packet_seq: int = 0,
        record_type: int = 0,
        device_timestamp_ms: int = 0,
        flags: int = 0,
        payload: bytes = b"",
        metadata: dict[str, Any] | None = None,
    ) -> tuple[dict[str, Any], bool]:
        """Durably insert one idempotent V3 record before the MQTT ACK is sent."""

        now = utc_now()
        metadata_json = json.dumps(metadata or {}, ensure_ascii=False, separators=(",", ":"))
        with self.connect() as conn:
            cursor = conn.execute(
                """
                INSERT OR IGNORE INTO v3_records(
                    device_id, command, object_id, packet_seq, record_type,
                    device_timestamp_ms, flags, payload, metadata_json, received_at
                ) VALUES(?, ?, ?, ?, ?, ?, ?, ?, ?, ?)
                """,
                (device_id, command, object_id, packet_seq, record_type,
                 device_timestamp_ms, flags, sqlite3.Binary(payload), metadata_json, now),
            )
            inserted = cursor.rowcount == 1
            row = conn.execute(
                """
                SELECT * FROM v3_records
                WHERE device_id = ? AND command = ? AND object_id = ? AND packet_seq = ?
                """,
                (device_id, command, object_id, packet_seq),
            ).fetchone()
        if row is None:
            raise RuntimeError("V3 record insert did not produce a row")
        result = dict(row)
        result["payload"] = bytes(result["payload"])
        result["metadata"] = json.loads(result.pop("metadata_json") or "{}")
        return result, inserted

    def save_diagnostics(self, device_id: str, values: dict[str, Any], *,
                         registration: bool = False) -> dict[str, Any]:
        now = utc_now()
        with self.connect() as conn:
            previous = conn.execute("SELECT * FROM device_diagnostics WHERE device_id=?",
                                    (device_id,)).fetchone()
            payload = dict(values)
            if registration and previous:
                old = json.loads(previous["payload_json"])
                if old.get("boot_id") == values.get("boot_id"):
                    payload = {**old, **values}
                    # A reconnect registration must not make old resource gauges look fresh.
                    now = previous["received_at"]
            conn.execute(
                "INSERT INTO device_diagnostics VALUES(?, ?, ?) "
                "ON CONFLICT(device_id) DO UPDATE SET payload_json=excluded.payload_json, "
                "received_at=excluded.received_at",
                (device_id, json.dumps(payload, separators=(",", ":")), now),
            )
        return self._diagnostics_result(device_id, payload, now)

    @staticmethod
    def _diagnostics_result(device_id: str, payload: dict[str, Any],
                             received_at: str) -> dict[str, Any]:
        return {**payload, "device_id": device_id, "received_at": received_at,
                "reset_labels": reset_reason_labels(int(payload["reset_reason"]))
                if "reset_reason" in payload else []}

    def get_diagnostics(self, device_id: str) -> dict[str, Any] | None:
        with self.connect() as conn:
            row = conn.execute("SELECT * FROM device_diagnostics WHERE device_id=?",
                               (device_id,)).fetchone()
        if row is None:
            return None
        return self._diagnostics_result(device_id, json.loads(row["payload_json"]), row["received_at"])

    def list_fault_logs(self, device_id: str, page: int = 1, page_size: int = 20,
                         severity: int | None = None) -> dict[str, Any]:
        where = "device_id=? AND command=32781 AND record_type=5"
        args: list[Any] = [device_id]
        if severity is not None:
            where += " AND flags=?"
            args.append(severity)
        with self.connect() as conn:
            total = int(conn.execute(f"SELECT COUNT(*) FROM v3_records WHERE {where}", args).fetchone()[0])
            rows = conn.execute(
                f"SELECT * FROM v3_records WHERE {where} ORDER BY object_id DESC LIMIT ? OFFSET ?",
                (*args, page_size, (page - 1) * page_size),
            ).fetchall()
        items = [{"record_id": row["object_id"], "device_uptime_ms": row["device_timestamp_ms"],
                  "received_at": row["received_at"],
                  **decode_fault_record(bytes(row["payload"]), int(row["flags"]))} for row in rows]
        return {"items": items, "total": total, "page": page, "page_size": page_size}

    def list_v3_object_records(self, device_id: str, command: int,
                               object_id: int) -> list[dict[str, Any]]:
        with self.connect() as conn:
            rows = conn.execute(
                """
                SELECT * FROM v3_records
                WHERE device_id = ? AND command = ? AND object_id = ?
                ORDER BY packet_seq ASC
                """,
                (device_id, command, object_id),
            ).fetchall()
        result: list[dict[str, Any]] = []
        for row in rows:
            item = dict(row)
            item["payload"] = bytes(item["payload"])
            item["metadata"] = json.loads(item.pop("metadata_json") or "{}")
            result.append(item)
        return result

    def list_v3_records(self, device_id: str, command: int,
                        limit: int = 100) -> list[dict[str, Any]]:
        """按接收时间倒序读取一类 V3 业务记录。"""

        safe_limit = max(1, min(int(limit), 500))
        with self.connect() as conn:
            rows = conn.execute(
                """
                SELECT * FROM v3_records
                WHERE device_id = ? AND command = ?
                ORDER BY received_at DESC, object_id DESC
                LIMIT ?
                """,
                (device_id, command, safe_limit),
            ).fetchall()
        result: list[dict[str, Any]] = []
        for row in rows:
            item = dict(row)
            item["payload"] = bytes(item["payload"])
            item["metadata"] = json.loads(item.pop("metadata_json") or "{}")
            result.append(item)
        return result

    def get_v3_confirmed_record_id(self, device_id: str, record_type: int) -> int:
        with self.connect() as conn:
            row = conn.execute(
                """
                SELECT COALESCE(MAX(object_id), 0) AS confirmed_record_id
                FROM v3_records
                WHERE device_id = ? AND record_type = ?
                """,
                (device_id, record_type),
            ).fetchone()
        return int(row["confirmed_record_id"] if row else 0)

    def get_v3_offline_progress(self, device_id: str, record_type: int,
                                first_record_id: int,
                                record_count: int) -> tuple[int, int]:
        """Return the contiguous ACK cursor and number of absent records.

        A maximum record id is not a safe replay cursor: record 102 may already be
        committed while record 101 is still missing.  The device may discard only
        the contiguous prefix beginning at ``first_record_id``.
        """

        if record_count <= 0:
            return max(0, first_record_id - 1), 0
        last_record_id = first_record_id + record_count - 1
        with self.connect() as conn:
            rows = conn.execute(
                """
                SELECT DISTINCT object_id
                FROM v3_records
                WHERE device_id = ? AND record_type = ?
                  AND object_id BETWEEN ? AND ?
                ORDER BY object_id ASC
                """,
                (device_id, record_type, first_record_id, last_record_id),
            ).fetchall()
        present = {int(row["object_id"]) for row in rows}
        with self.connect() as conn:
            receipts = conn.execute('''SELECT object_id FROM cleared_transfer_receipts
                WHERE device_id=? AND command=32781 AND json_extract(metadata_json, '$.record_type')=?
                AND CAST(object_id AS INTEGER) BETWEEN ? AND ?''',
                (device_id, record_type, first_record_id, last_record_id)).fetchall()
        present.update(int(row['object_id']) for row in receipts)
        confirmed = first_record_id - 1
        for record_id in range(first_record_id, last_record_id + 1):
            if record_id not in present:
                break
            confirmed = record_id
        return max(0, confirmed), record_count - len(present)

    def create_audio_capture(
        self,
        *,
        capture_id: str,
        device_id: str,
        duration_sec: int,
        sample_rate_hz: int = 16000,
        sample_format: str = "PCM_S16_BE",
        channels: int = 1,
        mqtt_published: bool = False,
    ) -> dict[str, Any]:
        """创建一次水音采集会话。

        Web 端创建采集会话后，等待设备按 V3 `0x800A/0x800B` 或调试接口回传
        PCM16 分包。后台只在 PCM 分包齐全后生成 WAV，并把路径写入 `wav_path`。
        """

        now = utc_now()
        with self.connect() as conn:
            conn.execute(
                """
                INSERT INTO audio_captures(
                    capture_id, device_id, duration_sec, sample_rate_hz, sample_format,
                    channels, status, mqtt_published, created_at, updated_at
                )
                VALUES(?, ?, ?, ?, ?, ?, 'REQUESTED', ?, ?, ?)
                """,
                (
                    capture_id,
                    device_id,
                    duration_sec,
                    sample_rate_hz,
                    sample_format,
                    channels,
                    int(mqtt_published),
                    now,
                    now,
                ),
            )
            row = conn.execute("SELECT * FROM audio_captures WHERE capture_id = ?", (capture_id,)).fetchone()
        return dict(row)

    def update_audio_capture_status(
        self,
        capture_id: str,
        *,
        status: str,
        wav_path: Path | None = None,
        pcm_bytes: int | None = None,
        error_message: str = "",
        packet_timing: tuple[int, int, str] | None = None,
        reset_packet_timing: bool = False,
    ) -> dict[str, Any] | None:
        with self.connect() as conn:
            existing = conn.execute("SELECT * FROM audio_captures WHERE capture_id = ?", (capture_id,)).fetchone()
            if not existing:
                return None
            now = utc_now()
            started = existing["upload_started_at"]
            completed = existing["upload_completed_at"]
            elapsed = existing["upload_elapsed_ms"]
            # 首个 PCM 分包保存完成后开始；旧的上传中记录不伪造起点。
            if (started is None and status in {"UPLOADING", "RECORDING"}
                    and existing["status"] in {"REQUESTED", "ACCEPTED", "CAPTURING", "RECORDED"}):
                started = now
            # 重复结束帧或状态更新不能延长已完成录音的耗时。
            if status == "READY" and started and completed is None:
                completed = now
                delta = (datetime.fromisoformat(completed) - datetime.fromisoformat(started)).total_seconds()
                elapsed = round(delta * 1000) if delta >= 0 else None
            packet_start = existing["packet_started_at"]
            packet_last = existing["packet_last_received_at"]
            packet_ms = existing["packet_elapsed_ms"]
            packet_total = existing["packet_total"]
            seen_hex = existing["packet_seen_hex"]
            if reset_packet_timing and existing["status"] != "READY":
                packet_start = packet_last = packet_ms = packet_total = seen_hex = None
            if packet_timing is not None:
                seq, total, received_at = packet_timing
                if not (0 <= seq < total <= 65535):
                    raise ValueError("invalid packet timing geometry")
                if packet_total is not None and packet_total != total:
                    raise ValueError("packet timing geometry changed without restart")
                packet_total = total
                seen = int(seen_hex or "0", 16)
                if packet_ms is None and not (seen & (1 << seq)):
                    # 使用解析前记录的接收时间；保存文件、WAV 和结束 ACK 不计入终点。
                    packet_start = packet_start or received_at
                    packet_last = received_at
                    seen |= 1 << seq
                    seen_hex = format(seen, "x")
                    if seen == (1 << total) - 1:
                        delta = (datetime.fromisoformat(packet_last) - datetime.fromisoformat(packet_start)).total_seconds()
                        packet_ms = round(delta * 1000) if delta >= 0 else None
            conn.execute(
                """
                UPDATE audio_captures SET
                    status = ?,
                    wav_path = CASE WHEN ? != '' THEN ? ELSE wav_path END,
                    pcm_bytes = CASE WHEN ? >= 0 THEN ? ELSE pcm_bytes END,
                    error_message = ?,
                    updated_at = ?,
                    upload_started_at = ?, upload_completed_at = ?, upload_elapsed_ms = ?,
                    packet_started_at = ?, packet_last_received_at = ?, packet_elapsed_ms = ?,
                    packet_total = ?, packet_seen_hex = ?
                WHERE capture_id = ?
                """,
                (
                    status,
                    "" if wav_path is None else str(wav_path),
                    "" if wav_path is None else str(wav_path),
                    -1 if pcm_bytes is None else int(pcm_bytes),
                    -1 if pcm_bytes is None else int(pcm_bytes),
                    error_message,
                    now,
                    started, completed, elapsed,
                    packet_start, packet_last, packet_ms, packet_total, seen_hex,
                    capture_id,
                ),
            )
            row = conn.execute("SELECT * FROM audio_captures WHERE capture_id = ?", (capture_id,)).fetchone()
        return dict(row)

    def set_audio_capture_published(self, capture_id: str, published: bool) -> dict[str, Any] | None:
        with self.connect() as conn:
            conn.execute(
                "UPDATE audio_captures SET mqtt_published = ?, updated_at = ? WHERE capture_id = ?",
                (int(published), utc_now(), capture_id),
            )
            row = conn.execute("SELECT * FROM audio_captures WHERE capture_id = ?", (capture_id,)).fetchone()
        return dict(row) if row else None

    def get_audio_capture(self, capture_id: str) -> dict[str, Any] | None:
        with self.connect() as conn:
            row = conn.execute("SELECT * FROM audio_captures WHERE capture_id = ?", (capture_id,)).fetchone()
        return dict(row) if row else None

    def list_audio_captures(self, device_id: str, limit: int = 20) -> list[dict[str, Any]]:
        safe_limit = max(1, min(limit, 100))
        with self.connect() as conn:
            rows = conn.execute(
                """
                SELECT * FROM audio_captures
                WHERE device_id = ?
                ORDER BY created_at DESC
                LIMIT ?
                """,
                (device_id, safe_limit),
            ).fetchall()
        return self._rows(rows)

    def fail_stale_audio_captures(self, device_id: str, cutoff_iso: str) -> int:
        """结束长期没有 PCM 进展的会话，避免页面永久显示“等待 PCM”。"""

        now = utc_now()
        with self.connect() as conn:
            cursor = conn.execute(
                """
                UPDATE audio_captures
                SET status = 'FAILED',
                    error_message = '采集或上传超时，设备未返回完整 PCM',
                    updated_at = ?
                WHERE device_id = ?
                  AND status IN ('REQUESTED', 'CAPTURING', 'UPLOADING')
                  AND updated_at < ?
                """,
                (now, device_id, cutoff_iso),
            )
        return int(cursor.rowcount)

    def purge_old_telemetry(self, cutoff_iso: str) -> int:
        """删除超过保留期限的遥测记录，避免 PC 长期运行后数据库无限增长。"""

        with self.connect() as conn:
            cur = conn.execute("DELETE FROM telemetry WHERE server_ts < ?", (cutoff_iso,))
        return int(cur.rowcount if cur.rowcount is not None else 0)

    @staticmethod
    def _ensure_column(conn: sqlite3.Connection, table: str, column: str, ddl: str) -> None:
        """兼容旧 SQLite 数据库文件，缺失列时执行轻量迁移。"""

        rows = conn.execute(f"PRAGMA table_info({table})").fetchall()
        if not any(row["name"] == column for row in rows):
            conn.execute(f"ALTER TABLE {table} ADD COLUMN {column} {ddl}")

    @staticmethod
    def _rows(rows: list[sqlite3.Row]) -> list[dict[str, Any]]:
        return [dict(row) for row in rows]

    def upsert_device(
        self,
        device_id: str,
        *,
        firmware_version: str = "",
        online: bool = True,
        rssi: int | None = None,
        uptime_ms: int = 0,
        mock: bool = False,
        wifi_online: bool | None = None,
        wifi_ssid: str = "",
    ) -> dict[str, Any]:
        now = utc_now()
        with self.connect() as conn:
            conn.execute(
                """
                INSERT INTO devices(id, firmware_version, online, last_seen, rssi, uptime_ms, mock, wifi_online, wifi_ssid)
                VALUES(?, ?, ?, ?, ?, ?, ?, ?, ?)
                ON CONFLICT(id) DO UPDATE SET
                    firmware_version = CASE
                        WHEN excluded.firmware_version != '' THEN excluded.firmware_version
                        ELSE devices.firmware_version
                    END,
                    online = excluded.online,
                    last_seen = excluded.last_seen,
                    rssi = COALESCE(excluded.rssi, devices.rssi),
                    uptime_ms = excluded.uptime_ms,
                    mock = excluded.mock,
                    wifi_online = COALESCE(excluded.wifi_online, devices.wifi_online),
                    wifi_ssid = CASE
                        WHEN excluded.wifi_ssid != '' THEN excluded.wifi_ssid
                        ELSE devices.wifi_ssid
                    END
                """,
                (
                    device_id,
                    firmware_version,
                    int(online),
                    now,
                    rssi,
                    uptime_ms,
                    int(mock),
                    None if wifi_online is None else int(wifi_online),
                    wifi_ssid,
                ),
            )
            row = conn.execute("SELECT * FROM devices WHERE id = ?", (device_id,)).fetchone()
        return dict(row)

    def insert_telemetry(self, payload: dict[str, Any], *, mock: bool = False) -> dict[str, Any]:
        device_id = str(payload["device_id"])
        uptime_ms = int(payload.get("uptime_ms", payload.get("device_uptime_ms", 0)))
        fw_version = str(payload.get("fw_version", ""))
        self.upsert_device(
            device_id,
            firmware_version=fw_version,
            online=True,
            rssi=payload.get("rssi"),
            uptime_ms=uptime_ms,
            mock=mock,
            # 能通过 MQTT 收到遥测，本身就是设备 Wi-Fi 链路在线的强证据。
            # 不应等待低频 status 包才恢复页面右上角的 Wi-Fi 状态。
            wifi_online=True,
        )
        with self.connect() as conn:
            cur = conn.execute(
                """
                INSERT INTO telemetry(
                    device_id, server_ts, device_uptime_ms, temperature_c, humidity_pct,
                    noise_raw, vibration_x_mg, vibration_y_mg, vibration_z_mg,
                    noise_db, audio_rms_dbfs, audio_rms_pcm, audio_peak_pcm, audio_samples,
                    audio_raw_nonzero, audio_left_nonzero, audio_right_nonzero, audio_slot,
                    audio_decode_variant, audio_i2s_error, cpu_load_pct, fw_version, seq, mock
                )
                VALUES(?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)
                """,
                (
                    device_id,
                    utc_now(),
                    uptime_ms,
                    payload.get("temperature_c"),
                    payload.get("humidity_pct"),
                    payload.get("noise_raw"),
                    payload.get("vibration_x_mg"),
                    payload.get("vibration_y_mg"),
                    payload.get("vibration_z_mg"),
                    payload.get("noise_db"),
                    payload.get("audio_rms_dbfs"),
                    payload.get("audio_rms_pcm"),
                    payload.get("audio_peak_pcm"),
                    payload.get("audio_samples"),
                    payload.get("audio_raw_nonzero"),
                    payload.get("audio_left_nonzero"),
                    payload.get("audio_right_nonzero"),
                    payload.get("audio_slot"),
                    payload.get("audio_decode_variant"),
                    payload.get("audio_i2s_error"),
                    payload.get("cpu_load_pct"),
                    fw_version,
                    payload.get("seq"),
                    int(mock or bool(payload.get("mock", False))),
                ),
            )
            row = conn.execute("SELECT * FROM telemetry WHERE id = ?", (cur.lastrowid,)).fetchone()
        return dict(row)

    def list_devices(self) -> list[dict[str, Any]]:
        with self.connect() as conn:
            rows = conn.execute("SELECT * FROM devices ORDER BY last_seen DESC NULLS LAST").fetchall()
        return self._rows(rows)

    def get_device(self, device_id: str) -> dict[str, Any] | None:
        with self.connect() as conn:
            row = conn.execute("SELECT * FROM devices WHERE id = ?", (device_id,)).fetchone()
        return dict(row) if row else None

    def list_telemetry(self, device_id: str, limit: int = 200, since_iso: str | None = None) -> list[dict[str, Any]]:
        """按设备读取遥测历史。

        默认接口仍用于主页小窗口实时曲线；详情页会传入 `since_iso` 拉取最多
        24 小时窗口。上限 50000 条覆盖当前串口约 2 秒一帧时 24 小时数据量，
        同时避免异常请求一次性拖垮 PC 端内存。
        """

        safe_limit = max(1, min(limit, 50000))
        with self.connect() as conn:
            if since_iso:
                rows = conn.execute(
                    """
                    SELECT * FROM telemetry
                    WHERE device_id = ? AND server_ts >= ?
                    ORDER BY id DESC
                    LIMIT ?
                    """,
                    (device_id, since_iso, safe_limit),
                ).fetchall()
            else:
                rows = conn.execute(
                    """
                    SELECT * FROM telemetry
                    WHERE device_id = ?
                    ORDER BY id DESC
                    LIMIT ?
                    """,
                    (device_id, safe_limit),
                ).fetchall()
        return list(reversed(self._rows(rows)))

    def insert_firmware(
        self,
        *,
        version: str,
        target: str,
        size: int,
        sha256: str,
        path: Path,
        signature: str = "",
    ) -> dict[str, Any]:
        with self.connect() as conn:
            cur = conn.execute(
                """
                INSERT INTO firmwares(version, target, size, sha256, signature, path, uploaded_at)
                VALUES(?, ?, ?, ?, ?, ?, ?)
                """,
                (version, target, size, sha256, signature, str(path), utc_now()),
            )
            row = conn.execute("SELECT * FROM firmwares WHERE id = ?", (cur.lastrowid,)).fetchone()
        return dict(row)

    def list_firmwares(self) -> list[dict[str, Any]]:
        with self.connect() as conn:
            rows = conn.execute("SELECT * FROM firmwares ORDER BY id DESC").fetchall()
        return self._rows(rows)

    def get_firmware(self, firmware_id: int) -> dict[str, Any] | None:
        with self.connect() as conn:
            row = conn.execute("SELECT * FROM firmwares WHERE id = ?", (firmware_id,)).fetchone()
        return dict(row) if row else None

    def create_ota_job(
        self,
        *,
        request_id: str,
        device_id: str,
        firmware_id: int,
        total_bytes: int,
    ) -> dict[str, Any]:
        now = utc_now()
        with self.connect() as conn:
            conn.execute(
                """
                INSERT INTO ota_jobs(
                    request_id, device_id, firmware_id, phase, received_bytes,
                    total_bytes, error_code, created_at, updated_at
                )
                VALUES(?, ?, ?, 'REQUESTED', 0, ?, '', ?, ?)
                """,
                (request_id, device_id, firmware_id, total_bytes, now, now),
            )
            self._insert_ota_event_conn(conn, request_id, "REQUESTED", "后端已创建 OTA 任务", {})
            row = conn.execute("SELECT * FROM ota_jobs WHERE request_id = ?", (request_id,)).fetchone()
        return dict(row)

    def update_ota_job(self, request_id: str, phase: str, payload: dict[str, Any]) -> dict[str, Any] | None:
        received = int(payload.get("received_bytes", 0) or 0)
        total = int(payload.get("total_bytes", 0) or 0)
        error_code = str(payload.get("error_code", "") or "")
        confirmed_at = utc_now() if phase == "SUCCESS" else None
        with self.connect() as conn:
            existing = conn.execute("SELECT * FROM ota_jobs WHERE request_id = ?", (request_id,)).fetchone()
            if not existing:
                return None
            conn.execute(
                """
                UPDATE ota_jobs SET
                    phase = ?,
                    received_bytes = CASE WHEN ? > 0 THEN ? ELSE received_bytes END,
                    total_bytes = CASE WHEN ? > 0 THEN ? ELSE total_bytes END,
                    error_code = ?,
                    updated_at = ?,
                    confirmed_at = COALESCE(?, confirmed_at)
                WHERE request_id = ?
                """,
                (phase, received, received, total, total, error_code, utc_now(), confirmed_at, request_id),
            )
            self._insert_ota_event_conn(conn, request_id, phase, payload.get("message", phase), payload)
            row = conn.execute("SELECT * FROM ota_jobs WHERE request_id = ?", (request_id,)).fetchone()
        return dict(row)

    def get_ota_job(self, request_id: str) -> dict[str, Any] | None:
        with self.connect() as conn:
            row = conn.execute("SELECT * FROM ota_jobs WHERE request_id = ?", (request_id,)).fetchone()
        return dict(row) if row else None

    def list_ota_jobs(self, device_id: str | None = None, limit: int = 50) -> list[dict[str, Any]]:
        """列出 OTA 作业，最近更新的在前。"""

        with self.connect() as conn:
            if device_id is None:
                rows = conn.execute(
                    "SELECT * FROM ota_jobs ORDER BY updated_at DESC LIMIT ?", (limit,)
                ).fetchall()
            else:
                rows = conn.execute(
                    "SELECT * FROM ota_jobs WHERE device_id = ? ORDER BY updated_at DESC LIMIT ?",
                    (device_id, limit),
                ).fetchall()
        return self._rows(rows)

    def create_ota_job_full(
        self,
        *,
        request_id: str,
        device_id: str,
        firmware_id: int,
        total_bytes: int,
        transfer_id: int,
        chunk_size: int,
        phase: str,
        stage: str,
        message: str,
    ) -> dict[str, Any]:
        """创建 MQTT 分包 OTA 作业（含会话重建所需的全部字段）。"""

        now = utc_now()
        with self.connect() as conn:
            conn.execute(
                """
                INSERT INTO ota_jobs(
                    request_id, device_id, firmware_id, phase, received_bytes,
                    total_bytes, error_code, created_at, updated_at,
                    transfer_id, chunk_size, stage, message, next_seq, stats_json, paused
                )
                VALUES(?, ?, ?, ?, 0, ?, '', ?, ?, ?, ?, ?, ?, 0, '{}', 0)
                """,
                (
                    request_id, device_id, firmware_id, phase, total_bytes,
                    now, now, transfer_id, chunk_size, stage, message,
                ),
            )
            self._insert_ota_event_conn(conn, request_id, phase, message, {})
            row = conn.execute("SELECT * FROM ota_jobs WHERE request_id = ?", (request_id,)).fetchone()
        return dict(row)

    def update_ota_progress(
        self,
        request_id: str,
        *,
        phase: str,
        stage: str,
        message: str,
        received_bytes: int,
        next_seq: int,
        error_code: int = 0,
        stats: dict[str, Any] | None = None,
        paused: bool = False,
        event: str | None = None,
    ) -> dict[str, Any] | None:
        """更新作业进度。

        刻意与 `update_ota_job` 分开：后者每调一次就写一条 ota_events。分包传输
        每收到一个 ACK 都会推进进度，若每次都记事件，一份 74 KiB 固件会产生上百条
        噪声日志。这里只在调用方明确给出 ``event``（即阶段真正发生变化）时记事件。
        """

        with self.connect() as conn:
            existing = conn.execute(
                "SELECT * FROM ota_jobs WHERE request_id = ?", (request_id,)
            ).fetchone()
            if not existing:
                return None
            confirmed_at = utc_now() if phase == "SUCCESS" else None
            conn.execute(
                """
                UPDATE ota_jobs SET
                    phase = ?, stage = ?, message = ?,
                    received_bytes = ?, next_seq = ?, error_code = ?,
                    stats_json = ?, paused = ?, updated_at = ?,
                    confirmed_at = COALESCE(?, confirmed_at)
                WHERE request_id = ?
                """,
                (
                    phase, stage, message, int(received_bytes), int(next_seq),
                    int(error_code), json.dumps(stats or {}, ensure_ascii=False),
                    1 if paused else 0, utc_now(), confirmed_at, request_id,
                ),
            )
            if event is not None:
                self._insert_ota_event_conn(conn, request_id, phase, event, stats or {})
            row = conn.execute("SELECT * FROM ota_jobs WHERE request_id = ?", (request_id,)).fetchone()
        return dict(row)

    def list_active_ota_jobs(self) -> list[dict[str, Any]]:
        """列出未结束的作业，供后端重启后重建发送端会话。"""

        with self.connect() as conn:
            rows = conn.execute(
                """
                SELECT * FROM ota_jobs
                WHERE phase NOT IN ('SUCCESS', 'FAILED', 'CANCELLED')
                ORDER BY updated_at ASC
                """
            ).fetchall()
        return self._rows(rows)

    def list_ota_events(self, request_id: str) -> list[dict[str, Any]]:
        with self.connect() as conn:
            rows = conn.execute(
                "SELECT * FROM ota_events WHERE request_id = ? ORDER BY id ASC",
                (request_id,),
            ).fetchall()
        return self._rows(rows)

    @staticmethod
    def _insert_ota_event_conn(
        conn: sqlite3.Connection,
        request_id: str,
        phase: str,
        message: str,
        payload: dict[str, Any],
    ) -> None:
        conn.execute(
            """
            INSERT INTO ota_events(request_id, ts, phase, message, payload)
            VALUES(?, ?, ?, ?, ?)
            """,
            (request_id, utc_now(), phase, message, json.dumps(payload, ensure_ascii=False)),
        )
