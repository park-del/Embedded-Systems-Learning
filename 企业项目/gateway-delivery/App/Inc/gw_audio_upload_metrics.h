/**
 ******************************************************************************
 * @file    gw_audio_upload_metrics.h
 * @brief   音频上传阶段计时接口
 * @details 声明类型、参数及调用接口。累计短区间 DWT 差值的最小、最大和总周期，剔除超出计时范围的样本。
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
#ifndef GW_AUDIO_UPLOAD_METRICS_H
#define GW_AUDIO_UPLOAD_METRICS_H
#include <stdint.h>

typedef struct {
    uint64_t sum;
    uint32_t minimum, maximum, count, rejected;
} gw_audio_stage_t;
typedef struct {
    uint32_t command, prompt, data_begin, data_end, response;
    uint8_t valid;
} gw_audio_at_trace_t;
/* Intervals spanning >=25 s are excluded; CYCCNT wraps after about 25.6 s at 168 MHz. */
static inline void gw_audio_stage_add(gw_audio_stage_t *s, uint32_t start, uint32_t end,
                                      uint32_t elapsed_ms)
{
    uint32_t cycles = end - start;
    if (elapsed_ms >= 25000u) { ++s->rejected; return; }
    if (!s->count || cycles < s->minimum) s->minimum = cycles;
    if (cycles > s->maximum) s->maximum = cycles;
    s->sum += cycles; ++s->count;
}
#endif
