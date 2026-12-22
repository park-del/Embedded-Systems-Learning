/**
 ******************************************************************************
 * @file    gw_ota_metadata.c
 * @brief   OTA 元数据编解码与日志提交
 * @details 检查记录格式和校验信息，以代次和提交标记选择有效元数据。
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
#include "gw_ota_metadata.h"

#include "gw_crc.h"

#include <string.h>

/* OTA 元数据双槽记录 128 B，小端；schema 2 含两个 32 B SHA-256。
 * offset 0 magic(4), 4 schema(2), 8 generation(4), 12 state(1), 16 target_version(4)。
 * 20 image_size(4), 24 downloaded_bytes(4), 28 image_crc32(4), 32 backup_size(4), 36 backup_crc32(4)。
 * 40 trial_attempts(1), 42 last_error(2), 44 image_sha256(32), 76 backup_sha256(32)。
 * 120 record_crc32(4), 124 commit_marker(4)；空位填 0xFF；CRC32 覆盖 0..119，marker 最后写。
 */

#define META_OFF_MAGIC 0u
#define META_OFF_SCHEMA 4u
#define META_OFF_GENERATION 8u
#define META_OFF_STATE 12u
#define META_OFF_TARGET_VERSION 16u
#define META_OFF_IMAGE_SIZE 20u
#define META_OFF_DOWNLOADED_BYTES 24u
#define META_OFF_IMAGE_CRC32 28u
#define META_OFF_BACKUP_SIZE 32u
#define META_OFF_BACKUP_CRC32 36u
#define META_OFF_TRIAL_ATTEMPTS 40u
#define META_OFF_LAST_ERROR 42u
#define META_OFF_IMAGE_SHA256 44u
#define META_OFF_BACKUP_SHA256 76u
#define META_OFF_RECORD_CRC32 120u
#define META_OFF_COMMIT 124u

/* 按小端字节序写入 16 位字段。 */
static void put_u16_le(uint8_t *buffer, uint32_t offset, uint16_t value)
{
    buffer[offset] = (uint8_t)(value & 0xFFu);
    buffer[offset + 1u] = (uint8_t)((value >> 8u) & 0xFFu);
}

/* 按小端字节序写入 32 位字段。 */
static void put_u32_le(uint8_t *buffer, uint32_t offset, uint32_t value)
{
    buffer[offset] = (uint8_t)(value & 0xFFu);
    buffer[offset + 1u] = (uint8_t)((value >> 8u) & 0xFFu);
    buffer[offset + 2u] = (uint8_t)((value >> 16u) & 0xFFu);
    buffer[offset + 3u] = (uint8_t)((value >> 24u) & 0xFFu);
}

/* 按小端字节序读取 16 位字段。 */
static uint16_t get_u16_le(const uint8_t *buffer, uint32_t offset)
{
    return (uint16_t)((uint16_t)buffer[offset] | ((uint16_t)buffer[offset + 1u] << 8u));
}

/* 按小端字节序读取 32 位字段。 */
static uint32_t get_u32_le(const uint8_t *buffer, uint32_t offset)
{
    return ((uint32_t)buffer[offset]) |
           ((uint32_t)buffer[offset + 1u] << 8u) |
           ((uint32_t)buffer[offset + 2u] << 16u) |
           ((uint32_t)buffer[offset + 3u] << 24u);
}

/* 将升级元数据编码成固定小端布局并生成校验值。 */
gw_status_t gw_ota_metadata_encode(const ota_metadata_view_t *meta,
                                   uint8_t *record,
                                   uint32_t record_size)
{
    uint32_t crc;

    if ((meta == 0) || (record == 0) || (record_size < OTA_METADATA_RECORD_SIZE)) {
        return GW_ERR_INVALID_ARG;
    }
    if (meta->image_size > OTA_APP_MAX_SIZE) {
        return GW_ERR_OVERFLOW;
    }

    (void)memset(record, 0xFF, record_size);
    put_u32_le(record, META_OFF_MAGIC, OTA_METADATA_MAGIC);
    put_u16_le(record, META_OFF_SCHEMA, OTA_METADATA_SCHEMA_VERSION);
    put_u32_le(record, META_OFF_GENERATION, meta->generation);
    record[META_OFF_STATE] = meta->state;
    put_u32_le(record, META_OFF_TARGET_VERSION, meta->target_version);
    put_u32_le(record, META_OFF_IMAGE_SIZE, meta->image_size);
    put_u32_le(record, META_OFF_DOWNLOADED_BYTES, meta->downloaded_bytes);
    put_u32_le(record, META_OFF_IMAGE_CRC32, meta->image_crc32);
    put_u32_le(record, META_OFF_BACKUP_SIZE, meta->backup_size);
    put_u32_le(record, META_OFF_BACKUP_CRC32, meta->backup_crc32);
    record[META_OFF_TRIAL_ATTEMPTS] = meta->trial_attempts;
    put_u16_le(record, META_OFF_LAST_ERROR, meta->last_error);
    (void)memcpy(&record[META_OFF_IMAGE_SHA256], meta->image_sha256, OTA_IMAGE_SHA256_SIZE);
    (void)memcpy(&record[META_OFF_BACKUP_SHA256], meta->backup_sha256, OTA_IMAGE_SHA256_SIZE);

    crc = gw_crc32(record, META_OFF_RECORD_CRC32);
    put_u32_le(record, META_OFF_RECORD_CRC32, crc);
    /* commit marker 最后写：NOR 只能 1→0，半写入记录不会带合法 marker。 */
    put_u32_le(record, META_OFF_COMMIT, OTA_METADATA_COMMIT_MARKER);
    return GW_OK;
}

/* 校验并解析升级元数据槽。 */
gw_status_t gw_ota_metadata_decode(const uint8_t *record,
                                   uint32_t record_size,
                                   ota_metadata_view_t *out)
{
    uint32_t expected_crc;
    uint32_t actual_crc;

    if ((record == 0) || (out == 0) || (record_size < OTA_METADATA_RECORD_SIZE)) {
        return GW_ERR_INVALID_ARG;
    }
    if (get_u32_le(record, META_OFF_MAGIC) != OTA_METADATA_MAGIC) {
        return GW_ERR_NOT_READY;
    }
    if (get_u16_le(record, META_OFF_SCHEMA) != OTA_METADATA_SCHEMA_VERSION) {
        return GW_ERR_UNSUPPORTED;
    }
    if (get_u32_le(record, META_OFF_COMMIT) != OTA_METADATA_COMMIT_MARKER) {
        return GW_ERR_NOT_READY;
    }

    expected_crc = get_u32_le(record, META_OFF_RECORD_CRC32);
    actual_crc = gw_crc32(record, META_OFF_RECORD_CRC32);
    if (expected_crc != actual_crc) {
        return GW_ERR_CRC;
    }

    (void)memset(out, 0, sizeof(*out));
    out->generation = get_u32_le(record, META_OFF_GENERATION);
    out->state = record[META_OFF_STATE];
    out->target_version = get_u32_le(record, META_OFF_TARGET_VERSION);
    out->image_size = get_u32_le(record, META_OFF_IMAGE_SIZE);
    out->downloaded_bytes = get_u32_le(record, META_OFF_DOWNLOADED_BYTES);
    out->image_crc32 = get_u32_le(record, META_OFF_IMAGE_CRC32);
    out->backup_size = get_u32_le(record, META_OFF_BACKUP_SIZE);
    out->backup_crc32 = get_u32_le(record, META_OFF_BACKUP_CRC32);
    out->trial_attempts = record[META_OFF_TRIAL_ATTEMPTS];
    out->last_error = get_u16_le(record, META_OFF_LAST_ERROR);
    (void)memcpy(out->image_sha256, &record[META_OFF_IMAGE_SHA256], OTA_IMAGE_SHA256_SIZE);
    (void)memcpy(out->backup_sha256, &record[META_OFF_BACKUP_SHA256], OTA_IMAGE_SHA256_SIZE);

    if (out->image_size > OTA_APP_MAX_SIZE) {
        return GW_ERR_OVERFLOW;
    }
    return GW_OK;
}

/* 读取一个元数据槽并检查内容是否有效。 */
static gw_status_t journal_read_slot(const gw_ota_journal_t *journal,
                                     uint8_t slot,
                                     ota_metadata_view_t *out)
{
    uint8_t record[OTA_METADATA_RECORD_SIZE];

    if (journal->ops.read_slot(journal->ops.context, slot, record, sizeof(record)) != GW_OK) {
        return GW_ERR_IO;
    }
    return gw_ota_metadata_decode(record, sizeof(record), out);
}

/* 初始化双槽元数据日志上下文。 */
gw_status_t gw_ota_journal_init(gw_ota_journal_t *journal, const gw_ota_journal_ops_t *ops)
{
    if ((journal == 0) || (ops == 0) || (ops->read_slot == 0) || (ops->write_slot == 0)) {
        return GW_ERR_INVALID_ARG;
    }

    (void)memset(journal, 0, sizeof(*journal));
    journal->ops = *ops;
    return GW_OK;
}

/* 读取两个槽并选择较新的有效元数据。 */
gw_status_t gw_ota_journal_load(gw_ota_journal_t *journal, ota_metadata_view_t *out)
{
    ota_metadata_view_t view;
    ota_metadata_view_t best;
    uint8_t best_slot = 0u;
    uint32_t best_generation = 0u;
    uint8_t found = 0u;

    if (journal == 0) {
        return GW_ERR_INVALID_ARG;
    }

    journal->has_valid = 0u;
    journal->active_slot = 0u;
    journal->last_generation = 0u;
    (void)memset(&best, 0, sizeof(best));

    for (uint8_t slot = 0u; slot < GW_OTA_JOURNAL_SLOT_COUNT; ++slot) {
        if (journal_read_slot(journal, slot, &view) != GW_OK) {
            continue;
        }
        /* 同代次时取后一个槽位；两个槽位独立校验，损坏槽位自动被跳过。 */
        if ((found == 0u) || (view.generation >= best_generation)) {
            best = view;
            best_generation = view.generation;
            best_slot = slot;
            found = 1u;
        }
    }

    if (found == 0u) {
        return GW_ERR_NOT_READY;
    }

    journal->has_valid = 1u;
    journal->active_slot = best_slot;
    journal->last_generation = best_generation;
    if (out != 0) {
        *out = best;
    }
    return GW_OK;
}

/* 向另一个槽提交下一代元数据，完成后才更新活动槽。 */
gw_status_t gw_ota_journal_commit(gw_ota_journal_t *journal, const ota_metadata_view_t *meta)
{
    uint8_t record[OTA_METADATA_RECORD_SIZE];
    uint8_t verify[OTA_METADATA_RECORD_SIZE];
    ota_metadata_view_t written;
    ota_metadata_view_t readback;
    gw_status_t status;
    uint8_t target_slot;
    uint32_t generation;

    if ((journal == 0) || (meta == 0)) {
        return GW_ERR_INVALID_ARG;
    }

    /* 永远写非活动槽：活动槽里的唯一有效记录在整个提交过程中保持不变。 */
    target_slot = (journal->has_valid != 0u) ? (uint8_t)(1u - journal->active_slot) : 0u;
    generation = journal->last_generation + 1u;

    written = *meta;
    written.generation = generation;

    status = gw_ota_metadata_encode(&written, record, sizeof(record));
    if (status != GW_OK) {
        return status;
    }

    status = journal->ops.write_slot(journal->ops.context, target_slot, record, sizeof(record));
    if (status != GW_OK) {
        return GW_ERR_IO;
    }

    status = journal->ops.read_slot(journal->ops.context, target_slot, verify, sizeof(verify));
    if (status != GW_OK) {
        return GW_ERR_IO;
    }
    status = gw_ota_metadata_decode(verify, sizeof(verify), &readback);
    if (status != GW_OK) {
        return status;
    }
    if (readback.generation != generation) {
        return GW_ERR_CRC;
    }

    journal->active_slot = target_slot;
    journal->has_valid = 1u;
    journal->last_generation = generation;
    return GW_OK;
}

/* 读取当前有效元数据的槽编号。 */
uint8_t gw_ota_journal_active_slot(const gw_ota_journal_t *journal)
{
    if (journal == 0) {
        return 0u;
    }
    return journal->active_slot;
}

/* 检查是否已找到可用的元数据。 */
uint8_t gw_ota_journal_has_valid(const gw_ota_journal_t *journal)
{
    if (journal == 0) {
        return 0u;
    }
    return journal->has_valid;
}

/* 读取当前元数据代数。 */
uint32_t gw_ota_journal_generation(const gw_ota_journal_t *journal)
{
    if (journal == 0) {
        return 0u;
    }
    return journal->last_generation;
}
