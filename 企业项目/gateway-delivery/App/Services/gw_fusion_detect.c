/**
 ******************************************************************************
 * @file    gw_fusion_detect.c
 * @brief   声振特征标准化与连续窗口异常判定
 * @details 用窗口线性功率标定频带基线，两级评分与窗口状态由 ProcessTask 维护。
 * @author  机械人的嵌入式之路
 * @date    2026.10.30
 ******************************************************************************
 */
#include "gw_fusion_detect.h"
#include "gw_config.h"
#include <math.h>
#include <string.h>

#define AUDIO_RMS_INDEX 0u
#define BAND_INDEX 1u
#define VIB_RMS_INDEX 6u
#define VIB_P2P_INDEX 7u
#define HISTORY_MASK ((1u << GW_FUSION_HISTORY_WINDOWS) - 1u)

/* 装入固件默认的声振权重、报警门限和恢复窗口数。 */
void gw_fusion_default_config(gw_fusion_config_t *c)
{
    unsigned i;
    memset(c, 0, sizeof(*c));
    c->audio_weight = GW_FUSION_AUDIO_WEIGHT;
    c->vibration_weight = GW_FUSION_VIBRATION_WEIGHT;
    c->alarm_score = GW_FUSION_ALARM_SCORE;
    c->recovery_score = GW_FUSION_RECOVERY_SCORE;
    c->baseline_windows = GW_FUSION_BASELINE_WINDOWS;
    c->confirm_windows = GW_FUSION_CONFIRM_WINDOWS;
    c->recovery_windows = GW_FUSION_RECOVERY_WINDOWS;
    c->epsilon[AUDIO_RMS_INDEX] = 1.0f; /* dB */
    for (i = 0; i < 5; i++) c->epsilon[BAND_INDEX + i] = 1.5f; /* dB */
    c->epsilon[VIB_RMS_INDEX] = .0039f; /* g */
    c->epsilon[VIB_P2P_INDEX] = .0078f; /* g */
}

/* 校验权重及门限组合，清空检测器状态。 */
int gw_fusion_init(gw_fusion_detector_t *d, const gw_fusion_config_t *c)
{
    unsigned i;
    if (!d || !c || !isfinite(c->audio_weight) || !isfinite(c->vibration_weight) ||
        c->audio_weight < 0 || c->vibration_weight < 0 ||
        !isfinite(c->audio_weight + c->vibration_weight) ||
        c->audio_weight + c->vibration_weight <= 0 ||
        !isfinite(c->alarm_score) || c->alarm_score <= 0 || c->alarm_score > 100.0f ||
        !isfinite(c->recovery_score) || c->recovery_score < 0 || c->recovery_score >= c->alarm_score ||
        c->baseline_windows < 10 || c->baseline_windows > 600 ||
        !c->confirm_windows || c->confirm_windows > GW_FUSION_HISTORY_WINDOWS ||
        !c->recovery_windows) return 0;
    for (i = 0; i < GW_FUSION_FEATURES; i++) {
        if (!isfinite(c->epsilon[i]) || c->epsilon[i] <= 0) return 0;
    }
    memset(d, 0, sizeof(*d));
    d->config = *c;
    return 1;
}

/* 重置基线统计，以后续合格窗口建立正常工况参考。 */
int gw_fusion_start_calibration(gw_fusion_detector_t *d, uint16_t windows)
{
    gw_fusion_config_t config;
    if (!d || d->alarm_latched || d->calibrating || windows < 10 || windows > 600) return 0;
    config = d->config;
    config.baseline_windows = windows;
    if (!gw_fusion_init(d, &config)) return 0;
    d->calibrating = 1;
    return 1;
}

/* 给线性功率加下限再换算成 dB，避免静音时对零取对数。 */
static float power_db(float power)
{
    return 10.0f * log10f(power + GW_FUSION_POWER_EPSILON);
}

/* 以正常工况波动和最小尺度共同约束标准化分母。 */
static float scale(const gw_fusion_detector_t *d, unsigned i)
{
    float variance = d->baseline_count > 1 ? d->m2[i] / (float)(d->baseline_count - 1u) : 0.0f;
    return fmaxf(sqrtf(fmaxf(variance, 0.0f)), d->config.epsilon[i]);
}

/* 将超出正常基线的正向偏差映射到 0～100。 */
static float score(const gw_fusion_detector_t *d, float increase, unsigned i)
{
    float normalized = increase / scale(d, i);
    return 100.0f * fminf(1.0f, fmaxf(0.0f, normalized / GW_FUSION_SCORE_FULL_Z));
}

/* 提取窗口水音 RMS 和各频带功率，拒绝无效输入。 */
static int audio_features(const gw_signal_window_result_t *w, float x[GW_FUSION_FEATURES])
{
    unsigned i;
    if (!w->audio_valid || !w->audio_samples || !w->fft_windows ||
        !isfinite(w->audio_rms) || w->audio_rms < 0.0f || w->audio_rms > 1.0f) return 0;
    x[AUDIO_RMS_INDEX] = power_db(w->audio_rms * w->audio_rms);
    for (i = 0; i < 5; i++) {
        if (!isfinite(w->band_energy[i]) || w->band_energy[i] < 0.0f || w->band_energy[i] > 1.0f) return 0;
        x[BAND_INDEX + i] = power_db(w->band_energy[i]);
    }
    return 1;
}

/* 从同一窗口提取振动合成 RMS 和最大轴峰峰值。 */
static int vibration_features(const gw_signal_window_result_t *w, float x[GW_FUSION_FEATURES])
{
    x[VIB_RMS_INDEX] = w->vibration.total_rms_g;
    x[VIB_P2P_INDEX] = w->vibration.maximum_p2p_g;
    return w->vibration_valid && w->vibration.sample_count > 0 &&
        isfinite(x[VIB_RMS_INDEX]) && x[VIB_RMS_INDEX] >= 0 &&
        isfinite(x[VIB_P2P_INDEX]) && x[VIB_P2P_INDEX] >= 0;
}

/* 对正常窗口逐次累积均值和波动，达到目标数后启用评分。 */
static void calibrate(gw_fusion_detector_t *d, const gw_signal_window_result_t *w,
    const float x[GW_FUSION_FEATURES], uint8_t eligible)
{
    unsigned i;
    if (d->baseline_count >= 8u) {
        for (i = 0; i < GW_FUSION_FEATURES; i++) {
            if (fabsf(x[i] - d->mean[i]) > 6.0f * scale(d, i)) eligible = 0;
        }
    }
    if (!eligible) {
        d->rejected_windows++;
        return;
    }
    d->baseline_count++;
    for (i = 0; i < GW_FUSION_FEATURES; i++) {
        float delta = x[i] - d->mean[i];
        d->mean[i] += delta / (float)d->baseline_count;
        d->m2[i] += delta * (x[i] - d->mean[i]);
    }
    for (i = 0; i < 5; i++) {
        d->band_mean_power[i] += (w->band_energy[i] - d->band_mean_power[i]) / (float)d->baseline_count;
    }
    if (d->baseline_count >= d->config.baseline_windows) {
        d->calibrated = 1;
        d->calibrating = 0;
    }
}

/* 计算 RMS 分及频带分，再按配置权重合成水音分。 */
static void score_audio(const gw_fusion_detector_t *d, const float x[GW_FUSION_FEATURES],
    gw_fusion_result_t *r)
{
    float first = 0.0f, second = 0.0f;
    unsigned i;
    r->rms_score = score(d, x[AUDIO_RMS_INDEX] - d->mean[AUDIO_RMS_INDEX], AUDIO_RMS_INDEX);
    for (i = 0; i < 5; i++) {
        float band_score;
        r->band_delta_db[i] = x[BAND_INDEX + i] - power_db(d->band_mean_power[i]);
        band_score = score(d, r->band_delta_db[i], BAND_INDEX + i);
        if (band_score > first) {
            second = first;
            first = band_score;
        } else if (band_score > second) {
            second = band_score;
        }
    }
    r->fft_score = (first + second) * 0.5f;
    r->audio_score = GW_FUSION_RMS_WEIGHT * r->rms_score + (1.0f - GW_FUSION_RMS_WEIGHT) * r->fft_score;
    r->audio_score_valid = 1;
    r->audio_hit = r->audio_score >= GW_FUSION_CHANNEL_HIT_SCORE;
}

/* 统计窗口历史位图中的置位数。 */
static uint8_t count_bits(unsigned mask)
{
    uint8_t count = 0;
    while (mask) {
        count += (uint8_t)(mask & 1u);
        mask >>= 1;
    }
    return count;
}

/* 按同一窗口计算单路评分、联合门限和报警恢复状态。 */
/* 窗口评分与判定
 * 分别校验水音和振动输入，再按相对正常基线的偏差评分。
 * 双路有效时计算综合分。单路有效时只输出该路分数和有效标志。
 */
void gw_fusion_update(gw_fusion_detector_t *d, const gw_signal_window_result_t *w,
    uint8_t normal_eligible, gw_fusion_result_t *r)
{
    float x[GW_FUSION_FEATURES];
    uint32_t step = d->have_window ? w->window_id - d->last_window_id : 1u;
    int ordered = step > 0 && step < 0x80000000u;
    int bounds = (uint32_t)(w->end_ms - w->start_ms) == 1000u &&
                 w->start_ms == w->window_id * 1000u;
    int audio_valid = ordered && bounds && audio_features(w, x);
    int vibration_valid = ordered && bounds && vibration_features(w, x);
    int valid = audio_valid && vibration_valid;
    memset(r, 0, sizeof(*r));

    if (ordered) {
        if (step != 1u) d->hit_history = d->valid_history = d->recovery_run = 0;
        d->last_window_id = w->window_id;
        d->have_window = 1;
    }
    if (!d->calibrated && d->calibrating && valid) calibrate(d, w, x, normal_eligible);

    if (d->calibrated) {
        if (audio_valid) score_audio(d, x, r);
        if (vibration_valid) {
            r->vibration_score = fmaxf(score(d, x[VIB_RMS_INDEX] - d->mean[VIB_RMS_INDEX], VIB_RMS_INDEX),
                score(d, x[VIB_P2P_INDEX] - d->mean[VIB_P2P_INDEX], VIB_P2P_INDEX));
            r->vibration_score_valid = 1;
            r->vibration_hit = r->vibration_score >= GW_FUSION_CHANNEL_HIT_SCORE;
        }
        if (valid) {
            r->fusion_score = fminf(100.0f, (d->config.audio_weight * r->audio_score +
                                           d->config.vibration_weight * r->vibration_score) /
                                          (d->config.audio_weight + d->config.vibration_weight));
            r->red_alarm = r->audio_hit && r->vibration_hit && r->fusion_score > d->config.alarm_score;
        }
        if (ordered) {
            int hit = r->red_alarm;
            /* 每个窗口移入一个历史位，双路有效和联合命中各自计数。 */
            d->hit_history = (uint8_t)(((d->hit_history << 1) | hit) & HISTORY_MASK);
            d->valid_history = (uint8_t)(((d->valid_history << 1) | valid) & HISTORY_MASK);
            if (hit && count_bits(d->hit_history) >= d->config.confirm_windows &&
                count_bits(d->valid_history) >= GW_FUSION_MIN_VALID_WINDOWS && !d->alarm_latched) {
                d->alarm_latched = 1;
                r->raised = 1;
            }
            /* 恢复需要连续低分的双路有效窗口，断续条件会清零累计。 */
            if (d->alarm_latched && valid && r->fusion_score <= d->config.recovery_score &&
                !r->audio_hit && !r->vibration_hit) {
                if (++d->recovery_run >= d->config.recovery_windows) {
                    d->alarm_latched = d->recovery_run = 0;
                    d->hit_history = 0;
                    r->cleared = 1;
                }
            } else {
                d->recovery_run = 0;
            }
        }
    }

    r->baseline_count = d->baseline_count;
    r->calibrated = d->calibrated;
    r->calibrating = d->calibrating;
    r->alarm_latched = d->alarm_latched;
    r->hit_windows = count_bits(d->hit_history);
    r->valid_windows = count_bits(d->valid_history);
    r->state = !valid ? GW_FUSION_SENSOR_INVALID : !d->calibrated ? GW_FUSION_UNCALIBRATED :
        d->alarm_latched ? GW_FUSION_ALARM : r->audio_hit || r->vibration_hit ? GW_FUSION_SUSPECT : GW_FUSION_NORMAL;
}
