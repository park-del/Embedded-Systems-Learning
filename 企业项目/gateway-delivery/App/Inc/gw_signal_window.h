/**
 ******************************************************************************
 * @file    gw_signal_window.h
 * @brief   声振采样时间的秒窗口管理
 * @details 四槽静态窗口，250 ms 迟到等待；状态只由 ProcessTask 更新。
 * @author  机械人的嵌入式之路
 * @date    2026.10.30
 ******************************************************************************
 */
#ifndef GW_SIGNAL_WINDOW_H
#define GW_SIGNAL_WINDOW_H
#include "gw_audio_dsp.h"
#include "gw_vibration_features.h"
#include <stdint.h>
#define GW_SIGNAL_WINDOW_SLOTS 4u
#define GW_SIGNAL_WINDOW_MS 1000u
#define GW_SIGNAL_LATE_MS 250u
#define GW_SIGNAL_AUDIO_INVALID 1u
#define GW_SIGNAL_VIBRATION_INVALID 2u
#define GW_SIGNAL_DELTA_UNAVAILABLE 4u

typedef struct {
    uint32_t window_id, start_ms, end_ms, audio_samples;
    uint16_t fft_windows, faults;
    float audio_rms, band_energy[5], band_ratio[5];
    gw_vibration_features_t vibration;
    uint8_t audio_valid, vibration_valid;
} gw_signal_window_result_t;
typedef struct {
    uint64_t id, audio_sum_sq;
    uint32_t audio_samples;
    uint16_t fft_windows, audio_first, audio_last, vibration_first, vibration_last;
    float band_sum[5];
    gw_vibration_accumulator_t vibration;
    uint8_t active, audio_bad, vibration_bad;
} gw_signal_window_slot_t;
typedef struct {
    uint64_t now_ms, next_window, audio_anchor16, audio_cursor;
    uint32_t now32, audio_expected_sequence, audio_last_end_ms, vibration_epoch;
    uint32_t late_samples, skipped_windows, crossing_ffts, audio_gaps;
    uint64_t previous_vibration_window;
    float previous_vibration_rms[3];
    uint16_t odr_hz, minimum_ffts;
    uint8_t audio_started, vibration_started, previous_vibration_valid;
    gw_signal_window_slot_t slots[GW_SIGNAL_WINDOW_SLOTS];
} gw_signal_windows_t;
/* 建立 1 秒窗口的时间基准，配置振动 ODR 和最少 FFT 帧数。 */
void gw_signal_windows_init(gw_signal_windows_t *windows, uint32_t now_ms,
                            uint16_t odr_hz, uint16_t minimum_ffts);
/* 用无符号差值扩展时钟，跳过已经超出槽位容量的旧窗口。 */
void gw_signal_windows_tick(gw_signal_windows_t *windows, uint32_t now_ms);
/* 按连续样本时钟统计 PCM，返回本块的重建采样结束时刻。输入只读。 */
uint32_t gw_signal_windows_audio(gw_signal_windows_t *windows, const int16_t *pcm,
    uint16_t count, uint32_t sequence, uint32_t dma_end_ms);
/* 只收纳完整落在同一秒内的 FFT 帧，累加线性频带功率。 */
void gw_signal_windows_fft(gw_signal_windows_t *windows, const gw_audio_features_t *fft);
/* 按估计采样时刻归入窗口，FIFO 纪元改变时标记受影响窗口。 */
void gw_signal_windows_vibration(gw_signal_windows_t *windows, const float xyz_g[3],
    uint32_t timestamp_ms, uint32_t fault_epoch);
/* 每次至多结束一个窗口；缺路和丢样仍返回无效结果，不阻塞等待。 */
int gw_signal_windows_poll(gw_signal_windows_t *windows, uint32_t now_ms,
                           gw_signal_window_result_t *result);
#endif
