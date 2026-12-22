from types import SimpleNamespace

import pytest

from app.audio_spectrum import validated_spectrum
from app.mqtt_service import MqttService


def frame(**extra):
    return dict(captured_at="2026-11-08T00:00:00Z", sample_rate_hz=16000,
                fft_size=32, magnitudes_dbfs=[-80.0] * 17,
                band_energy_pct=[10, 20, 30, 25, 15], **extra)


@pytest.mark.parametrize("extra", [
    {"fft_size": 33}, {"fft_size": True}, {"sample_rate_hz": 8000},
    {"captured_at": "bad"}, {"captured_at": "2026-11-08T00:00:00"},
    {"magnitudes_dbfs": [0]}, {"magnitudes_dbfs": [float("nan")] * 17},
    {"magnitudes_dbfs": [10 ** 400] * 17}, {"band_energy_pct": [1, 2]},
    {"band_energy_pct": [-1, 20, 30, 25, 26]},
    {"band_energy_pct": [True, 20, 30, 25, 24]},
    {"band_energy_pct": [10, 20, 30, 25, float("inf")]},
    {"band_energy_pct": [1, 2, 3, 4, 5]},
])
def test_invalid_optional_spectrum(extra):
    value = frame()
    value.update(extra)
    assert validated_spectrum(value) is None


def test_valid_spectrum_and_zero_energy():
    value = frame()
    value["unused"] = "not forwarded"
    result = validated_spectrum(value)
    assert set(result) == {"captured_at", "sample_rate_hz", "fft_size", "magnitudes_dbfs", "band_energy_pct"}
    value["band_energy_pct"] = [0] * 5
    assert validated_spectrum(value) is not None


def test_existing_telemetry_broadcast_option_is_backward_compatible():
    service = object.__new__(MqttService)
    inserted = []
    def insert(payload, *, mock):
        inserted.append(dict(payload))
        return dict(id=len(inserted), device_id=payload["device_id"], audio_rms_dbfs=-50)
    service.database = SimpleNamespace(insert_telemetry=insert)
    plain = service._handle_payload("F407_1", "telemetry", {"audio_rms_dbfs": -50})
    assert "audio_spectrum" not in plain["payload"]
    payload = {"audio_rms_dbfs": -50, "audio_spectrum": frame()}
    event = service._handle_payload("F407_1", "telemetry", payload)
    assert event["type"] == "telemetry"
    assert event["device_id"] == "F407_1"
    assert event["payload"]["audio_spectrum"] == frame()
    invalid = service._handle_payload("F407_1", "telemetry", {"audio_rms_dbfs": -50, "audio_spectrum": {"bad": 1}})
    assert invalid["payload"]["audio_rms_dbfs"] == -50
    assert "audio_spectrum" not in invalid["payload"]
    assert len(inserted) == 3
