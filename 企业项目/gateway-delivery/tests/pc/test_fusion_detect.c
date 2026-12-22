/**
 ******************************************************************************
 * @file    test_fusion_detect.c
 * @brief   标定、异常确认与恢复状态回归
 * @details 合成特征验证冻结基线、缺路、单路异常及连续窗口约束。
 * @author  机械人的嵌入式之路
 * @date    2026.10.30
 ******************************************************************************
 */
#include "gw_fusion_detect.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

static gw_fusion_detector_t detector;
static gw_fusion_result_t result;
static gw_signal_window_result_t window;
static uint32_t index;

static void normal(void)
{
    unsigned band;
    memset(&window, 0, sizeof(window));
    window.audio_valid = window.vibration_valid = 1;
    window.audio_samples = 16000;
    window.fft_windows = 7;
    window.audio_rms = .01f;
    for (band = 0; band < 5; band++) window.band_energy[band] = .00001f;
    window.vibration.sample_count = 100;
    window.vibration.total_rms_g = .01f;
    window.vibration.maximum_p2p_g = .02f;
}

static void step(uint8_t eligible)
{
    window.window_id = index++;
    window.start_ms = window.window_id * 1000u;
    window.end_ms = window.start_ms + 1000u;
    gw_fusion_update(&detector, &window, eligible, &result);
}

static void train(void)
{
    gw_fusion_config_t config;
    unsigned i;
    gw_fusion_default_config(&config);
    assert(gw_fusion_init(&detector, &config));
    assert(!gw_fusion_start_calibration(&detector, 1));
    assert(gw_fusion_start_calibration(&detector, 10));
    index = 0;
    normal();
    step(0);
    assert(detector.baseline_count == 0);
    window.vibration_valid = 0;
    step(1);
    assert(result.state == GW_FUSION_SENSOR_INVALID && detector.baseline_count == 0);
    normal();
    for (i = 0; i < 10; i++) step(1);
    assert(result.calibrated && result.state == GW_FUSION_NORMAL);
}

static void raised_audio(void)
{
    window.audio_rms = .03f;
    window.band_energy[1] *= 8.0f;
    window.band_energy[2] *= 5.0f;
}

static void raised_both(void)
{
    normal();
    raised_audio();
    window.vibration.total_rms_g = .05f;
}

int main(void)
{
    unsigned i;
    train();
    normal();
    window.band_energy[1] *= 100.0f;
    step(0);
    assert(fabsf(result.fft_score - 50.0f) < .01f && !result.audio_hit);

    train();
    raised_audio();
    step(0);
    assert(result.state == GW_FUSION_SUSPECT && result.audio_hit && !result.vibration_hit);
    assert(fabsf(result.band_delta_db[1] - 10.0f * log10f(8.0f)) < .01f);
    assert(fabsf(result.band_delta_db[2] - 10.0f * log10f(5.0f)) < .01f);
    assert(fabsf(result.audio_score - (.6f * result.rms_score + .4f * result.fft_score)) < .001f);
    assert(fabsf(result.fusion_score - .7f * result.audio_score) < .001f);
    for (i = 0; i < 5; i++) step(0);
    assert(!result.alarm_latched && result.hit_windows == 0 && detector.baseline_count == 10);
    window.vibration_valid = 0;
    step(0);
    assert(result.audio_score_valid && result.audio_hit && !result.vibration_score_valid);
    assert(result.state == GW_FUSION_SENSOR_INVALID && result.fusion_score == 0.0f);

    train();
    window.vibration.total_rms_g = .05f;
    for (i = 0; i < 5; i++) step(0);
    assert(!result.alarm_latched && !result.audio_hit && result.vibration_hit);

    train();
    window.audio_rms *= 0.5f;
    window.band_energy[1] *= 0.5f;
    window.vibration.total_rms_g *= 0.5f;
    step(0);
    assert(result.audio_score == 0.0f && result.vibration_score == 0.0f && result.fusion_score == 0.0f);

    train();
    detector.config.audio_weight = detector.config.vibration_weight = 1.0f;
    window.audio_rms = .1f;
    window.vibration.total_rms_g = .05f;
    step(0);
    assert(result.fusion_score == 80.0f && result.audio_hit && result.vibration_hit);
    assert(!result.red_alarm && result.hit_windows == 0);
    window.band_energy[1] *= 8.0f;
    step(0);
    assert(result.fusion_score > 80.0f && result.red_alarm && result.hit_windows == 1);

    train();
    raised_both();
    step(0);
    assert(result.hit_windows == 1 && !result.raised);
    gw_fusion_update(&detector, &window, 0, &result);
    assert(result.hit_windows == 1 && result.state == GW_FUSION_SENSOR_INVALID);
    window.vibration_valid = 0;
    step(0);
    normal();
    step(0);
    raised_both();
    step(0);
    assert(!result.raised);
    step(0);
    assert(result.raised && result.alarm_latched && result.hit_windows == 3 && result.valid_windows == 4);
    assert(fabsf(result.fusion_score - (.7f * result.audio_score + .3f * result.vibration_score)) < .001f);
    assert(!gw_fusion_start_calibration(&detector, 10));
    normal();
    step(1);
    step(1);
    assert(!result.cleared && result.alarm_latched);
    step(1);
    assert(result.cleared && result.state == GW_FUSION_NORMAL);

    train();
    raised_both();
    step(0);
    index++;
    step(0);
    assert(result.hit_windows == 1 && !result.raised);
    window.band_energy[1] = NAN;
    step(0);
    assert(!result.audio_score_valid && result.state == GW_FUSION_SENSOR_INVALID);
    puts("fusion_detect v1.6.1: linear band baseline, dB deltas, two-stage scoring, single/dual, 3/5 with quality and recovery OK");
    return 0;
}
