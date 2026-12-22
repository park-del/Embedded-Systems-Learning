/**
 ******************************************************************************
 * @file    gw_vibration_features.h
 * @brief   振动窗口统计与 FIFO 时间重建
 * @details Welford 去均值统计由 ProcessTask 持有，FIFO 时钟由 SensorTask 持有。
 * @author  机械人的嵌入式之路
 * @date    2026.10.30
 ******************************************************************************
 */
#ifndef GW_VIBRATION_FEATURES_H
#define GW_VIBRATION_FEATURES_H
#include <stdint.h>
typedef struct {
    float mean[3], m2[3], minimum[3], maximum[3];
    uint32_t count;
    uint8_t invalid;
} gw_vibration_accumulator_t;
typedef struct {
    float rms_g[3], p2p_g[3], delta_g[3], total_rms_g, maximum_p2p_g;
    uint32_t sample_count;
    uint8_t valid;
} gw_vibration_features_t;
typedef struct {
    uint32_t fifo_status_ms, epoch;
    uint8_t initialized;
} gw_vibration_clock_t;
typedef struct {
    uint32_t start_ms;
    uint32_t span_ms;
    uint16_t count;
} gw_vibration_batch_t;
/* 清除当前窗口的三轴统计量和无效标记。 */
void gw_vibration_reset(gw_vibration_accumulator_t *accumulator);
/* XYZ 已按驱动量程换算为 g；不保留输入地址。 */
void gw_vibration_add(gw_vibration_accumulator_t *accumulator, const float xyz_g[3]);
/* 输出各轴去均值 RMS、峰峰值和合成 RMS，单位为 g。 */
void gw_vibration_finish(const gw_vibration_accumulator_t *accumulator,
                          gw_vibration_features_t *features);
/* FIFO 快照间隔用于估计本批时间范围；返回 1 表示已初始化的时钟失去连续性。 */
uint8_t gw_vibration_batch_begin(gw_vibration_clock_t *clock, uint32_t fifo_status_ms,
    uint16_t count, uint16_t odr_hz, uint32_t fault_epoch, gw_vibration_batch_t *batch);
/* index 按 FIFO 顺序，从 0 到 batch->count - 1。 */
uint32_t gw_vibration_batch_timestamp(const gw_vibration_batch_t *batch, uint16_t index);
#endif
