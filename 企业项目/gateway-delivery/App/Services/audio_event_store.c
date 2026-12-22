/**
 ******************************************************************************
 * @file    audio_event_store.c
 * @brief   录音 NOR 持久化
 * @details 写入并校验 PCM 和描述符，提供恢复读取与已上传标记接口。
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
#include "audio_event_store.h"

#include "gw_crc.h"
#include "ota_layout.h"

#include <stddef.h>
#include <string.h>

#define AUDIO_EVENT_IO_CHUNK_BYTES 512u

/* 进度回调由 StorageTask 提供，用于长时间擦写期间刷新任务心跳。 */
static void store_progress(audio_event_store_progress_fn progress, void *context)
{
    if (progress != NULL) {
        progress(context);
    }
}

/* 写入录音数据和描述符，并按持久化格式提交记录。 */
gw_status_t audio_event_store_persist(gw_spi_nor_t *nor,
                                      const audio_event_descriptor_t *descriptor,
                                      const volatile uint8_t *snapshot,
                                      uint32_t generation,
                                      audio_event_store_progress_fn progress,
                                      void *progress_context)
{
    uint8_t buffer[AUDIO_EVENT_IO_CHUNK_BYTES];
    uint8_t header[AUDIO_EVENT_RECORD_HEADER_BYTES];
    uint32_t address;
    uint32_t byte_offset;
    uint32_t crc;
    gw_status_t status;

    if ((nor == NULL) || (descriptor == NULL) || (snapshot == NULL) ||
        (nor->initialized == 0u) ||
        (descriptor->sample_count != AUDIO_EVENT_TOTAL_SAMPLES)) {
        return GW_ERR_INVALID_ARG;
    }

    /* 按扇区准备录音分区。PCM 写入并校验后才提交描述符。 */
    for (address = OTA_AUDIO_RECORD_BASE;
         address < (OTA_AUDIO_RECORD_BASE + OTA_AUDIO_RECORD_SIZE);
         address += OTA_EXT_FLASH_SECTOR_SIZE) {
        status = gw_spi_nor_erase_sector(nor, address);
        if (status != GW_OK) {
            return status;
        }
        store_progress(progress, progress_context);
    }

    crc = GW_CRC32_INIT;
    /* 按固定工作缓冲大小分段处理 PCM，避免在栈上暂存整段录音。 */
    for (byte_offset = 0u; byte_offset < AUDIO_EVENT_PCM_BYTES;
         byte_offset += AUDIO_EVENT_IO_CHUNK_BYTES) {
        uint32_t chunk_bytes = AUDIO_EVENT_PCM_BYTES - byte_offset;
        uint32_t index;

        if (chunk_bytes > AUDIO_EVENT_IO_CHUNK_BYTES) {
            chunk_bytes = AUDIO_EVENT_IO_CHUNK_BYTES;
        }
        for (index = 0u; index < chunk_bytes; ++index) {
            buffer[index] = snapshot[byte_offset + index];
        }
        crc = gw_crc32_update(crc, buffer, chunk_bytes);
        status = gw_spi_nor_write_erased(nor,
                                         OTA_AUDIO_RECORD_DATA_BASE + byte_offset,
                                         buffer,
                                         chunk_bytes);
        if (status != GW_OK) {
            return status;
        }
        store_progress(progress, progress_context);
    }
    if (gw_crc32_finalize(crc) != descriptor->data_crc32) {
        return GW_ERR_CRC;
    }

    crc = GW_CRC32_INIT;
    /* 按固定工作缓冲大小分段处理 PCM，避免在栈上暂存整段录音。 */
    for (byte_offset = 0u; byte_offset < AUDIO_EVENT_PCM_BYTES;
         byte_offset += AUDIO_EVENT_IO_CHUNK_BYTES) {
        uint32_t chunk_bytes = AUDIO_EVENT_PCM_BYTES - byte_offset;

        if (chunk_bytes > AUDIO_EVENT_IO_CHUNK_BYTES) {
            chunk_bytes = AUDIO_EVENT_IO_CHUNK_BYTES;
        }
        status = gw_spi_nor_read(nor,
                                 OTA_AUDIO_RECORD_DATA_BASE + byte_offset,
                                 buffer,
                                 chunk_bytes);
        if (status != GW_OK) {
            return status;
        }
        crc = gw_crc32_update(crc, buffer, chunk_bytes);
        store_progress(progress, progress_context);
    }
    if (gw_crc32_finalize(crc) != descriptor->data_crc32) {
        return GW_ERR_CRC;
    }

    /* 数据写入并读回校验后才提交头部；无有效头部的半写记录不会被恢复。 */
    status = audio_event_format_encode(header, descriptor, generation);
    if (status != GW_OK) {
        return status;
    }
    status = gw_spi_nor_write_erased(nor,
                                     OTA_AUDIO_RECORD_BASE,
                                     header,
                                     sizeof(header));
    store_progress(progress, progress_context);
    return status;
}

/* 从 NOR 读取并解析录音描述符。 */
gw_status_t audio_event_store_read_header(gw_spi_nor_t *nor,
                                          audio_event_descriptor_t *descriptor,
                                          uint32_t *generation)
{
    uint8_t header[AUDIO_EVENT_RECORD_HEADER_BYTES];
    gw_status_t status;

    if ((nor == NULL) || (descriptor == NULL) || (generation == NULL)) {
        return GW_ERR_INVALID_ARG;
    }
    status = gw_spi_nor_read(nor, OTA_AUDIO_RECORD_BASE, header, sizeof(header));
    if (status != GW_OK) {
        return status;
    }
    return audio_event_format_decode(header, descriptor, generation);
}

/* 按录音 PCM 偏移读取持久化数据。 */
gw_status_t audio_event_store_read_pcm(gw_spi_nor_t *nor,
                                       const audio_event_descriptor_t *descriptor,
                                       volatile uint8_t *snapshot,
                                       audio_event_store_progress_fn progress,
                                       void *progress_context)
{
    uint8_t buffer[AUDIO_EVENT_IO_CHUNK_BYTES];
    uint32_t byte_offset;
    uint32_t crc = GW_CRC32_INIT;

    if ((nor == NULL) || (descriptor == NULL) || (snapshot == NULL) ||
        (nor->initialized == 0u) ||
        (descriptor->sample_count != AUDIO_EVENT_TOTAL_SAMPLES)) {
        return GW_ERR_INVALID_ARG;
    }
    /* 按固定工作缓冲大小分段处理 PCM，避免在栈上暂存整段录音。 */
    for (byte_offset = 0u; byte_offset < AUDIO_EVENT_PCM_BYTES;
         byte_offset += AUDIO_EVENT_IO_CHUNK_BYTES) {
        uint32_t chunk_bytes = AUDIO_EVENT_PCM_BYTES - byte_offset;
        uint32_t index;
        gw_status_t status;

        if (chunk_bytes > AUDIO_EVENT_IO_CHUNK_BYTES) {
            chunk_bytes = AUDIO_EVENT_IO_CHUNK_BYTES;
        }
        status = gw_spi_nor_read(nor, OTA_AUDIO_RECORD_DATA_BASE + byte_offset,
                                 buffer, chunk_bytes);
        if (status != GW_OK) {
            return status;
        }
        crc = gw_crc32_update(crc, buffer, chunk_bytes);
        for (index = 0u; index < chunk_bytes; ++index) {
            snapshot[byte_offset + index] = buffer[index];
        }
        store_progress(progress, progress_context);
    }
    return (gw_crc32_finalize(crc) == descriptor->data_crc32) ? GW_OK : GW_ERR_CRC;
}

/* 修改 NOR 中的已上传标记。 */
gw_status_t audio_event_store_mark_uploaded(gw_spi_nor_t *nor,
                                            uint32_t event_id,
                                            uint32_t upload_cursor)
{
    uint8_t header[AUDIO_EVENT_RECORD_HEADER_BYTES];
    audio_event_descriptor_t descriptor;
    uint32_t generation;
    gw_status_t status;

    status = audio_event_store_read_header(nor, &descriptor, &generation);
    if (status != GW_OK) {
        return status;
    }
    if ((descriptor.record_kind != AUDIO_EVENT_KIND_MANUAL_CAPTURE) ||
        (descriptor.event_id != event_id)) {
        return GW_ERR_INVALID_ARG;
    }
    descriptor.upload_state = AUDIO_EVENT_UPLOAD_COMPLETE;
    descriptor.upload_cursor = upload_cursor;
    status = audio_event_format_encode(header, &descriptor, generation);
    if (status != GW_OK) {
        return status;
    }
    /* 上传标记在头部所在扇区，更新时仅擦写该扇区，不改 PCM 数据区。 */
    status = gw_spi_nor_erase_sector(nor, OTA_AUDIO_RECORD_BASE);
    if (status != GW_OK) {
        return status;
    }
    return gw_spi_nor_write_erased(nor, OTA_AUDIO_RECORD_BASE,
                                   header, sizeof(header));
}
