"""Optional live spectrum contract; existing telemetry storage remains unchanged."""

import math
from datetime import datetime


def validated_spectrum(value):
    if not isinstance(value, dict):
        return None
    stamp = value.get("captured_at")
    try:
        parsed = datetime.fromisoformat(stamp.replace("Z", "+00:00"))
        if parsed.tzinfo is None:
            return None
    except (AttributeError, TypeError, ValueError):
        return None
    size = value.get("fft_size")
    if (type(size) is not int or size < 32 or size > 8192
            or size & (size - 1) or value.get("sample_rate_hz") != 16000):
        return None
    bins, bands = value.get("magnitudes_dbfs"), value.get("band_energy_pct")
    def finite(number):
        try:
            return type(number) in (int, float) and math.isfinite(number)
        except OverflowError:
            return False
    if not isinstance(bins, list) or not all(map(finite, bins)):
        return None
    frequencies = value.get("frequencies_hz")
    if frequencies is not None:
        if not isinstance(frequencies, list) or not 1 <= len(frequencies) <= size // 2 + 1 or len(frequencies) != len(bins):
            return None
        if not all(finite(f) and 0 <= f <= 8000 and (i == 0 or f > frequencies[i-1]) for i, f in enumerate(frequencies)):
            return None
    elif len(bins) != size // 2 + 1:
        return None
    peak = value.get("peak_frequency_hz")
    if peak is not None and not (finite(peak) and 0 <= peak <= 8000):
        return None
    if (not isinstance(bands, list) or len(bands) != 5
            or not all(finite(v) and 0 <= v <= 100 for v in bands)):
        return None
    if sum(bands) != 0 and abs(sum(bands) - 100) > 0.5:
        return None
    keys = (
        "captured_at", "sample_rate_hz", "fft_size", "magnitudes_dbfs", "band_energy_pct"
    ) + tuple(key for key in ("frequencies_hz", "peak_frequency_hz") if key in value)
    return {key: value[key] for key in keys}
