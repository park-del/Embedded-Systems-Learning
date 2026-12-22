/**
 ******************************************************************************
 * @file    audio_event_format.c
 * @brief   录音持久化描述符格式
 * @details 按固定布局编码录音信息，检查格式标识与 CRC 后恢复描述符。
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
#include "audio_event_format.h"

#include "gw_crc.h"

#include <string.h>

#define HDR_OFF_MAGIC       0u
#define HDR_OFF_SCHEMA      4u
#define HDR_OFF_HEADER_SIZE 6u
#define HDR_OFF_COMMIT      8u
#define HDR_OFF_GENERATION  12u
#define HDR_OFF_EVENT_ID    16u
#define HDR_OFF_RATE        20u
#define HDR_OFF_COUNT       24u
#define HDR_OFF_PRE_COUNT   28u
#define HDR_OFF_POST_COUNT  32u
#define HDR_OFF_FIRST_LO    36u
#define HDR_OFF_FIRST_HI    40u
#define HDR_OFF_TRIGGER_LO  44u
#define HDR_OFF_TRIGGER_HI  48u
#define HDR_OFF_TIMESTAMP   52u
#define HDR_OFF_DATA_CRC    56u
#define HDR_OFF_RECORD_KIND 60u
#define HDR_OFF_UPLOAD_STATE 61u
#define HDR_OFF_UPLOAD_CURSOR 64u
#define HDR_OFF_HEADER_CRC  68u

/* 头部按固定偏移编码为小端序；持久化层在 PCM 读回校验后写入此头部。 */

static void put_u16_le(uint8_t *buffer, uint32_t offset, uint16_t value)
{
    buffer[offset] = (uint8_t)(value & 0xFFu);
    buffer[offset + 1u] = (uint8_t)(value >> 8u);
}

/* 按小端字节序写入 32 位字段。 */
static void put_u32_le(uint8_t *buffer, uint32_t offset, uint32_t value)
{
    buffer[offset] = (uint8_t)(value & 0xFFu);
    buffer[offset + 1u] = (uint8_t)((value >> 8u) & 0xFFu);
    buffer[offset + 2u] = (uint8_t)((value >> 16u) & 0xFFu);
    buffer[offset + 3u] = (uint8_t)(value >> 24u);
}

/* 按小端字节序读取 16 位字段。 */
static uint16_t get_u16_le(const uint8_t *buffer, uint32_t offset)
{
    return (uint16_t)((uint16_t)buffer[offset] |
                      ((uint16_t)buffer[offset + 1u] << 8u));
}

/* 按小端字节序读取 32 位字段。 */
static uint32_t get_u32_le(const uint8_t *buffer, uint32_t offset)
{
    return (uint32_t)buffer[offset] |
           ((uint32_t)buffer[offset + 1u] << 8u) |
           ((uint32_t)buffer[offset + 2u] << 16u) |
           ((uint32_t)buffer[offset + 3u] << 24u);
}

/* 将录音描述符转换成固定小端布局并写入校验值。 */
gw_status_t audio_event_format_encode(uint8_t header[AUDIO_EVENT_RECORD_HEADER_BYTES],
                                      const audio_event_descriptor_t *descriptor,
                                      uint32_t generation)
{
    uint32_t crc;

    if ((header == NULL) || (descriptor == NULL) ||
        (descriptor->sample_rate_hz != AUDIO_EVENT_SAMPLE_RATE_HZ) ||
        (descriptor->sample_count != AUDIO_EVENT_TOTAL_SAMPLES)) {
        return GW_ERR_INVALID_ARG;
    }

    memset(header, 0xFF, AUDIO_EVENT_RECORD_HEADER_BYTES);
    put_u32_le(header, HDR_OFF_MAGIC, AUDIO_EVENT_RECORD_MAGIC);
    put_u16_le(header, HDR_OFF_SCHEMA, AUDIO_EVENT_RECORD_SCHEMA);
    put_u16_le(header, HDR_OFF_HEADER_SIZE, AUDIO_EVENT_RECORD_HEADER_BYTES);
    put_u32_le(header, HDR_OFF_COMMIT, AUDIO_EVENT_RECORD_COMMIT_MARKER);
    put_u32_le(header, HDR_OFF_GENERATION, generation);
    put_u32_le(header, HDR_OFF_EVENT_ID, descriptor->event_id);
    put_u32_le(header, HDR_OFF_RATE, descriptor->sample_rate_hz);
    put_u32_le(header, HDR_OFF_COUNT, descriptor->sample_count);
    put_u32_le(header, HDR_OFF_PRE_COUNT, AUDIO_EVENT_PRE_SAMPLES);
    put_u32_le(header, HDR_OFF_POST_COUNT, AUDIO_EVENT_POST_SAMPLES);
    put_u32_le(header, HDR_OFF_FIRST_LO, (uint32_t)descriptor->first_sample_seq);
    put_u32_le(header, HDR_OFF_FIRST_HI, (uint32_t)(descriptor->first_sample_seq >> 32u));
    put_u32_le(header, HDR_OFF_TRIGGER_LO, (uint32_t)descriptor->trigger_sample_seq);
    put_u32_le(header, HDR_OFF_TRIGGER_HI, (uint32_t)(descriptor->trigger_sample_seq >> 32u));
    put_u32_le(header, HDR_OFF_TIMESTAMP, descriptor->trigger_timestamp_ms);
    put_u32_le(header, HDR_OFF_DATA_CRC, descriptor->data_crc32);
    header[HDR_OFF_RECORD_KIND] = descriptor->record_kind;
    header[HDR_OFF_UPLOAD_STATE] = descriptor->upload_state;
    put_u32_le(header, HDR_OFF_UPLOAD_CURSOR, descriptor->upload_cursor);
    crc = gw_crc32(header, HDR_OFF_HEADER_CRC);
    put_u32_le(header, HDR_OFF_HEADER_CRC, crc);
    return GW_OK;
}

/* 核对格式与校验值后解码录音描述符。 */
gw_status_t audio_event_format_decode(const uint8_t header[AUDIO_EVENT_RECORD_HEADER_BYTES],
                                      audio_event_descriptor_t *descriptor,
                                      uint32_t *generation)
{
    uint32_t expected_crc;

    if ((header == NULL) || (descriptor == NULL) || (generation == NULL)) {
        return GW_ERR_INVALID_ARG;
    }
    if ((get_u32_le(header, HDR_OFF_MAGIC) != AUDIO_EVENT_RECORD_MAGIC) ||
        (get_u16_le(header, HDR_OFF_SCHEMA) != AUDIO_EVENT_RECORD_SCHEMA) ||
        (get_u16_le(header, HDR_OFF_HEADER_SIZE) != AUDIO_EVENT_RECORD_HEADER_BYTES) ||
        (get_u32_le(header, HDR_OFF_COMMIT) != AUDIO_EVENT_RECORD_COMMIT_MARKER)) {
        return GW_ERR_NOT_READY;
    }
    /* CRC 覆盖校验字段之前的头部，空槽和未提交槽已在上方排除。 */
    expected_crc = gw_crc32(header, HDR_OFF_HEADER_CRC);
    if (get_u32_le(header, HDR_OFF_HEADER_CRC) != expected_crc) {
        return GW_ERR_CRC;
    }
    if ((get_u32_le(header, HDR_OFF_RATE) != AUDIO_EVENT_SAMPLE_RATE_HZ) ||
        (get_u32_le(header, HDR_OFF_COUNT) != AUDIO_EVENT_TOTAL_SAMPLES) ||
        (get_u32_le(header, HDR_OFF_PRE_COUNT) != AUDIO_EVENT_PRE_SAMPLES) ||
        (get_u32_le(header, HDR_OFF_POST_COUNT) != AUDIO_EVENT_POST_SAMPLES)) {
        return GW_ERR_UNSUPPORTED;
    }

    *generation = get_u32_le(header, HDR_OFF_GENERATION);
    descriptor->event_id = get_u32_le(header, HDR_OFF_EVENT_ID);
    descriptor->sample_rate_hz = get_u32_le(header, HDR_OFF_RATE);
    descriptor->sample_count = get_u32_le(header, HDR_OFF_COUNT);
    descriptor->first_sample_seq = (uint64_t)get_u32_le(header, HDR_OFF_FIRST_LO) |
                                   ((uint64_t)get_u32_le(header, HDR_OFF_FIRST_HI) << 32u);
    descriptor->trigger_sample_seq = (uint64_t)get_u32_le(header, HDR_OFF_TRIGGER_LO) |
                                     ((uint64_t)get_u32_le(header, HDR_OFF_TRIGGER_HI) << 32u);
    descriptor->trigger_timestamp_ms = get_u32_le(header, HDR_OFF_TIMESTAMP);
    descriptor->data_crc32 = get_u32_le(header, HDR_OFF_DATA_CRC);
    descriptor->record_kind = header[HDR_OFF_RECORD_KIND];
    descriptor->upload_state = header[HDR_OFF_UPLOAD_STATE];
    descriptor->reserved = 0u;
    descriptor->upload_cursor = get_u32_le(header, HDR_OFF_UPLOAD_CURSOR);
    return GW_OK;
}
