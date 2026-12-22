/**
 ******************************************************************************
 * @file    gw_ota_storage.h
 * @brief   OTA NOR 存储适配接口
 * @details 声明类型、参数及调用接口。绑定暂存区和元数据日志的读写接口，检查范围并维护下载提交状态。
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
#ifndef GW_OTA_STORAGE_H
#define GW_OTA_STORAGE_H

/* App OTA 暂存区、双槽元数据和续传进度接口。
 * NOR 访问经 gw_ota_flash_ops_t 注入；分区常量与 Bootloader 共用。
 * 双槽位于 0x000000 + 4 KiB * slot；staging 为 0x010000、1 MiB。
 * 音频事件存储位于 0x210000。
 * 元数据区容量 64 KiB，仅使用前两个 4 KiB 扇区。
 */

#include "gw_error.h"
#include "gw_ota_manager.h"
#include "gw_ota_metadata.h"
#include "ota_layout.h"

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 底层 NOR 访问抽象。
 *
 * @note write 仅编程已擦除区域；NOR 位只能 1->0。
 *       后端负责跨页分片，读回校验由调用方决定。
 */
typedef struct
{
    void *context;
    gw_status_t (*read)(void *context, uint32_t address, uint8_t *buffer, uint32_t length);
    gw_status_t (*erase_sector)(void *context, uint32_t address);
    gw_status_t (*write)(void *context, uint32_t address, const uint8_t *buffer, uint32_t length);
} gw_ota_flash_ops_t;

/** staging 暂存区访问器。 */
typedef struct
{
    gw_ota_flash_ops_t flash;
} gw_ota_staging_t;

/* 绑定 NOR 回调和 OTA 暂存范围。 */
gw_status_t gw_ota_staging_init(gw_ota_staging_t *staging, const gw_ota_flash_ops_t *flash);

/** 把 image_size 覆盖到的整段扇区擦干净；不做 Chip Erase，也不关中断等待。 */
gw_status_t gw_ota_staging_erase(gw_ota_staging_t *staging, uint32_t image_size);

/** 写入并读回比较，只有内容确实落盘才返回 GW_OK（ACK 可信的前提）。 */
gw_status_t gw_ota_staging_write(gw_ota_staging_t *staging,
                                 uint32_t offset,
                                 const uint8_t *data,
                                 uint32_t length);

/* 按偏移读取升级数据，先校验暂存范围。 */
gw_status_t gw_ota_staging_read(gw_ota_staging_t *staging,
                                uint32_t offset,
                                uint8_t *data,
                                uint32_t length);

/** 把双副本元数据日志绑定到元数据分区的两个扇区。 */
gw_status_t gw_ota_journal_bind(gw_ota_journal_t *journal, const gw_ota_flash_ops_t *flash);

/** OTA 会话存储桥运行上下文。 */
typedef struct
{
    gw_ota_staging_t staging;
    gw_ota_journal_t journal;
    /** 最近一次已知的持久化视图；commit_progress 会就地更新它。 */
    ota_metadata_view_t progress;
    /**
     * 每多少个已确认数据块才真正落盘一次进度；块 ACK 可以先于检查点提交。
     *
     * 0 或 1 表示每块提交；N 表示每 N 块提交，扇区擦除频率降为 1/N。
     * 掉电后最多重传 N-1 块；最后一块和状态切换强制提交。
     */
    uint32_t commit_stride;
} gw_ota_store_t;

/* 初始化 OTA 持久化存储上下文，绑定暂存区和元数据槽。 */
gw_status_t gw_ota_store_init(gw_ota_store_t *store, const gw_ota_flash_ops_t *flash);

/**
 * @brief 上电扫描 A/B 槽位，载入代次最高且校验通过的可信进度。
 *
 * @return GW_OK 表示存在有效记录；GW_ERR_NOT_READY 表示两槽都无效（非致命，
 *         此时存储桥仍可用于开启全新会话）。
 */
gw_status_t gw_ota_store_recover(gw_ota_store_t *store);

/** 生成 gw_ota_manager 需要的存储回调（erase/write/read/commit_progress 全部已绑定）。 */
gw_status_t gw_ota_store_make_ops(gw_ota_store_t *store, gw_ota_storage_ops_t *ops);

/** 当前持久化进度；无有效记录时全 0。 */
void gw_ota_store_get_progress(const gw_ota_store_t *store, ota_metadata_view_t *progress);

/**
 * @brief 按持久化镜像身份匹配续传会话。
 * @param out_offset 可信的已提交 B 数；范围 (0, firmware_size)。
 * @return 匹配 DOWNLOADING、size、crc32 时返回 GW_OK，否则 GW_ERR_NOT_READY。
 * @note transfer_id 不持久化；CRC32 只筛选候选，完成仍需 SHA-256 校验。
 */
gw_status_t gw_ota_store_match_resume(const gw_ota_store_t *store,
                                      const gw_ota_manifest_t *manifest,
                                      uint32_t *out_offset);

/** 立即把当前进度与指定状态落盘（例如 FINISH 校验通过后置 DOWNLOAD_READY）。 */
gw_status_t gw_ota_store_commit_state(gw_ota_store_t *store, uint8_t state);

/* 当前 App 备份至 OTA_BACKUP_BASE 后提交 backup 身份。
 * 备份 size、CRC32、SHA-256 必须一同落盘；失败时禁止进入 INSTALL_PENDING。
 * backup_sha256 全 0 的记录会使 Bootloader 返回 INSTALL_BLOCKED。
 */
gw_status_t gw_ota_store_set_backup(gw_ota_store_t *store,
                                    uint32_t backup_size,
                                    uint32_t backup_crc32,
                                    const uint8_t backup_sha256[OTA_IMAGE_SHA256_SIZE]);

#ifdef __cplusplus
}
#endif

#endif
