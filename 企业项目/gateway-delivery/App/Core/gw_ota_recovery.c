/**
 ******************************************************************************
 * @file    gw_ota_recovery.c
 * @brief   运行镜像备份与恢复准备
 * @details 测量当前镜像并生成备份摘要，准备后续安装依赖的恢复信息。
 *          使用约束与原有说明：
 *          测量当前 App 镜像并准备外部 Flash 备份。
 *          源读取、备份分区访问和进度上报由调用方注入，主机测试可用内存数组替代硬件。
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
#include "gw_ota_recovery.h"

#include "gw_crc.h"
#include "gw_sha256.h"

#include <string.h>



/** 反向测长的最小步长：按字节扫描，避免依赖镜像长度是 4 的倍数。 */
#define GW_OTA_RECOVERY_SCAN_CHUNK 512u

/**
 * @brief 上报一次进度；未绑定回调时无操作。
 *
 * 擦除、写入和回读期间任务无法返回主循环。调用方借此更新 StorageTask
 * 心跳；回调本身必须保持短执行时间。
 */
static void report_progress(gw_ota_recovery_t *recovery, uint32_t done, uint32_t total)
{
    if (recovery->progress != 0) {
        recovery->progress(recovery->progress_context, done, total);
    }
}

/* 绑定回滚备份路径所需的存储接口。 */
gw_status_t gw_ota_recovery_init(gw_ota_recovery_t *recovery,
                                 gw_ota_recovery_source_fn read_source,
                                 void *source_context,
                                 const gw_ota_flash_ops_t *backup_flash,
                                 gw_ota_recovery_progress_fn progress,
                                 void *progress_context)
{
    if ((recovery == 0) || (read_source == 0) || (backup_flash == 0)) {
        return GW_ERR_INVALID_ARG;
    }
    if ((backup_flash->read == 0) || (backup_flash->erase_sector == 0) || (backup_flash->write == 0)) {
        return GW_ERR_INVALID_ARG;
    }

    (void)memset(recovery, 0, sizeof(*recovery));
    recovery->read_source = read_source;
    recovery->source_context = source_context;
    recovery->backup = *backup_flash;
    /* progress 允许为 NULL：调用方明确表示不需要进度上报。 */
    recovery->progress = progress;
    recovery->progress_context = progress_context;
    return GW_OK;
}

/**
 * @brief 反向扫描求镜像真实长度。
 *
 * 从 search_limit 起按块反向读取，找到块内最后一个非 0xFF 字节即可停。
 * 返回的是 `[0, size)` 中 size 的最小值，使 `[size, search_limit)` 全为 0xFF。
 */
static gw_status_t measure_image_size(gw_ota_recovery_t *recovery,
                                      uint32_t search_limit,
                                      uint32_t *out_size)
{
    uint32_t window_end = search_limit;

    if ((out_size == 0) || (search_limit == 0u) || (search_limit > OTA_APP_MAX_SIZE)) {
        return GW_ERR_INVALID_ARG;
    }

    while (window_end > 0u) {
        uint32_t window_start = (window_end > GW_OTA_RECOVERY_SCAN_CHUNK)
                                    ? (window_end - GW_OTA_RECOVERY_SCAN_CHUNK)
                                    : 0u;
        uint32_t window_length = window_end - window_start;

        if (recovery->read_source(recovery->source_context,
                                  window_start,
                                  recovery->buffer,
                                  window_length) != GW_OK) {
            return GW_ERR_IO;
        }

        for (uint32_t i = window_length; i > 0u; --i) {
            if (recovery->buffer[i - 1u] != 0xFFu) {
                *out_size = window_start + i;
                return GW_OK;
            }
        }

        window_end = window_start;
    }

    /* 整段都是 0xFF：没有正在运行的镜像可备份。 */
    *out_size = 0u;
    return GW_ERR_NOT_READY;
}

/* 检查当前 App 向量并测量现有镜像。 */
gw_status_t gw_ota_recovery_measure(gw_ota_recovery_t *recovery,
                                    uint32_t search_limit,
                                    gw_ota_recovery_result_t *result)
{
    gw_sha256_ctx_t sha;
    uint32_t offset = 0u;
    uint32_t crc;
    uint32_t size = 0u;
    gw_status_t status;

    if ((recovery == 0) || (result == 0) || (recovery->read_source == 0)) {
        return GW_ERR_INVALID_ARG;
    }

    (void)memset(result, 0, sizeof(*result));

    status = measure_image_size(recovery, search_limit, &size);
    if (status != GW_OK) {
        return status;
    }

    /* 擦除开始前刷新一次心跳，避免与前一阶段的等待时间累积。 */
    report_progress(recovery, size, search_limit);

    gw_sha256_init(&sha);
    crc = GW_CRC32_INIT;
    while (offset < size) {
        uint32_t want = size - offset;

        if (want > GW_OTA_RECOVERY_CHUNK_BYTES) {
            want = GW_OTA_RECOVERY_CHUNK_BYTES;
        }
        if (recovery->read_source(recovery->source_context,
                                  offset,
                                  recovery->buffer,
                                  want) != GW_OK) {
            return GW_ERR_IO;
        }
        gw_sha256_update(&sha, recovery->buffer, want);
        crc = gw_crc32_update(crc, recovery->buffer, want);
        offset += want;
        report_progress(recovery, offset, size);
    }
    gw_sha256_finalize(&sha, result->backup_sha256);

    result->backup_size = size;
    result->backup_crc32 = gw_crc32_finalize(crc);
    return GW_OK;
}

/* 把旧 App 按块复制到外部 NOR 备份区。 */
gw_status_t gw_ota_recovery_backup(gw_ota_recovery_t *recovery,
                                   const gw_ota_recovery_result_t *result)
{
    gw_sha256_ctx_t sha;
    gw_status_t status;
    uint32_t erase_length;
    uint32_t offset = 0u;

    if ((recovery == 0) || (result == 0)) {
        return GW_ERR_INVALID_ARG;
    }
    if ((result->backup_size == 0u) || (result->backup_size > OTA_APP_MAX_SIZE) ||
        (result->backup_size > OTA_BACKUP_SIZE)) {
        return GW_ERR_OVERFLOW;
    }

    /* 逐扇区擦除，不做整片擦除：同一片 NOR 上还压着 staging 与音频事件存储。 */
    erase_length = (result->backup_size + OTA_EXT_FLASH_SECTOR_SIZE - 1u) &
                   ~(OTA_EXT_FLASH_SECTOR_SIZE - 1u);
    for (uint32_t sector = 0u; sector < erase_length; sector += OTA_EXT_FLASH_SECTOR_SIZE) {
        status = recovery->backup.erase_sector(recovery->backup.context,
                                               OTA_BACKUP_BASE + sector);
        if (status != GW_OK) {
            return status;
        }
        /*
         * 每擦除一个扇区报告进度；单扇区最坏 400 ms 决定喂狗空窗。
         */
        report_progress(recovery, sector + OTA_EXT_FLASH_SECTOR_SIZE, erase_length);
    }

    /*
     * 搬运并逐块读回比较。顺序与前一步一致：先写后验，任何一块不符立刻失败，
     * 绝不把"写调用返回 OK"当成"数据已落盘"。
     */
    while (offset < result->backup_size) {
        uint32_t want = result->backup_size - offset;

        if (want > GW_OTA_RECOVERY_CHUNK_BYTES) {
            want = GW_OTA_RECOVERY_CHUNK_BYTES;
        }
        if (recovery->read_source(recovery->source_context,
                                  offset,
                                  recovery->buffer,
                                  want) != GW_OK) {
            return GW_ERR_IO;
        }
        status = recovery->backup.write(recovery->backup.context,
                                       OTA_BACKUP_BASE + offset,
                                       recovery->buffer,
                                       want);
        if (status != GW_OK) {
            return status;
        }
        offset += want;
        report_progress(recovery, offset, result->backup_size);
    }

    /* 回读备份并重算 SHA-256，校验通过后供 Bootloader 核对回滚镜像。 */
    gw_sha256_init(&sha);
    offset = 0u;
    while (offset < result->backup_size) {
        uint32_t want = result->backup_size - offset;

        if (want > GW_OTA_RECOVERY_CHUNK_BYTES) {
            want = GW_OTA_RECOVERY_CHUNK_BYTES;
        }
        if (recovery->backup.read(recovery->backup.context,
                                  OTA_BACKUP_BASE + offset,
                                  recovery->buffer,
                                  want) != GW_OK) {
            return GW_ERR_IO;
        }
        gw_sha256_update(&sha, recovery->buffer, want);
        offset += want;
        report_progress(recovery, offset, result->backup_size);
    }
    gw_sha256_finalize(&sha, recovery->digest);

    if (memcmp(recovery->digest, result->backup_sha256, GW_SHA256_DIGEST_SIZE) != 0) {
        return GW_ERR_CRC;
    }
    return GW_OK;
}

/* 安装新固件前准备旧 App 的回滚数据。 */
gw_status_t gw_ota_prepare_recovery(gw_ota_recovery_t *recovery,
                                    gw_ota_store_t *store,
                                    uint32_t search_limit,
                                    gw_ota_recovery_result_t *result)
{
    gw_status_t status;

    if ((recovery == 0) || (store == 0) || (result == 0)) {
        return GW_ERR_INVALID_ARG;
    }

    status = gw_ota_recovery_measure(recovery, search_limit, result);
    if (status != GW_OK) {
        return status;
    }

    status = gw_ota_recovery_backup(recovery, result);
    if (status != GW_OK) {
        return status;
    }

    /*
     * 只有备份内容被完整校验通过之后才写元数据。反过来说：只要 set_backup 失败，
     * 调用方就必须放弃安装——否则会出现"状态是 INSTALL_PENDING 但 backup 不可信"，
     * Bootloader 会把它挡在 INSTALL_BLOCKED，升级永远完不成。
     */
    return gw_ota_store_set_backup(store,
                                   result->backup_size,
                                   result->backup_crc32,
                                   result->backup_sha256);
}
