"""V3 0x8017 low-rate snapshots. No FFT is synthesized on the server."""
import math
import struct
from datetime import datetime, timedelta

from .v3_protocol import V3ProtocolError

SIGNAL_SUMMARY = 0x8017
SIGNAL_CALIBRATION = 0x8018
SIGNAL_SIZES = {1: 432, 2: 468}


def decode_signal_summary(payload: bytes, received_at: str) -> dict:
    if not payload or SIGNAL_SIZES.get(payload[0]) != len(payload):
        raise V3ProtocolError("unsupported signal summary schema or length")
    schema, flags, fft_size, rate, count = struct.unpack_from(">BBHHH", payload)
    if flags & ~15 or (fft_size, rate, count) != (512, 16000, 64):
        raise V3ProtocolError("unsupported signal summary schema")
    captured, sent, sample_end, fft_count, gaps = struct.unpack_from(">IIIII", payload, 8)
    rms, peak, energy = struct.unpack_from(">fff", payload, 28)
    bands = struct.unpack_from(">5f", payload, 40)
    ratios = [n / 100 for n in struct.unpack_from(">5H", payload, 60)]
    if not all(math.isfinite(n) and n >= 0 for n in (rms, peak, energy, *bands)) or peak > 8000:
        raise V3ProtocolError("nonfinite or negative audio feature")
    if any(n > 100 for n in ratios) or (sum(ratios) != 0 and abs(sum(ratios)-100) > .1):
        raise V3ProtocolError("invalid signal band ratios")
    if abs(sum(bands)-energy) > max(1e-8, energy*.0001):
        raise V3ProtocolError("signal energy total mismatch")
    age = (sent - captured) & 0xffffffff
    valid = bool(flags & 1) and age <= 15000
    received = datetime.fromisoformat(received_at.replace("Z", "+00:00"))
    if received.tzinfo is None:
        raise V3ProtocolError("spectrum receive time requires timezone")
    spectrum = None
    if valid:
        frequencies, magnitudes = [], []
        for group in range(count):
            bin_index, centi_dbfs = struct.unpack_from(">Hh", payload, 72+group*4)
            if not 4*group+1 <= bin_index <= 4*group+4 or not -16000 <= centi_dbfs <= 1000:
                raise V3ProtocolError("invalid compressed spectrum bin")
            frequencies.append(bin_index*rate/fft_size)
            magnitudes.append(centi_dbfs/100)
        spectrum = dict(captured_at=(received-timedelta(milliseconds=age)).isoformat(),
                        sample_rate_hz=rate, fft_size=fft_size, frequencies_hz=frequencies,
                        magnitudes_dbfs=magnitudes, band_energy_pct=ratios,
                        peak_frequency_hz=peak)
    window, start, end, audio_samples = struct.unpack_from(">IIII", payload, 328)
    vibration_samples, fft_windows = struct.unpack_from(">HH", payload, 344)
    audio_valid, vibration_valid, state, calibrated = struct.unpack_from(">BBBB", payload, 348)
    scores = struct.unpack_from(">fff", payload, 352)
    if state > 4 or any(v > 1 for v in (audio_valid, vibration_valid, calibrated)):
        raise V3ProtocolError("invalid fusion state")
    calibrating, enabled = struct.unpack_from(">BB", payload, 70)
    if calibrating > 1 or enabled & ~7:
        raise V3ProtocolError("invalid signal feature flags")
    baseline_count = struct.unpack_from(">I", payload, 364)[0]
    vibration = struct.unpack_from(">9f", payload, 368)
    uncertainty, faults = struct.unpack_from(">HH", payload, 404)
    window_rms, *window_ratios = struct.unpack_from(">6f", payload, 408)
    if not all(math.isfinite(v) and v >= 0 for v in (*scores, *vibration, window_rms, *window_ratios)):
        raise V3ProtocolError("invalid fusion feature value")
    result = dict(signal_schema=schema, audio_spectrum=spectrum, audio_spectrum_valid=valid,
                signal_features=dict(timestamp_ms=captured, sample_end=sample_end,
                    fft_count=fft_count, gap_count=gaps, rms=rms, total_energy=energy,
                    band_energy=list(bands), fusion=dict(window_id=window,
                        start_ms=start, end_ms=end, age_ms=(sent-end) & 0xffffffff, audio_samples=audio_samples,
                        vibration_samples=vibration_samples, fft_windows=fft_windows,
                        audio_valid=bool(audio_valid), vibration_valid=bool(vibration_valid),
                        state=["UNCALIBRATED", "NORMAL", "SUSPECT", "ALARM", "SENSOR_INVALID"][state],
                        calibrated=bool(calibrated), calibrating=bool(calibrating),
                        enabled=bool(enabled & 4), baseline_count=baseline_count,
                        audio_score=scores[0], vibration_score=scores[1], fusion_score=scores[2],
                        vibration_rms_g=list(vibration[:3]), vibration_p2p_g=list(vibration[3:6]),
                        vibration_delta_g=list(vibration[6:]), timestamp_uncertainty_ms=uncertainty,
                        faults=faults, audio_rms=window_rms, band_ratio=window_ratios)))

    if schema == 2:
        powers = struct.unpack_from(">5f", payload, 432)
        deltas = struct.unpack_from(">5h", payload, 452)
        rms_score, fft_score, valid_flags, hits, valid_windows, history = struct.unpack_from(">6B", payload, 462)
        span, target = history & 15, history >> 4
        audio_score_valid, vibration_score_valid = bool(valid_flags & 1), bool(valid_flags & 2)
        if not all(math.isfinite(p) and 0 <= p <= 1.0 for p in powers):
            raise V3ProtocolError("invalid window band power")
        red_alarm = bool(valid_flags & 16)
        if (valid_flags & ~31 or rms_score > 100 or fft_score > 100 or max(scores) > 100.001
                or not 1 <= target <= span <= 8 or not 0 <= hits <= valid_windows <= span
                or audio_score_valid and (not audio_valid or not calibrated)
                or vibration_score_valid and (not vibration_valid or not calibrated)
                or valid_flags & 4 and not audio_score_valid
                or valid_flags & 8 and not vibration_score_valid
                or red_alarm and (valid_flags & 15) != 15):
            raise V3ProtocolError("invalid v2 fusion fields")
        window_data = result["signal_features"]["fusion"]
        window_data.update(algorithm="two_stage_v1", band_energy=list(powers) if audio_valid else None,
                           band_delta_db=[v / 100 for v in deltas] if audio_score_valid else None,
                           rms_score=rms_score if audio_score_valid else None,
                           fft_score=fft_score if audio_score_valid else None,
                           audio_score_valid=audio_score_valid, vibration_score_valid=vibration_score_valid,
                           audio_hit=bool(valid_flags & 4) if audio_score_valid else None,
                           vibration_hit=bool(valid_flags & 8) if vibration_score_valid else None,
                           red_alarm=red_alarm,
                           hit_windows=hits, valid_windows=valid_windows, history_windows=span, confirm_windows=target)
    return result
