import pytest

from app.leak_trial import BASELINE_WINDOWS, LeakTrial


def window(index, *, ratio=.2, audio=.003, vibration=.003, valid=True, age=100):
    return dict(window_id=index, start_ms=index * 1000, end_ms=(index + 1) * 1000, age_ms=age,
                audio_valid=True, audio_samples=16000, fft_windows=8, audio_rms=audio,
                band_ratio=[1 - ratio, ratio, 0, 0, 0], vibration_valid=valid, vibration_samples=100,
                vibration_rms_g=[vibration, 0, 0], vibration_p2p_g=[4 * vibration, 0, 0])


def leak(index, **values):
    return window(index, ratio=.97, audio=.02, **values)


def calibrated_trial():
    trial = LeakTrial()
    assert trial.observe('F407_1', window(0))['state'] == 'WAITING_BASELINE'
    assert trial.start('F407_1')
    for i in range(1, BASELINE_WINDOWS + 1):
        result = trial.observe('F407_1', window(i))
    assert result['state'] == 'NO_MATCH'
    assert result['baseline_windows'] == BASELINE_WINDOWS
    return trial


def test_joint_confirmation_requires_three_adjacent_complete_windows():
    trial = calibrated_trial()
    for index, expected in ((31, 1), (31, 1), (33, 1), (34, 2), (35, 3)):
        result = trial.observe('F407_1', leak(index, vibration=.025))
        assert result['consecutive_windows'] == expected
        assert result['state'] == ('DUAL_MATCH' if expected == 3 else 'DUAL_PENDING')
    assert trial.observe('F407_1', leak(36, valid=False))['state'] == 'INCOMPLETE'
    assert trial.observe('F407_1', leak(37, vibration=.025))['consecutive_windows'] == 1
    assert trial.observe('F407_1', leak(32, vibration=.025))['state'] == 'INCOMPLETE'
    assert trial.observe('F407_1', leak(38, vibration=.025, age=3000))['state'] == 'INCOMPLETE'


def test_single_sensor_and_weak_high_ratio_sound_do_not_confirm():
    trial = calibrated_trial()
    assert trial.observe('F407_1', leak(31))['state'] == 'AUDIO_ONLY'
    assert trial.observe('F407_1', window(32, vibration=.025))['state'] == 'VIBRATION_ONLY'
    assert trial.observe('F407_1', window(33, ratio=.97))['state'] == 'NO_MATCH'
    assert trial.observe('F407_2', leak(33, vibration=.025))['state'] == 'WAITING_BASELINE'


def test_motion_requires_more_than_thirty_percent_above_normal_p95():
    trial = calibrated_trial()
    result = trial.observe('F407_1', window(31, vibration=.00385))
    assert result['vibration_rms_limit_mg'] == pytest.approx(3.9)
    assert result['vibration_p2p_limit_mg'] == pytest.approx(15.6)
    assert result['vibration_hit'] is False
    assert trial.observe('F407_1', window(32, vibration=.00395))['state'] == 'VIBRATION_ONLY'


def test_operator_calibration_excludes_leak_like_invalid_and_duplicate_windows():
    trial = LeakTrial()
    assert not trial.start('F407_1')
    trial.register('F407_1', 1)
    trial.observe('F407_1', window(1))
    assert trial.start('F407_1')
    assert not trial.start('F407_1')
    assert trial.observe('F407_1', window(1))['baseline_windows'] == 0
    assert trial.observe('F407_1', leak(2))['baseline_windows'] == 0
    assert trial.observe('F407_1', window(3, valid=False))['baseline_windows'] == 0
    assert trial.observe('F407_1', window(4))['baseline_windows'] == 1
    trial.register('F407_1', 1)
    assert trial.observe('F407_1', window(5))['baseline_windows'] == 2
    trial.register('F407_1', 2)
    assert trial.observe('F407_1', window(1))['baseline_windows'] == 1
