/**
 ******************************************************************************
 * @file    audio_event_recorder.h
 * @brief   音频历史事件快照接口
 * @details 声明类型、参数及调用接口。按触发样本序号提取前后窗口，分段复制并提交持久化描述符。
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
#ifndef AUDIO_EVENT_RECORDER_H
#define AUDIO_EVENT_RECORDER_H

#include "audio_ring.h"
#include "gw_error.h"

#include <stdint.h>

/* 触发点前后各保留 5 秒；快照容量由 TOTAL_SAMPLES 统一计算。 */
#define AUDIO_EVENT_SAMPLE_RATE_HZ       16000u
#define AUDIO_EVENT_PRE_SAMPLES          (5u * AUDIO_EVENT_SAMPLE_RATE_HZ)
#define AUDIO_EVENT_POST_SAMPLES         (5u * AUDIO_EVENT_SAMPLE_RATE_HZ)
#define AUDIO_EVENT_TOTAL_SAMPLES        (AUDIO_EVENT_PRE_SAMPLES + AUDIO_EVENT_POST_SAMPLES)
#define AUDIO_EVENT_PCM_BYTES            (AUDIO_EVENT_TOTAL_SAMPLES * sizeof(int16_t))
#define AUDIO_EVENT_COPY_CHUNK_SAMPLES   256u

#define AUDIO_EVENT_KIND_TRIGGERED       0u
#define AUDIO_EVENT_KIND_MANUAL_CAPTURE  1u
#define AUDIO_EVENT_UPLOAD_PENDING       0u
#define AUDIO_EVENT_UPLOAD_COMPLETE      1u

typedef enum {
    AUDIO_EVENT_STATE_MONITORING = 0,
    AUDIO_EVENT_STATE_TRIGGERED,
    AUDIO_EVENT_STATE_COLLECT_POST,
    AUDIO_EVENT_STATE_PERSISTING,
    AUDIO_EVENT_STATE_READY,
    AUDIO_EVENT_STATE_FAILED
} audio_event_state_t;

typedef struct {
    uint32_t event_id;
    uint32_t trigger_timestamp_ms;
    uint64_t first_sample_seq;
    uint64_t trigger_sample_seq;
    uint32_t sample_rate_hz;
    uint32_t sample_count;
    uint32_t data_crc32;
    uint8_t record_kind;
    uint8_t upload_state;
    uint16_t reserved;
    uint32_t upload_cursor;
} audio_event_descriptor_t;

typedef struct {
    audio_ring_t *history;
    /* 快照由调用方提供，录音器只持有指针，不负责释放。 */
    volatile uint8_t *snapshot;
    audio_event_state_t state;
    audio_event_descriptor_t descriptor;
    uint32_t copied_samples;
    uint32_t crc_accumulator;
    gw_status_t last_error;
    uint32_t rejected_busy;
    uint32_t prebuffer_incomplete;
    uint32_t data_loss_count;
    uint8_t persist_request_ready;
} audio_event_recorder_t;

/* 绑定历史环与快照缓冲，建立录音状态机。 */
gw_status_t audio_event_recorder_init(audio_event_recorder_t *recorder,
                                      audio_ring_t *history,
                                      volatile uint8_t *snapshot);
/* 根据触发样本号确定前后取样范围并准备事件快照。 */
gw_status_t audio_event_recorder_trigger(audio_event_recorder_t *recorder,
                                         uint32_t event_id,
                                         uint32_t timestamp_ms);
/* 等待所需样本并分段复制，错误时结束当前快照请求。 */
gw_status_t audio_event_recorder_service(audio_event_recorder_t *recorder,
                                         uint32_t max_samples);
/* 返回 1 时将请求交给存储任务；返回 0 表示当前无待持久化录音。 */
uint8_t audio_event_recorder_take_persist_request(audio_event_recorder_t *recorder,
                                                  audio_event_descriptor_t *descriptor);
/* 接收持久化结果，结束当前录音事件。 */
gw_status_t audio_event_recorder_complete_persist(audio_event_recorder_t *recorder,
                                                  gw_status_t persist_status);

#endif
