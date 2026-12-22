/**
 ******************************************************************************
 * @file    gw_ota_storage.c
 * @brief   OTA NOR 存储适配
 * @details 绑定暂存区和元数据日志的读写接口，检查范围并维护下载提交状态。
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
#include "gw_ota_storage.h"

#include <string.h>

/* OTA staging 与元数据日志；地址由 ota_layout.h 推导并校验边界。
 * staging 写后读回通过才返回 GW_OK，管理器据此确认 ACK。
 * 双槽日志先验证新槽，保留旧槽直至提交完成。
 * 复位续传按镜像 size + crc32 匹配，不依赖 transfer_id。
 */

/** 元数据槽位地址：A/B 各占一个 4 KiB 扇区。 */
#define OTA_METADATA_SLOT_ADDRESS(slot) \
    (OTA_META_BASE + ((uint32_t)(slot) * OTA_EXT_FLASH_SECTOR_SIZE))

/* 拒绝越过 OTA 暂存分区的读写范围。 */
static gw_status_t staging_range_check(uint32_t offset, uint32_t length)
{
    if (ota_range_is_inside(OTA_STAGING_BASE, OTA_STAGING_SIZE, offset, length) == 0u) {
        return GW_ERR_OVERFLOW;
    }
    return GW_OK;
}

/** 把 manifest 的 4 字节版本号打包成 u32，供元数据与状态上报使用。 */
static uint32_t pack_version(const gw_ota_manifest_t *manifest)
{
    return ((uint32_t)manifest->version[0] << 24u) |
           ((uint32_t)manifest->version[1] << 16u) |
           ((uint32_t)manifest->version[2] << 8u) |
           ((uint32_t)manifest->version[3]);
}

/* 绑定 NOR 回调和 OTA 暂存范围。 */
gw_status_t gw_ota_staging_init(gw_ota_staging_t *staging, const gw_ota_flash_ops_t *flash)
{
    if ((staging == 0) || (flash == 0) || (flash->read == 0) ||
        (flash->erase_sector == 0) || (flash->write == 0)) {
        return GW_ERR_INVALID_ARG;
    }

    (void)memset(staging, 0, sizeof(*staging));
    staging->flash = *flash;
    return GW_OK;
}

/* 按 OTA 暂存区约束擦除接收空间。 */
gw_status_t gw_ota_staging_erase(gw_ota_staging_t *staging, uint32_t image_size)
{
    uint32_t erase_length;

    if ((staging == 0) || (staging->flash.erase_sector == 0)) {
        return GW_ERR_INVALID_ARG;
    }
    if ((image_size == 0u) || (image_size > OTA_APP_MAX_SIZE) || (image_size > OTA_STAGING_SIZE)) {
        return GW_ERR_OVERFLOW;
    }

    /*
     * 逐扇区擦除而不是 Chip Erase：既避免整片擦除长时间阻塞，
     * 也避免抹掉同片上的音频事件存储与离线缓存。
     */
    erase_length = (image_size + OTA_EXT_FLASH_SECTOR_SIZE - 1u) & ~(OTA_EXT_FLASH_SECTOR_SIZE - 1u);
    for (uint32_t offset = 0u; offset < erase_length; offset += OTA_EXT_FLASH_SECTOR_SIZE) {
        gw_status_t status = staging->flash.erase_sector(staging->flash.context,
                                                        OTA_STAGING_BASE + offset);
        if (status != GW_OK) {
            return status;
        }
    }
    return GW_OK;
}

/* 按偏移写入升级数据，先校验暂存范围。 */
gw_status_t gw_ota_staging_write(gw_ota_staging_t *staging,
                                 uint32_t offset,
                                 const uint8_t *data,
                                 uint32_t length)
{
    gw_status_t status;
    uint8_t verify[256];
    uint32_t consumed = 0u;

    if ((staging == 0) || (staging->flash.write == 0) || (data == 0)) {
        return GW_ERR_INVALID_ARG;
    }
    status = staging_range_check(offset, length);
    if (status != GW_OK) {
        return status;
    }

    status = staging->flash.write(staging->flash.context, OTA_STAGING_BASE + offset, data, length);
    if (status != GW_OK) {
        return status;
    }

    /* 分片读回比较，避免在栈上开 1 KiB 校验缓冲。 */
    while (consumed < length) {
        uint32_t chunk = length - consumed;
        if (chunk > (uint32_t)sizeof(verify)) {
            chunk = (uint32_t)sizeof(verify);
        }

        status = staging->flash.read(staging->flash.context,
                                     OTA_STAGING_BASE + offset + consumed,
                                     verify,
                                     chunk);
        if (status != GW_OK) {
            return status;
        }
        if (memcmp(verify, &data[consumed], chunk) != 0) {
            return GW_ERR_CRC;
        }
        consumed += chunk;
    }

    return GW_OK;
}

/* 按偏移读取升级数据，先校验暂存范围。 */
gw_status_t gw_ota_staging_read(gw_ota_staging_t *staging,
                                uint32_t offset,
                                uint8_t *data,
                                uint32_t length)
{
    gw_status_t status;

    if ((staging == 0) || (staging->flash.read == 0) || (data == 0)) {
        return GW_ERR_INVALID_ARG;
    }
    status = staging_range_check(offset, length);
    if (status != GW_OK) {
        return status;
    }
    return staging->flash.read(staging->flash.context, OTA_STAGING_BASE + offset, data, length);
}

/* ---------------- 元数据日志绑定 ---------------- */

static gw_status_t journal_read_slot(void *context, uint8_t slot, uint8_t *record, uint32_t length)
{
    const gw_ota_flash_ops_t *flash = (const gw_ota_flash_ops_t *)context;

    if (slot >= GW_OTA_JOURNAL_SLOT_COUNT) {
        return GW_ERR_INVALID_ARG;
    }
    return flash->read(flash->context, OTA_METADATA_SLOT_ADDRESS(slot), record, length);
}

/* 擦写指定的元数据槽，供双槽提交使用。 */
static gw_status_t journal_write_slot(void *context,
                                      uint8_t slot,
                                      const uint8_t *record,
                                      uint32_t length)
{
    const gw_ota_flash_ops_t *flash = (const gw_ota_flash_ops_t *)context;
    uint32_t address;
    gw_status_t status;

    if (slot >= GW_OTA_JOURNAL_SLOT_COUNT) {
        return GW_ERR_INVALID_ARG;
    }
    if (length > OTA_EXT_FLASH_SECTOR_SIZE) {
        return GW_ERR_OVERFLOW;
    }

    address = OTA_METADATA_SLOT_ADDRESS(slot);

    /*
     * 单条记录只占一个扇区的前 128 字节。commit marker 位于最后 4 字节，
     * 必须在正文写完后单独编程：若正文写入期间掉电，marker 仍保持 0xFF，
     * 启动扫描不会把半条记录误认为有效。旧活动槽在整个过程都未被擦除。
     */
    status = flash->erase_sector(flash->context, address);
    if (status != GW_OK) {
        return status;
    }
    if (length < OTA_METADATA_RECORD_SIZE) {
        return GW_ERR_INVALID_ARG;
    }
    status = flash->write(flash->context,
                          address,
                          record,
                          OTA_METADATA_RECORD_SIZE - sizeof(uint32_t));
    if (status != GW_OK) {
        return status;
    }
    return flash->write(flash->context,
                        address + OTA_METADATA_RECORD_SIZE - sizeof(uint32_t),
                        &record[OTA_METADATA_RECORD_SIZE - sizeof(uint32_t)],
                        sizeof(uint32_t));
}

/* 将 NOR 槽读写接口绑定到元数据日志。 */
gw_status_t gw_ota_journal_bind(gw_ota_journal_t *journal, const gw_ota_flash_ops_t *flash)
{
    gw_ota_journal_ops_t ops;

    if ((journal == 0) || (flash == 0) || (flash->read == 0) ||
        (flash->erase_sector == 0) || (flash->write == 0)) {
        return GW_ERR_INVALID_ARG;
    }

    ops.context = (void *)flash;
    ops.read_slot = journal_read_slot;
    ops.write_slot = journal_write_slot;
    return gw_ota_journal_init(journal, &ops);
}

/* ---------------- 会话存储桥 ---------------- */

gw_status_t gw_ota_store_init(gw_ota_store_t *store, const gw_ota_flash_ops_t *flash)
{
    gw_status_t status;

    if (store == 0) {
        return GW_ERR_INVALID_ARG;
    }

    (void)memset(store, 0, sizeof(*store));
    status = gw_ota_staging_init(&store->staging, flash);
    if (status != GW_OK) {
        return status;
    }
    return gw_ota_journal_bind(&store->journal, &store->staging.flash);
}

/* 从元数据恢复 OTA 状态和可续传进度。 */
gw_status_t gw_ota_store_recover(gw_ota_store_t *store)
{
    if (store == 0) {
        return GW_ERR_INVALID_ARG;
    }

    return gw_ota_journal_load(&store->journal, &store->progress);
}

/* 将 OTA 阶段变化持久化到日志。 */
gw_status_t gw_ota_store_commit_state(gw_ota_store_t *store, uint8_t state)
{
    if (store == 0) {
        return GW_ERR_INVALID_ARG;
    }

    store->progress.state = state;
    return gw_ota_journal_commit(&store->journal, &store->progress);
}

/* 记录旧 App 备份的长度和校验信息。 */
gw_status_t gw_ota_store_set_backup(gw_ota_store_t *store,
                                    uint32_t backup_size,
                                    uint32_t backup_crc32,
                                    const uint8_t backup_sha256[OTA_IMAGE_SHA256_SIZE])
{
    if ((store == 0) || (backup_sha256 == 0)) {
        return GW_ERR_INVALID_ARG;
    }
    if ((backup_size == 0u) || (backup_size > OTA_APP_MAX_SIZE)) {
        return GW_ERR_OVERFLOW;
    }

    store->progress.backup_size = backup_size;
    store->progress.backup_crc32 = backup_crc32;
    (void)memcpy(store->progress.backup_sha256, backup_sha256, OTA_IMAGE_SHA256_SIZE);

    return gw_ota_journal_commit(&store->journal, &store->progress);
}

/* 为 OTA 管理器提供暂存区擦除回调。 */
static gw_status_t store_erase(void *context, uint32_t image_size)
{
    gw_ota_store_t *store = (gw_ota_store_t *)context;

    return gw_ota_staging_erase(&store->staging, image_size);
}

/* 为 OTA 管理器提供暂存区写入回调。 */
static gw_status_t store_write(void *context, uint32_t offset, const uint8_t *data, uint32_t length)
{
    gw_ota_store_t *store = (gw_ota_store_t *)context;

    return gw_ota_staging_write(&store->staging, offset, data, length);
}

/* 为 OTA 管理器提供暂存区读回回调。 */
static gw_status_t store_read(void *context, uint32_t offset, uint8_t *data, uint32_t length)
{
    gw_ota_store_t *store = (gw_ota_store_t *)context;

    return gw_ota_staging_read(&store->staging, offset, data, length);
}

/* 把 OTA 接收进度写入元数据。 */
static gw_status_t store_commit_progress(void *context,
                                         uint32_t next_expected_seq,
                                         uint32_t committed_offset,
                                         const gw_ota_manifest_t *manifest)
{
    gw_ota_store_t *store = (gw_ota_store_t *)context;
    uint32_t stride;
    uint8_t must_commit;

    if ((store == 0) || (manifest == 0)) {
        return GW_ERR_INVALID_ARG;
    }

    store->progress.state = OTA_STATE_DOWNLOADING;
    store->progress.target_version = pack_version(manifest);
    store->progress.image_size = manifest->firmware_size;
    store->progress.image_crc32 = manifest->firmware_crc32;
    store->progress.downloaded_bytes = committed_offset;
    /*
     * SHA-256 必须随进度一起落盘：BIN 自身不带哈希，manifest 也不会持久化，
     * 因此元数据记录是 Bootloader 安装时唯一的镜像身份来源。
     */
    (void)memcpy(store->progress.image_sha256,
                 manifest->firmware_sha256,
                 OTA_IMAGE_SHA256_SIZE);

    stride = (store->commit_stride == 0u) ? 1u : store->commit_stride;

    /*
     * 每 stride 块及整镜像完成时提交进度；中间块掉电后由服务器重传。
     */
    must_commit = ((next_expected_seq % stride) == 0u) ||
                  (committed_offset >= manifest->firmware_size);

    if (must_commit == 0u) {
        return GW_OK;
    }

    return gw_ota_journal_commit(&store->journal, &store->progress);
}

/* 组装 OTA 管理器使用的存储回调表。 */
gw_status_t gw_ota_store_make_ops(gw_ota_store_t *store, gw_ota_storage_ops_t *ops)
{
    if ((store == 0) || (ops == 0)) {
        return GW_ERR_INVALID_ARG;
    }

    ops->context = store;
    ops->erase = store_erase;
    ops->write = store_write;
    ops->read = store_read;
    ops->commit_progress = store_commit_progress;
    return GW_OK;
}

/* 读取持久化 OTA 进度。 */
void gw_ota_store_get_progress(const gw_ota_store_t *store, ota_metadata_view_t *progress)
{
    if ((store == 0) || (progress == 0)) {
        return;
    }
    *progress = store->progress;
}

/* 核对清单与已保存进度的身份和边界，决定能否续传。 */
gw_status_t gw_ota_store_match_resume(const gw_ota_store_t *store,
                                      const gw_ota_manifest_t *manifest,
                                      uint32_t *out_offset)
{
    const ota_metadata_view_t *progress;

    if ((store == 0) || (manifest == 0)) {
        return GW_ERR_INVALID_ARG;
    }

    progress = &store->progress;
    if (progress->state != OTA_STATE_DOWNLOADING) {
        return GW_ERR_NOT_READY;
    }
    if ((progress->image_size != manifest->firmware_size) ||
        (progress->image_crc32 != manifest->firmware_crc32)) {
        return GW_ERR_NOT_READY;
    }
    if ((progress->downloaded_bytes == 0u) ||
        (progress->downloaded_bytes >= manifest->firmware_size)) {
        return GW_ERR_NOT_READY;
    }

    if (out_offset != 0) {
        *out_offset = progress->downloaded_bytes;
    }
    return GW_OK;
}
