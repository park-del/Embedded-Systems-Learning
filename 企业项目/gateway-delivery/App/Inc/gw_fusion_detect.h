/**
 ******************************************************************************
 * @file    gw_fusion_detect.h
 * @brief   正常基线与声振融合异常状态
 * @details 基线只在显式标定期间更新；ProcessTask 独占模型，不作泄漏确诊。
 * @author  机械人的嵌入式之路
 * @date    2026.10.30
 ******************************************************************************
 */
#ifndef GW_FUSION_DETECT_H
#define GW_FUSION_DETECT_H
#include "gw_signal_window.h"
#define GW_FUSION_FEATURES 8u
#define GW_FUSION_HISTORY_WINDOWS 5u
#define GW_FUSION_MIN_VALID_WINDOWS 4u
typedef enum {
    GW_FUSION_UNCALIBRATED=0, GW_FUSION_NORMAL=1, GW_FUSION_SUSPECT=2,
    GW_FUSION_ALARM=3, GW_FUSION_SENSOR_INVALID=4
} gw_fusion_state_t;
typedef struct {
    float audio_weight, vibration_weight, alarm_score, recovery_score;
    float epsilon[8];
    uint16_t baseline_windows;
    uint8_t confirm_windows, recovery_windows;
} gw_fusion_config_t;
typedef struct {
    gw_fusion_config_t config;
    float mean[GW_FUSION_FEATURES], m2[GW_FUSION_FEATURES], band_mean_power[5];
    uint32_t baseline_count, rejected_windows, last_window_id;
    uint8_t calibrated, calibrating, alarm_latched, recovery_run, have_window;
    uint8_t hit_history, valid_history;
} gw_fusion_detector_t;
typedef struct {
    float audio_score, vibration_score, fusion_score, rms_score, fft_score;
    float band_delta_db[5];
    uint32_t baseline_count;
    uint8_t state, calibrated, calibrating, alarm_latched, raised, cleared;
    uint8_t audio_score_valid, vibration_score_valid, audio_hit, vibration_hit;
    uint8_t red_alarm, hit_windows, valid_windows;
} gw_fusion_result_t;
/* 装入固件默认的声振权重、报警门限和恢复窗口数。 */
void gw_fusion_default_config(gw_fusion_config_t *config);
/* 校验权重及门限组合，清空检测器状态。 */
int gw_fusion_init(gw_fusion_detector_t *detector, const gw_fusion_config_t *config);
/* 10..600 个有效正常窗口；报警尚未解除时拒绝重置模型。 */
int gw_fusion_start_calibration(gw_fusion_detector_t *detector, uint16_t windows);
/* 按同一窗口计算单路评分、联合门限和报警恢复状态。 */
void gw_fusion_update(gw_fusion_detector_t *detector, const gw_signal_window_result_t *window,
    uint8_t normal_eligible, gw_fusion_result_t *result);
#endif
