from __future__ import annotations

import base64
import os
import shutil
import struct
import wave
import zlib
from pathlib import Path
from typing import Any

from .config import Settings


class AudioChunkError(ValueError):
    """水音 PCM 分包格式错误。"""


def verify_ready_pcm_chunk(capture, seq, total, data):
    """Validate a replay against durable WAV without demoting an already READY capture."""
    size = int(capture['pcm_bytes'])
    stride = len(data) if seq < total - 1 or total == 1 else (size - len(data)) // (total - 1)
    known_total = capture.get('packet_total')
    if (known_total is not None and total != known_total) or stride <= 0 or (total - 1) * stride >= size or total * stride < size:
        raise AudioChunkError('READY capture geometry conflict')
    if not 0 <= seq < total or len(data) != min(stride, size - seq * stride):
        raise AudioChunkError('invalid READY chunk offset')
    with wave.open(capture['wav_path'], 'rb') as wav:
        wav.setpos(seq * stride // 2)
        expected = wav.readframes(len(data) // 2)
    # WAV is little endian; V3 audio chunks are PCM_S16_BE.
    expected_be = bytearray(expected)
    expected_be[0::2], expected_be[1::2] = expected[1::2], expected[0::2]
    if bytes(expected_be) != data:
        raise AudioChunkError(f'conflicting duplicate chunk {seq}')


def read_wav_envelope(path: Path, points: int = 1200) -> dict[str, Any]:
    """读取 PCM16 WAV，并生成浏览器绘图用的 min/max 包络。

    返回的是原始录音的降采样包络，而不是 RMS 趋势的近似波形。每个时间桶保留
    正、负峰值，因此短促冲击不会因简单抽点而消失。
    """

    safe_points = max(100, min(int(points), 2400))
    with wave.open(str(path), "rb") as wav_file:
        channels = wav_file.getnchannels()
        sample_width = wav_file.getsampwidth()
        sample_rate_hz = wav_file.getframerate()
        frame_count = wav_file.getnframes()
        if sample_width != 2 or channels not in {1, 2}:
            raise AudioChunkError("waveform requires PCM16 mono or stereo WAV")
        raw = wav_file.readframes(frame_count)

    if frame_count <= 0:
        raise AudioChunkError("empty WAV")
    values = struct.unpack(f"<{frame_count * channels}h", raw)
    mono = values[::channels]
    bucket_size = max(1, (frame_count + safe_points - 1) // safe_points)
    times_ms: list[float] = []
    minimum: list[float] = []
    maximum: list[float] = []
    for start in range(0, frame_count, bucket_size):
        bucket = mono[start:min(frame_count, start + bucket_size)]
        times_ms.append(round((start * 1000.0) / sample_rate_hz, 2))
        minimum.append(round(min(bucket) / 32768.0, 5))
        maximum.append(round(max(bucket) / 32768.0, 5))
    return {
        "sample_rate_hz": sample_rate_hz,
        "frame_count": frame_count,
        "duration_sec": round(frame_count / sample_rate_hz, 3),
        "times_ms": times_ms,
        "minimum": minimum,
        "maximum": maximum,
    }


def decode_pcm_chunk_b64(payload: dict[str, Any]) -> bytes:
    """解码设备上传的 PCM 分包。

    设备通过 MQTT/HTTP 发送 JSON 时，二进制 PCM 必须使用 base64 放在
    `data_b64` 字段中。这里不接受 RMS、dBFS 或其他统计值生成音频，避免把
    诊断曲线伪装成真实录音。
    """

    data_b64 = payload.get("data_b64")
    if not isinstance(data_b64, str) or not data_b64:
        raise AudioChunkError("missing data_b64")
    try:
        data = base64.b64decode(data_b64, validate=True)
    except Exception as exc:  # noqa: BLE001 - convert to protocol error
        raise AudioChunkError("invalid base64 pcm chunk") from exc
    if not data:
        raise AudioChunkError("empty pcm chunk")
    if len(data) % 2 != 0:
        raise AudioChunkError("pcm16 chunk length must be even")
    return data


def save_pcm_chunk(settings: Settings, capture_id: str, seq: int, data: bytes) -> Path:
    """保存单个 PCM 分包，文件名使用序号保证后续按顺序重组。"""

    if seq < 0:
        raise AudioChunkError("chunk seq must be >= 0")
    if len(data) > 64 * 1024:
        raise AudioChunkError("pcm chunk exceeds 64 KiB")
    chunk_dir = settings.audio_dir / f"{capture_id}_chunks"
    chunk_dir.mkdir(parents=True, exist_ok=True)
    path = chunk_dir / f"{seq:06d}.pcm"
    if path.exists():
        if path.read_bytes() != data:
            raise AudioChunkError(f"conflicting duplicate chunk {seq}")
        return path
    temporary = path.with_suffix(".tmp")
    with temporary.open("wb") as chunk_file:
        chunk_file.write(data)
        chunk_file.flush()
        os.fsync(chunk_file.fileno())
    temporary.replace(path)
    return path


def reset_pcm_chunks_for_new_geometry(
    settings: Settings,
    capture_id: str,
    first_chunk: bytes,
) -> bool:
    """Restart an incomplete upload when firmware changes its chunk geometry.

    Reliable uploads replay from packet zero after reset.  If a firmware update
    changes the number of PCM samples per packet, packet zero legitimately has a
    different byte length from the partial upload left on the PC.  Only that
    length change is treated as a migration signal; equal-length conflicting
    data remains an error and the final whole-recording CRC is still mandatory.
    """

    chunk_dir = settings.audio_dir / f"{capture_id}_chunks"
    first_path = chunk_dir / "000000.pcm"
    if not first_path.exists() or first_path.stat().st_size == len(first_chunk):
        return False
    shutil.rmtree(chunk_dir, ignore_errors=True)
    return True


def first_missing_pcm_chunk(settings: Settings, capture_id: str, total_chunks: int) -> int | None:
    chunk_dir = settings.audio_dir / f"{capture_id}_chunks"
    return next((seq for seq in range(total_chunks)
                 if not (chunk_dir / f"{seq:06d}.pcm").exists()), None)


def assemble_wav_if_complete(
    settings: Settings,
    *,
    capture_id: str,
    total_chunks: int,
    sample_rate_hz: int,
    channels: int,
    sample_format: str,
    expected_pcm_bytes: int | None = None,
    expected_pcm_crc32: int | None = None,
) -> tuple[Path, int] | None:
    """当所有 PCM 分包到齐后生成浏览器可播放 WAV。

    STM32/协议侧可以上传 `PCM_S16_BE` 或 `PCM_S16_LE`。WAV 文件内部必须是
    little-endian PCM16，所以 big-endian 数据会在这里显式转换，不能直接按 C
    结构体或 MCU 内存布局写入文件。
    """

    if total_chunks <= 0:
        raise AudioChunkError("total_chunks must be > 0")
    if sample_rate_hz not in {8000, 16000, 32000, 48000}:
        raise AudioChunkError("unsupported sample_rate_hz")
    if channels not in {1, 2}:
        raise AudioChunkError("unsupported channel count")
    normalized_format = sample_format.upper()
    if normalized_format not in {"PCM_S16_LE", "PCM_S16_BE"}:
        raise AudioChunkError("unsupported sample_format")

    chunk_dir = settings.audio_dir / f"{capture_id}_chunks"
    paths = [chunk_dir / f"{seq:06d}.pcm" for seq in range(total_chunks)]
    if not all(path.exists() for path in paths):
        return None

    pcm = bytearray()
    for path in paths:
        pcm.extend(path.read_bytes())

    if expected_pcm_bytes is not None and len(pcm) != expected_pcm_bytes:
        raise AudioChunkError(
            f"pcm length mismatch: expected {expected_pcm_bytes} bytes, got {len(pcm)}"
        )
    if expected_pcm_crc32 is not None and (zlib.crc32(pcm) & 0xFFFFFFFF) != expected_pcm_crc32:
        raise AudioChunkError("pcm crc32 mismatch")

    if normalized_format == "PCM_S16_BE":
        pcm = bytearray(
            byte
            for index in range(0, len(pcm), 2)
            for byte in (pcm[index + 1], pcm[index])
        )

    settings.audio_dir.mkdir(parents=True, exist_ok=True)
    wav_path = settings.audio_dir / f"{capture_id}.wav"
    temporary_wav = settings.audio_dir / f".{capture_id}.wav.tmp"
    with temporary_wav.open("wb") as raw_wav:
        with wave.open(raw_wav, "wb") as wav_file:
            wav_file.setnchannels(channels)
            wav_file.setsampwidth(2)
            wav_file.setframerate(sample_rate_hz)
            wav_file.writeframes(bytes(pcm))
        raw_wav.flush()
        os.fsync(raw_wav.fileno())
    temporary_wav.replace(wav_path)

    shutil.rmtree(chunk_dir, ignore_errors=True)
    return wav_path, len(pcm)

