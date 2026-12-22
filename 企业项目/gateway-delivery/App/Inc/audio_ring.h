/**
 ******************************************************************************
 * @file    audio_ring.h
 * @brief   音频历史环形缓冲区接口
 * @details 声明类型、参数及调用接口。维护样本序号与写入位置，按序号读取历史数据并检测覆盖和竞争。
 *
 * @author  机械人的嵌入式之路
 * @date    2026.10.30
 *
 * @copyright Copyright (c) 2026 机械人的嵌入式之路
 *            All rights reserved.
 *
 * @warning 本项目已申请计算机软件著作权登记。
 *          仅供已获授权的用户个人学习、研究与技术交流。
 *          请尊重原创成果，未经许可不得擅自传播
 *          或用于其他未经授权的商业用途，侵权必究。
 *
 ******************************************************************************
 */
#ifndef AUDIO_RING_H
#define AUDIO_RING_H

#include "gw_error.h"

#include <stdint.h>

#define AUDIO_RING_HISTORY_BYTES 640000u
#define AUDIO_RING_HISTORY_SAMPLES (AUDIO_RING_HISTORY_BYTES / sizeof(int16_t))

/* 单写者按序追加；读者按样本序号读取，覆盖后返回 GW_ERR_DATA_LOST。 */

typedef struct {
    uint64_t write_sample_seq;
    uint32_t capacity_samples;
    uint64_t overwrite_samples;
    uint32_t write_failures;
} audio_ring_stats_t;

typedef struct {
    volatile uint8_t *storage;
    uint32_t capacity_samples;
    volatile uint32_t version;
    uint64_t write_sample_seq;
    uint64_t overwrite_samples;
    uint32_t write_failures;
    uint8_t initialized;
} audio_ring_t;

/* 绑定历史环缓冲区，并初始化写入位置和连续样本序号。 */
gw_status_t audio_ring_init(audio_ring_t *ring,
                            volatile uint8_t *storage,
                            uint32_t capacity_samples);
/* 将 PCM 写入历史环，处理物理回绕并累计覆盖量。 */
gw_status_t audio_ring_append(audio_ring_t *ring,
                              const int16_t *pcm,
                              uint32_t sample_count);
/* 按绝对样本序号读取，检测已覆盖区间和读写竞争。 */
gw_status_t audio_ring_read_by_seq(const audio_ring_t *ring,
                                   uint64_t first_seq,
                                   int16_t *destination,
                                   uint32_t sample_count);
/* 读取历史环的写入、覆盖和错误统计。 */
void audio_ring_get_stats(const audio_ring_t *ring, audio_ring_stats_t *stats);

#endif
