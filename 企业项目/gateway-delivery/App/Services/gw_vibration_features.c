/**
 ******************************************************************************
 * @file    gw_vibration_features.c
 * @brief   三轴去均值振动统计与采样时刻估计
 * @details FIFO 无硬件时间戳；以读取时刻锚定 ODR，不宣称硬件同步精度。
 * @author  机械人的嵌入式之路
 * @date    2026.10.30
 ******************************************************************************
 */
#include "gw_vibration_features.h"
#include <math.h>
#include <string.h>

/* 清除当前窗口的三轴统计量和无效标记。 */
void gw_vibration_reset(gw_vibration_accumulator_t *a)
{ if(a) memset(a,0,sizeof(*a)); }

/* 以流式均值和方差累计一组 XYZ，同步更新各轴极值。 */
void gw_vibration_add(gw_vibration_accumulator_t *a, const float xyz[3])
{
    unsigned axis;
    if(!a||!xyz)return;
    for(axis=0;axis<3;axis++) if(!isfinite(xyz[axis])) {a->invalid=1;return;}
    a->count++;
    for(axis=0;axis<3;axis++) {
        float delta=xyz[axis]-a->mean[axis];
        a->mean[axis]+=delta/(float)a->count;
        a->m2[axis]+=delta*(xyz[axis]-a->mean[axis]);
        if(a->count==1||xyz[axis]<a->minimum[axis])a->minimum[axis]=xyz[axis];
        if(a->count==1||xyz[axis]>a->maximum[axis])a->maximum[axis]=xyz[axis];
    }
}

/* 输出各轴去均值 RMS、峰峰值和合成 RMS，单位为 g。 */
void gw_vibration_finish(const gw_vibration_accumulator_t *a, gw_vibration_features_t *f)
{
    unsigned axis;
    float sum=0;
    if(!f)return;
    memset(f,0,sizeof(*f));
    if(!a)return;
    f->sample_count=a->count;
    if(a->invalid||a->count<2)return;
    for(axis=0;axis<3;axis++) {
        f->rms_g[axis]=sqrtf(fmaxf(0,a->m2[axis]/(float)a->count));
        f->p2p_g[axis]=a->maximum[axis]-a->minimum[axis];
        sum+=f->rms_g[axis]*f->rms_g[axis];
        if(f->p2p_g[axis]>f->maximum_p2p_g)f->maximum_p2p_g=f->p2p_g[axis];
    }
    f->total_rms_g=sqrtf(sum);f->valid=1;
}

/* 用 FIFO 状态读取时刻、批长度与 ODR 建立样本时间估计。 */
uint8_t gw_vibration_batch_begin(gw_vibration_clock_t *clock, uint32_t fifo_status_ms,
    uint16_t count, uint16_t odr, uint32_t epoch, gw_vibration_batch_t *batch)
{
    uint32_t interval = fifo_status_ms - clock->fifo_status_ms;
    uint32_t period = 1000u / odr;
    uint32_t nominal_span = (uint32_t)count * period;
    uint32_t difference = interval > nominal_span ? interval - nominal_span : nominal_span - interval;
    uint8_t continuous = clock->initialized && clock->epoch == epoch &&
                         interval >= count && difference <= 2u * period;
    uint8_t discontinuity = clock->initialized && !continuous;

    /*
     * 读完上次快照里的 Entries 后，剩余数据属于两次快照之间。
     * 使用实际快照间隔分配本批样本，避免标称 ODR 的误差逐批累积。
     */
    batch->span_ms = continuous ? interval : nominal_span;
    batch->start_ms = fifo_status_ms - batch->span_ms;
    batch->count = count;
    clock->initialized = 1u;
    clock->fifo_status_ms = fifo_status_ms;
    clock->epoch = epoch;
    return discontinuity;
}

/* 按批内位置返回估计的采样时刻。 */
uint32_t gw_vibration_batch_timestamp(const gw_vibration_batch_t *batch, uint16_t index)
{
    /* 取每个采样区间的中点，时间戳位于 [start, FIFO_STATUS) 内。 */
    return batch->start_ms + (2u * index + 1u) * batch->span_ms / (2u * batch->count);
}
