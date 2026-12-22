/**
 ******************************************************************************
 * @file    gw_inmp441.h
 * @brief   INMP441 DMA 音频采集接口
 * @details 声明类型、参数及调用接口。交接 I2S DMA 半区事件，在任务中解码、统计并维护 PCM 与录音状态。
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
#ifndef GW_INMP441_H
#define GW_INMP441_H

/* INMP441 I2S2 循环 DMA 采集接口。
 * ISR 只传递半缓冲事件；音频任务解码 PCM16 并调用录音回调。
 * MQTT 和文件操作留在任务上下文。
 */

#include "gw_error.h"
#include "FreeRTOS.h"
#include "task.h"
#include "stm32f4xx_hal.h"

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define GW_INMP441_SAMPLE_RATE_HZ 16000u
#define GW_INMP441_DMA_HALFWORDS 1024u
#define GW_INMP441_PCM_RING_SAMPLES 4096u
#define GW_INMP441_DMA_EVENT_QUEUE_LENGTH 8u

/* 实验固件才启用分布统计；正式固件不增加音频热路径工作量。 */
#ifndef GW_HEAP_AUDIO_TRACE
#define GW_HEAP_AUDIO_TRACE 0
#endif

#if GW_HEAP_AUDIO_TRACE
typedef struct {
    uint32_t matched;
    uint32_t sequence_gaps;
    uint32_t deadline_misses;
    uint32_t heap_overlap_events;
    uint32_t heap_nonoverlap_events;
    uint32_t wake_max_cycles;
    uint32_t process_max_cycles;
    uint32_t turnaround_max_cycles;
    uint32_t inter_callback_max_cycles;
    uint64_t wake_sum_cycles;
    uint64_t process_sum_cycles;
    uint64_t turnaround_sum_cycles;
    uint64_t heap_overlap_wake_sum_cycles;
    uint64_t heap_nonoverlap_wake_sum_cycles;
    uint32_t wake_histogram[16];
    uint32_t process_histogram[16];
    uint32_t turnaround_histogram[16];
} gw_inmp441_rt_trace_t;

/* 读取音频驱动实时诊断快照。 */
void gw_inmp441_get_rt_trace(gw_inmp441_rt_trace_t *out);
#endif

typedef struct {
    /** I2S DMA 是否已经启动，1 表示正在采样。 */
    uint8_t running;
    /** 当前判定的有效声道槽：0=左槽，1=右槽。INMP441 L/R 接 GND 时通常为左槽。 */
    uint8_t active_slot;
    /** 当前解码路径：0=32-bit槽高半字在前，1=32-bit槽低半字在前，2=16-bit兼容诊断。 */
    uint8_t decode_variant;
    /** 目标采样率，当前 I2S 配置为 16 kHz。 */
    uint32_t sample_rate_hz;
    /** DMA 半缓冲中断次数，用于判断 I2S/DMA 是否在持续运行。 */
    uint32_t half_irq_count;
    /** DMA 满缓冲中断次数，用于判断 I2S/DMA 是否在持续运行。 */
    uint32_t full_irq_count;
    /** HAL I2S/DMA 错误回调累计次数。 */
    uint32_t error_irq_count;
    /** HAL_I2S_GetError() 返回值，用于定位溢出、DMA 错误或时钟配置异常。 */
    uint32_t i2s_error_code;
    /** 已处理的 DMA 数据块数量。 */
    uint32_t processed_blocks;
    /** ISR 产生的半缓冲事件总序号，HT/TC 共用一个单调计数。 */
    uint32_t event_sequence;
    /** ISR 事件队列满时丢弃的事件数量。 */
    uint32_t event_drop_count;
    /** 任务取出事件时，对应 DMA 半区已被下一轮覆盖的数量。 */
    uint32_t overwritten_block_count;
    /** 最近约 1 秒实际完成处理的有效 PCM 样本率。 */
    uint32_t effective_sample_rate_hz;
    /** ISR 通知到 AudioTask 开始处理的最大 DWT 周期数。 */
    uint32_t max_wakeup_cycles;
    /** 单个 DMA 半区复制和解码的最大 DWT 周期数。 */
    uint32_t max_process_cycles;
    /** I2S/DMA 错误后在任务上下文成功重启 DMA 的次数。 */
    uint32_t recovery_count;
    /** I2S/DMA 错误后重启失败的次数。 */
    uint32_t restart_fail_count;
    /** 参与 RMS 统计的 PCM 样本累计数。 */
    uint32_t sample_count;
    /** 原始 I2S halfword 非零槽位计数，用于判断 SD 数据线是否真的有数据输入。 */
    uint32_t raw_nonzero_count;
    /** 最近一个 I2S 槽位的高 16 bit 原始数据。 */
    uint16_t last_raw_hi;
    /** 最近一个 I2S 槽位的低 16 bit 原始数据。 */
    uint16_t last_raw_lo;
    /** 左声道槽解码后非零样本数。 */
    uint32_t left_nonzero_count;
    /** 右声道槽解码后非零样本数。 */
    uint32_t right_nonzero_count;
    /** 最近一次有效槽位解码出的 PCM16 样本。 */
    int16_t last_pcm;
    /** 最近一个分析窗口内绝对值最大的 PCM16 样本。 */
    int16_t peak_pcm;
    /** 最近一个分析窗口内的 PCM16 RMS 幅值；PC 后端会换算为 dBFS。 */
    float rms_pcm;
    /** 最近一次完成数据块处理的系统时间戳，单位 ms。 */
    uint32_t last_update_ms;
} gw_inmp441_diag_t;

typedef struct {
    /** 本次请求的 PCM16 样本数。 */
    uint32_t requested_samples;
    /** 已连续写入目标缓冲区的样本数。 */
    uint32_t captured_samples;
    /** 1 表示 AudioTask 正在采集。 */
    uint8_t active;
    /** 1 表示请求样本数已采满。 */
    uint8_t complete;
    /** 1 表示采集期间未发现 DMA 事件丢失、覆盖或恢复。 */
    uint8_t valid;
} gw_inmp441_capture_status_t;

typedef struct {
    I2S_HandleTypeDef *hi2s;
} gw_inmp441_t;

typedef void (*gw_inmp441_pcm_sink_t)(const int16_t *pcm,
                                      uint16_t sample_count,
                                      uint32_t block_sequence,
                                      uint32_t timestamp_ms,
                                      void *context);

/* 初始化驱动上下文并绑定 I²S 与采样配置。 */
gw_status_t gw_inmp441_init(gw_inmp441_t *dev, I2S_HandleTypeDef *hi2s);
/** 将 DMA 完成事件绑定到高优先级音频任务；必须在启动 DMA 前调用。 */
gw_status_t gw_inmp441_bind_task(gw_inmp441_t *dev, TaskHandle_t task);
/** 注册任务上下文 PCM 块接收器；回调绝不会在 DMA ISR 中执行。 */
gw_status_t gw_inmp441_set_pcm_sink(gw_inmp441_t *dev,
                                    gw_inmp441_pcm_sink_t sink,
                                    void *context);
/* 启动循环 DMA 接收，清理本次采集状态。 */
gw_status_t gw_inmp441_start(gw_inmp441_t *dev);
/* 停止循环 DMA；重复调用不会重新启动采集。 */
gw_status_t gw_inmp441_stop(gw_inmp441_t *dev);
/* 消费 DMA 事件，处理失效半区和 DMA 错误恢复。 */
void gw_inmp441_service(gw_inmp441_t *dev, uint32_t now_ms);
/* 读取累计 DMA、样本和解码诊断信息。 */
void gw_inmp441_get_diag(const gw_inmp441_t *dev, gw_inmp441_diag_t *diag);
/* 从驱动 PCM 环取样，读出量受可用样本数限制。 */
uint16_t gw_inmp441_read_pcm(gw_inmp441_t *dev, int16_t *samples, uint16_t max_samples);
/* AudioTask 将连续 PCM16 写入调用方的 FSMC SRAM 缓冲。
 * 缓冲由调用方持有至 complete=1 或取消/复位；容量以 sample_capacity 为界。
 */
gw_status_t gw_inmp441_capture_begin(gw_inmp441_t *dev,
                                     volatile int16_t *samples,
                                     uint32_t sample_capacity);
/* 查询驱动录音的进度和结果。 */
void gw_inmp441_capture_get_status(const gw_inmp441_t *dev,
                                   gw_inmp441_capture_status_t *status);

#ifdef __cplusplus
}
#endif

#endif
