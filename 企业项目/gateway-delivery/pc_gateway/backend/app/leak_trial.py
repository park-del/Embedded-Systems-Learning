"""Evaluate the 500–1500 Hz trial against complete V3 signal windows."""

import math
import time
from dataclasses import dataclass, field
from threading import Lock

MIN_BAND_PERCENT = 85.0
MIN_BAND_DBFS = -41.0
VIBRATION_BASELINE_MULTIPLIER = 1.30
BASELINE_WINDOWS = 30
CONFIRM_WINDOWS = 3
CALIBRATION_TIMEOUT_S = 600
MASK32 = 0xFFFFFFFF


@dataclass
class DeviceTrial:
    boot_id: int | None = None
    window_id: int | None = None
    last_valid_at: float = -math.inf
    calibration_deadline: float = 0.0
    calibration_expired: bool = False
    samples: list[tuple[float, float, float]] = field(default_factory=list)
    limits: tuple[float, float, float] | None = None
    streak: int = 0


class LeakTrial:
    def __init__(self) -> None:
        self._devices: dict[str, DeviceTrial] = {}
        self._lock = Lock()

    def register(self, device_id: str, boot_id: int) -> None:
        with self._lock:
            trial = self._devices.setdefault(device_id, DeviceTrial())
            if boot_id != trial.boot_id:
                trial.boot_id = boot_id
                trial.window_id = None
                trial.streak = 0
                trial.last_valid_at = -math.inf
                if trial.calibration_deadline:
                    trial.samples.clear()

    def start(self, device_id: str) -> bool:
        now = time.monotonic()
        with self._lock:
            trial = self._devices.get(device_id)
            if trial is None or now - trial.last_valid_at > 15 or trial.calibration_deadline > now:
                return False
            trial.calibration_deadline = now + CALIBRATION_TIMEOUT_S
            trial.calibration_expired = False
            trial.samples.clear()
            trial.limits = None
            trial.streak = 0
            return True

    def observe(self, device_id: str, window: dict) -> dict:
        now = time.monotonic()
        window_id = window['window_id']
        bounds_valid = ((window_id * 1000) & MASK32) == window['start_ms'] and (
            (window['end_ms'] - window['start_ms']) & MASK32) == 1000 and window['age_ms'] <= 2500
        ratios = window['band_ratio']
        audio_valid = (bounds_valid and window['audio_valid'] and window['audio_samples'] > 0
                       and window['fft_windows'] > 0 and (sum(ratios) == 0 or abs(sum(ratios) - 1) <= .001))
        vibration_valid = bounds_valid and window['vibration_valid'] and window['vibration_samples'] > 0
        percent = ratios[1] * 100 if audio_valid else None
        # The summary carries window RMS and FFT ratios, but no absolute band power for that window.
        power = window['audio_rms'] ** 2 * ratios[1]
        dbfs = 10 * math.log10(max(power, 1e-16)) if audio_valid else None
        rms = math.hypot(*window['vibration_rms_g']) * 1000 if vibration_valid else None
        p2p = max(window['vibration_p2p_g']) * 1000 if vibration_valid else None

        with self._lock:
            trial = self._devices.setdefault(device_id, DeviceTrial())
            delta = None if trial.window_id is None else (window_id - trial.window_id) & MASK32
            out_of_order = trial.window_id is not None and (
                (window['start_ms'] - trial.window_id * 1000) & MASK32) >= 0x80000000
            if out_of_order:
                audio_valid = vibration_valid = False
                percent = dbfs = rms = p2p = None
            fresh_window = bounds_valid and not out_of_order and delta != 0
            if fresh_window:
                trial.window_id = window_id
            if trial.calibration_deadline and now >= trial.calibration_deadline:
                trial.calibration_deadline = 0.0
                trial.calibration_expired = True
            if dbfs is not None and rms is not None and p2p is not None:
                if fresh_window:
                    trial.last_valid_at = now
                if trial.calibration_deadline and fresh_window:
                    if not (percent >= MIN_BAND_PERCENT and dbfs >= MIN_BAND_DBFS):
                        trial.samples.append((dbfs, rms, p2p))
                    if len(trial.samples) == BASELINE_WINDOWS:
                        band_limit, rms_limit, p2p_limit = (
                            sorted(column)[math.ceil(BASELINE_WINDOWS * .95) - 1]
                            for column in zip(*trial.samples)
                        )
                        trial.limits = (
                            max(MIN_BAND_DBFS, band_limit + 3.0),
                            rms_limit * VIBRATION_BASELINE_MULTIPLIER,
                            p2p_limit * VIBRATION_BASELINE_MULTIPLIER,
                        )
                        trial.calibration_deadline = 0.0
            elif not out_of_order:
                trial.last_valid_at = -math.inf
            band_limit, rms_limit, p2p_limit = trial.limits or (MIN_BAND_DBFS, None, None)
            audio_hit = None if dbfs is None else percent >= MIN_BAND_PERCENT and dbfs >= band_limit
            vibration_hit = None if rms is None or trial.limits is None else rms > rms_limit or p2p > p2p_limit
            if not (audio_hit and vibration_hit):
                trial.streak = 0
            elif fresh_window:
                trial.streak = min(trial.streak + 1, CONFIRM_WINDOWS) if delta == 1 else 1

            if not audio_valid or not vibration_valid:
                state = 'INCOMPLETE'
            elif trial.calibration_deadline:
                state = 'CALIBRATING'
            elif trial.limits is None:
                state = 'WAITING_BASELINE'
            elif audio_hit and vibration_hit:
                state = 'DUAL_MATCH' if trial.streak == CONFIRM_WINDOWS else 'DUAL_PENDING'
            elif audio_hit:
                state = 'AUDIO_ONLY'
            elif vibration_hit:
                state = 'VIBRATION_ONLY'
            else:
                state = 'NO_MATCH'
            return dict(window_id=window_id, state=state, band_pct=percent, band_estimate_dbfs=dbfs,
                        band_pct_limit=MIN_BAND_PERCENT, band_dbfs_limit=band_limit, vibration_rms_mg=rms,
                        vibration_p2p_mg=p2p, vibration_rms_limit_mg=rms_limit, vibration_p2p_limit_mg=p2p_limit,
                        audio_hit=audio_hit, vibration_hit=vibration_hit, baseline_windows=len(trial.samples),
                        baseline_target=BASELINE_WINDOWS, calibrating=bool(trial.calibration_deadline),
                        calibration_expired=trial.calibration_expired, consecutive_windows=trial.streak,
                        confirm_windows=CONFIRM_WINDOWS)
