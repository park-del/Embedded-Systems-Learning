/**
 ******************************************************************************
 * @file    test_audio_event_recorder.c
 * @brief   历史事件录音主机回归
 * @details 构造历史样本和触发条件，检查快照及持久化状态。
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

#include <stdio.h>

static volatile uint8_t history_storage[AUDIO_RING_HISTORY_BYTES];
static volatile uint8_t snapshot[AUDIO_EVENT_PCM_BYTES];
static int16_t block[AUDIO_EVENT_COPY_CHUNK_SAMPLES];
static int failed;

static void fill_block(uint32_t first_sequence)
{
    uint32_t index;

    for (index = 0u; index < AUDIO_EVENT_COPY_CHUNK_SAMPLES; ++index) {
        block[index] = (int16_t)((first_sequence + index) & 0x7FFFu);
    }
}

int main(void)
{
    audio_ring_t ring;
    audio_event_recorder_t recorder;
    audio_event_descriptor_t descriptor;
    uint32_t produced = 0u;

    if (audio_ring_init(&ring, history_storage, AUDIO_RING_HISTORY_SAMPLES) != GW_OK) return 1;
    if (audio_event_recorder_init(&recorder, &ring, snapshot) != GW_OK) return 1;
    if (audio_event_recorder_trigger(&recorder, 1u, 10u) != GW_ERR_NOT_READY) failed++;

    while (produced < AUDIO_EVENT_PRE_SAMPLES) {
        uint32_t count = AUDIO_EVENT_PRE_SAMPLES - produced;
        if (count > AUDIO_EVENT_COPY_CHUNK_SAMPLES) count = AUDIO_EVENT_COPY_CHUNK_SAMPLES;
        fill_block(produced);
        if (audio_ring_append(&ring, block, count) != GW_OK) return 1;
        produced += count;
    }
    if (audio_event_recorder_trigger(&recorder, 2u, 5000u) != GW_OK) failed++;
    if (audio_event_recorder_trigger(&recorder, 3u, 5001u) != GW_ERR_BUSY) failed++;

    while (recorder.state != AUDIO_EVENT_STATE_PERSISTING) {
        gw_status_t status = audio_event_recorder_service(&recorder,
                                                           AUDIO_EVENT_COPY_CHUNK_SAMPLES);
        if ((status == GW_ERR_NOT_READY) && (produced < AUDIO_EVENT_TOTAL_SAMPLES)) {
            uint32_t count = AUDIO_EVENT_TOTAL_SAMPLES - produced;
            if (count > AUDIO_EVENT_COPY_CHUNK_SAMPLES) count = AUDIO_EVENT_COPY_CHUNK_SAMPLES;
            fill_block(produced);
            if (audio_ring_append(&ring, block, count) != GW_OK) return 1;
            produced += count;
        } else if ((status != GW_OK) && (status != GW_ERR_NOT_READY) &&
                   (status != GW_ERR_BUSY)) {
            fprintf(stderr, "service failed %d\n", status);
            return 1;
        }
    }

    if ((recorder.copied_samples != AUDIO_EVENT_TOTAL_SAMPLES) ||
        (audio_event_recorder_take_persist_request(&recorder, &descriptor) == 0u) ||
        (descriptor.sample_count != AUDIO_EVENT_TOTAL_SAMPLES) ||
        (descriptor.trigger_sample_seq - descriptor.first_sample_seq != AUDIO_EVENT_PRE_SAMPLES)) {
        failed++;
    }
    for (produced = 0u; produced < AUDIO_EVENT_TOTAL_SAMPLES; ++produced) {
        uint16_t actual = (uint16_t)snapshot[produced * 2u] |
                          ((uint16_t)snapshot[produced * 2u + 1u] << 8u);
        if ((int16_t)actual != (int16_t)(produced & 0x7FFFu)) {
            failed++;
            break;
        }
    }
    if (audio_event_recorder_complete_persist(&recorder, GW_OK) != GW_OK) failed++;
    if (recorder.state != AUDIO_EVENT_STATE_READY) failed++;

    if (failed != 0) return 1;
    puts("audio event pre/post sequence and snapshot contract: PASS");
    return 0;
}
