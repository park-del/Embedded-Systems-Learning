/**
 ******************************************************************************
 * @file    gw_ota_recovery.h
 * @brief   运行镜像备份与恢复准备接口
 * @details 声明类型、参数及调用接口。测量当前镜像并生成备份摘要，准备后续安装依赖的恢复信息。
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
#ifndef GW_OTA_RECOVERY_H
#define GW_OTA_RECOVERY_H

/* 安装前测量当前 App，备份 [0, size) 至 OTA_BACKUP_BASE。
 * 备份记录 CRC32 和 SHA-256，并逐块读回校验。
 * App 负责搬运；Bootloader 检查备份并在需要时恢复。
 * 镜像读取和 NOR 访问由调用方提供回调。
 */

#include "gw_error.h"
#include "gw_ota_metadata.h"
#include "gw_ota_storage.h"
#include "gw_sha256.h"
#include "ota_layout.h"

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** 备份搬运块长度：与 NOR 页大小对齐，读回校验也按这个粒度。 */
#define GW_OTA_RECOVERY_CHUNK_BYTES 1024u

/**
 * @brief 源镜像读取回调（读"当前运行的 App"）。
 *
 * App 侧实现就是读内存映射地址 `OTA_APP_BASE + offset`；主机测试里读一个内存数组。
 */
typedef gw_status_t (*gw_ota_recovery_source_fn)(void *context,
                                                 uint32_t offset,
                                                 uint8_t *buffer,
                                                 uint32_t length);

/**
 * @brief 备份进度回调，可用于刷新 StorageTask 心跳。
 * @param done 当前阶段已完成 B 数。
 * @param total 当前阶段总 B 数；跨阶段不连续。
 * @note 擦除每扇区、其余阶段每 GW_OTA_RECOVERY_CHUNK_BYTES 回调一次；
 *       回调不得阻塞或重入，NULL 表示不报告。
 */
typedef void (*gw_ota_recovery_progress_fn)(void *context, uint32_t done, uint32_t total);

/** 运行上下文。buffer/digest 放结构体里，避免占用任务栈。 */
typedef struct
{
    gw_ota_recovery_source_fn read_source;
    void *source_context;
    gw_ota_flash_ops_t backup;
    gw_ota_recovery_progress_fn progress;
    void *progress_context;
    uint8_t buffer[GW_OTA_RECOVERY_CHUNK_BYTES];
    uint8_t digest[GW_SHA256_DIGEST_SIZE];
} gw_ota_recovery_t;

/** 一次备份的成果，直接对应元数据里的 backup_* 三个字段。 */
typedef struct
{
    uint32_t backup_size;
    uint32_t backup_crc32;
    uint8_t backup_sha256[GW_SHA256_DIGEST_SIZE];
} gw_ota_recovery_result_t;

/** @brief 绑定源、backup Flash 和进度回调；初始化时清空上下文。
 * @param backup_flash 必须提供 read/erase_sector/write，使用绝对地址。
 * @param progress 可为 NULL，表示不上报进度。
 */
gw_status_t gw_ota_recovery_init(gw_ota_recovery_t *recovery,
                                 gw_ota_recovery_source_fn read_source,
                                 void *source_context,
                                 const gw_ota_flash_ops_t *backup_flash,
                                 gw_ota_recovery_progress_fn progress,
                                 void *progress_context);

/** @brief 测量当前镜像长度、CRC32 与 SHA-256。
 * @param search_limit 扫描起始长度，通常为 OTA_APP_MAX_SIZE。
 * @return GW_OK；全 0xFF 返回 GW_ERR_NOT_READY；参数或读取失败返回
 *         GW_ERR_INVALID_ARG/GW_ERR_IO。
 */
gw_status_t gw_ota_recovery_measure(gw_ota_recovery_t *recovery,
                                    uint32_t search_limit,
                                    gw_ota_recovery_result_t *result);

/**
 * @brief 把 `[0, result->backup_size)` 写入 backup 分区并整体校验。
 *
 * 完成后备份区的字节与源镜像逐字节一致，且 `backup_sha256` 已由读回内容重算确认。
 * 只有返回 GW_OK 才允许把 backup_* 字段写进元数据并继续安装——否则就是"没有可回退镜像"。
 */
gw_status_t gw_ota_recovery_backup(gw_ota_recovery_t *recovery,
                                   const gw_ota_recovery_result_t *result);

/**
 * @brief 测量 + 备份一步到位，并把 backup_* 落盘到元数据。
 *
 * 这是 App 在实际流程里调用的入口：任何一个环节失败都不应继续安装。
 */
gw_status_t gw_ota_prepare_recovery(gw_ota_recovery_t *recovery,
                                    gw_ota_store_t *store,
                                    uint32_t search_limit,
                                    gw_ota_recovery_result_t *result);

#ifdef __cplusplus
}
#endif

#endif
