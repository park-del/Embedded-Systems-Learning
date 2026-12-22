/**
 ******************************************************************************
 * @file    gw_audio_dsp.h
 * @brief   连续 PCM 的 RMS 与 512 点频谱分析接口
 * @details ProcessTask 独占静态工作区；快照由调用方复制后交给 NetworkTask。
 * @author  机械人的嵌入式之路
 * @date    2026.10.30
 ******************************************************************************
 */
#ifndef GW_AUDIO_DSP_H
#define GW_AUDIO_DSP_H
#include <stdint.h>
#define GW_AUDIO_FFT_SIZE 512u
#define GW_AUDIO_FFT_BANDS 5u
#define GW_AUDIO_SPECTRUM_POINTS 64u
typedef struct {
    uint32_t timestamp_ms, fft_count, gap_count;
    uint64_t sample_end, input_samples;
    float rms, peak_frequency_hz, total_energy;
    float band_energy[5], band_ratio[5];
    uint16_t display_bin[64];
    int16_t display_dbfs_centi[64];
    uint8_t valid;
} gw_audio_features_t;
typedef struct {
    uint32_t count, min_cycles, max_cycles;
    uint64_t total_cycles;
} gw_signal_metric_t;
enum { GW_DSP_NORMALIZE, GW_DSP_RMS, GW_DSP_HANN, GW_DSP_FFT,
       GW_DSP_BANDS, GW_DSP_PROCESS, GW_DSP_METRIC_COUNT };
/** @brief 静态 DSP 初始化；仅任务上下文，不可重入，返回 1 表示成功。 */
int gw_audio_dsp_init(uint32_t interval_ms, uint32_t (*cycles)(void));
/** @brief 连续采样输入；PCM 只读，不保存指针，sequence 为 DMA 事件序号。 */
int gw_audio_dsp_push(const int16_t *pcm, uint16_t count, uint32_t sequence,
                      uint32_t sample_end_ms);
/* 返回 DSP 内部最新结果地址，下一次分析可能覆盖内容。 */
const gw_audio_features_t *gw_audio_dsp_latest(void);
/* 返回内部 DSP 周期统计数组，按阶段索引。 */
const gw_signal_metric_t *gw_audio_dsp_metrics(void);
/* 单边 RMS 功率和相干峰值幅度，工作区由 ProcessTask 独占。 */
float gw_audio_dsp_bin_power(uint16_t bin);
/* 读取单边幅值，按 Hann 系数和补偿相干增益。 */
float gw_audio_dsp_bin_amplitude(uint16_t bin);
#endif
