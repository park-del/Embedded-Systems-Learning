/**
 ******************************************************************************
 * @file    audio_event_recorder.c
 * @brief   音频历史事件快照
 * @details 按触发样本序号提取前后窗口，分段复制并提交持久化描述符。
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
#include "audio_event_recorder.h"

#include "gw_crc.h"

#include <stddef.h>

#ifdef GW_HOST_TEST
#define AUDIO_EVENT_WRITE_BARRIER() ((void)0)
#else
#include "stm32f4xx.h"
#define AUDIO_EVENT_WRITE_BARRIER() __DSB()
#endif

/* 按小端 PCM16 字节顺序计算持久化 CRC。 */
static void audio_event_crc_pcm16_le(audio_event_recorder_t *recorder,
                                     const int16_t *samples,
                                     uint32_t sample_count)
{
    uint8_t bytes[AUDIO_EVENT_COPY_CHUNK_SAMPLES * 2u];
    uint32_t index;

    for (index = 0u; index < sample_count; ++index) {
        uint16_t value = (uint16_t)samples[index];
        bytes[index * 2u] = (uint8_t)(value & 0xFFu);
        bytes[index * 2u + 1u] = (uint8_t)(value >> 8u);
    }
    recorder->crc_accumulator = gw_crc32_update(recorder->crc_accumulator,
                                                 bytes,
                                                 sample_count * 2u);
}

/* 绑定历史环与快照缓冲，建立录音状态机。 */
gw_status_t audio_event_recorder_init(audio_event_recorder_t *recorder,
                                      audio_ring_t *history,
                                      volatile uint8_t *snapshot)
{
    if ((recorder == NULL) || (history == NULL) || (snapshot == NULL) ||
        (history->initialized == 0u) ||
        (history->capacity_samples < AUDIO_EVENT_TOTAL_SAMPLES)) {
        return GW_ERR_INVALID_ARG;
    }

    recorder->history = history;
    recorder->snapshot = snapshot;
    recorder->state = AUDIO_EVENT_STATE_MONITORING;
    recorder->copied_samples = 0u;
    recorder->crc_accumulator = GW_CRC32_INIT;
    recorder->last_error = GW_OK;
    recorder->rejected_busy = 0u;
    recorder->prebuffer_incomplete = 0u;
    recorder->data_loss_count = 0u;
    recorder->persist_request_ready = 0u;
    recorder->descriptor.event_id = 0u;
    return GW_OK;
}

/* 根据触发样本号确定前后取样范围并准备事件快照。 */
gw_status_t audio_event_recorder_trigger(audio_event_recorder_t *recorder,
                                         uint32_t event_id,
                                         uint32_t timestamp_ms)
{
    audio_ring_stats_t stats;

    if ((recorder == NULL) || (recorder->history == NULL) || (event_id == 0u)) {
        return GW_ERR_INVALID_ARG;
    }
    if ((recorder->state != AUDIO_EVENT_STATE_MONITORING) &&
        (recorder->state != AUDIO_EVENT_STATE_READY) &&
        (recorder->state != AUDIO_EVENT_STATE_FAILED)) {
        recorder->rejected_busy++;
        return GW_ERR_BUSY;
    }

    audio_ring_get_stats(recorder->history, &stats);
    if (stats.write_sample_seq < AUDIO_EVENT_PRE_SAMPLES) {
        recorder->prebuffer_incomplete++;
        recorder->last_error = GW_ERR_NOT_READY;
        return GW_ERR_NOT_READY;
    }

    recorder->descriptor.event_id = event_id;
    recorder->descriptor.trigger_timestamp_ms = timestamp_ms;
    recorder->descriptor.trigger_sample_seq = stats.write_sample_seq;
    recorder->descriptor.first_sample_seq = stats.write_sample_seq - AUDIO_EVENT_PRE_SAMPLES;
    recorder->descriptor.sample_rate_hz = AUDIO_EVENT_SAMPLE_RATE_HZ;
    recorder->descriptor.sample_count = AUDIO_EVENT_TOTAL_SAMPLES;
    recorder->descriptor.data_crc32 = 0u;
    recorder->copied_samples = 0u;
    recorder->crc_accumulator = GW_CRC32_INIT;
    recorder->last_error = GW_OK;
    recorder->persist_request_ready = 0u;
    recorder->state = AUDIO_EVENT_STATE_TRIGGERED;
    return GW_OK;
}

/* 等待所需样本并分段复制，错误时结束当前快照请求。 */
gw_status_t audio_event_recorder_service(audio_event_recorder_t *recorder,
                                         uint32_t max_samples)
{
    int16_t chunk[AUDIO_EVENT_COPY_CHUNK_SAMPLES];
    uint32_t remaining;
    uint32_t count;
    uint32_t index;
    gw_status_t status;

    if ((recorder == NULL) || (max_samples == 0u)) {
        return GW_ERR_INVALID_ARG;
    }
    if ((recorder->state != AUDIO_EVENT_STATE_TRIGGERED) &&
        (recorder->state != AUDIO_EVENT_STATE_COLLECT_POST)) {
        return GW_ERR_NOT_READY;
    }

    remaining = AUDIO_EVENT_TOTAL_SAMPLES - recorder->copied_samples;
    count = remaining;
    if (count > max_samples) {
        count = max_samples;
    }
    if (count > AUDIO_EVENT_COPY_CHUNK_SAMPLES) {
        count = AUDIO_EVENT_COPY_CHUNK_SAMPLES;
    }

    status = audio_ring_read_by_seq(recorder->history,
                                    recorder->descriptor.first_sample_seq + recorder->copied_samples,
                                    chunk,
                                    count);
    if (status == GW_ERR_NOT_READY) {
        recorder->state = AUDIO_EVENT_STATE_COLLECT_POST;
        return status;
    }
    if (status == GW_ERR_BUSY) {
        /* 单写环正在提交当前 DMA 块，稍后重试，不能把短暂竞争误报成数据丢失。 */
        return status;
    }
    if (status != GW_OK) {
        recorder->last_error = status;
        recorder->state = AUDIO_EVENT_STATE_FAILED;
        if (status == GW_ERR_DATA_LOST) {
            recorder->data_loss_count++;
        }
        return status;
    }

    /* 快照位于外部 SRAM，逐字节回读可在提交持久化前发现写入异常。 */
    for (index = 0u; index < count; ++index) {
        uint16_t value = (uint16_t)chunk[index];
        uint32_t byte_offset = (recorder->copied_samples + index) * 2u;
        uint8_t low = (uint8_t)(value & 0xFFu);
        uint8_t high = (uint8_t)(value >> 8u);

        recorder->snapshot[byte_offset] = low;
        AUDIO_EVENT_WRITE_BARRIER();
        if (recorder->snapshot[byte_offset] != low) {
            recorder->last_error = GW_ERR_IO;
            recorder->state = AUDIO_EVENT_STATE_FAILED;
            return GW_ERR_IO;
        }
        recorder->snapshot[byte_offset + 1u] = high;
        AUDIO_EVENT_WRITE_BARRIER();
        if (recorder->snapshot[byte_offset + 1u] != high) {
            recorder->last_error = GW_ERR_IO;
            recorder->state = AUDIO_EVENT_STATE_FAILED;
            return GW_ERR_IO;
        }
    }
    audio_event_crc_pcm16_le(recorder, chunk, count);
    recorder->copied_samples += count;

    /* 仅在整段 PCM 和 CRC 都就绪后通知持久化任务。 */
    if (recorder->copied_samples == AUDIO_EVENT_TOTAL_SAMPLES) {
        recorder->descriptor.data_crc32 = gw_crc32_finalize(recorder->crc_accumulator);
        recorder->persist_request_ready = 1u;
        recorder->state = AUDIO_EVENT_STATE_PERSISTING;
    } else if (recorder->copied_samples >= AUDIO_EVENT_PRE_SAMPLES) {
        recorder->state = AUDIO_EVENT_STATE_COLLECT_POST;
    }
    return GW_OK;
}

/* 取出快照和描述符，交由存储侧持久化。 */
uint8_t audio_event_recorder_take_persist_request(audio_event_recorder_t *recorder,
                                                  audio_event_descriptor_t *descriptor)
{
    if ((recorder == NULL) || (descriptor == NULL) ||
        (recorder->persist_request_ready == 0u)) {
        return 0u;
    }
    *descriptor = recorder->descriptor;
    recorder->persist_request_ready = 0u;
    return 1u;
}

/* 接收持久化结果，结束当前录音事件。 */
gw_status_t audio_event_recorder_complete_persist(audio_event_recorder_t *recorder,
                                                  gw_status_t persist_status)
{
    if ((recorder == NULL) || (recorder->state != AUDIO_EVENT_STATE_PERSISTING)) {
        return GW_ERR_NOT_READY;
    }
    recorder->last_error = persist_status;
    recorder->state = (persist_status == GW_OK) ? AUDIO_EVENT_STATE_READY
                                                 : AUDIO_EVENT_STATE_FAILED;
    return persist_status;
}
