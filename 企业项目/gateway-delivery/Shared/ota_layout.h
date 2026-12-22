/**
 ******************************************************************************
 * @file    ota_layout.h
 * @brief   共享 OTA 分区与元数据定义接口
 * @details 声明类型、参数及调用接口。定义片内和外部 Flash 布局、升级状态及范围检查，供 App 与 Bootloader 共用。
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
#ifndef OTA_LAYOUT_H
#define OTA_LAYOUT_H

/* Bootloader、App 与 PC 共用 OTA 分区定义，不依赖 HAL。
 * 内部 Flash：Bootloader 64 KiB，App 960 KiB，App 链接地址 0x08010000。
 * 外部 25Q128：元数据、staging、backup 和离线缓存。
 * 分区修改须同步链接配置；容量由 JEDEC ID 与读写检查确认。
 */

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define OTA_INTERNAL_FLASH_BASE        0x08000000UL
#define OTA_INTERNAL_FLASH_SIZE        0x00100000UL
#define OTA_BOOT_BASE                  0x08000000UL
#define OTA_BOOT_SIZE                  0x00010000UL
#define OTA_APP_BASE                   0x08010000UL
#define OTA_APP_MAX_SIZE               0x000F0000UL
#define OTA_INTERNAL_FLASH_END         0x08100000UL

#define OTA_EXT_FLASH_SIZE             0x01000000UL
#define OTA_EXT_FLASH_SECTOR_SIZE      0x00001000UL
#define OTA_EXT_FLASH_PAGE_SIZE        0x00000100UL

/* 外部 NOR 分区
 * staging 暂存新镜像，backup 保存旧镜像，片内 App 区是最终执行位置。
 * meta 记录升级状态。录音区和离线缓存使用独立地址范围。
 */
#define OTA_META_BASE                  0x00000000UL
#define OTA_META_SIZE                  0x00010000UL
#define OTA_STAGING_BASE               0x00010000UL
#define OTA_STAGING_SIZE               0x00100000UL
#define OTA_BACKUP_BASE                0x00110000UL
#define OTA_BACKUP_SIZE                0x00100000UL
#define OTA_AUDIO_RECORD_BASE          0x00210000UL
#define OTA_AUDIO_RECORD_SIZE          0x00050000UL
#define OTA_AUDIO_RECORD_DATA_BASE     (OTA_AUDIO_RECORD_BASE + OTA_EXT_FLASH_SECTOR_SIZE)
#define OTA_OFFLINE_BASE               (OTA_AUDIO_RECORD_BASE + OTA_AUDIO_RECORD_SIZE)
/*
 * 外部 Flash 上电测试扇区。
 *
 * 上电自检在最后一个 4 KiB 扇区执行擦除、页编程和读回，
 * OTA_OFFLINE_SIZE 已将其从离线缓存中扣除。
 */
#define OTA_EXT_FLASH_TEST_SECTOR_BASE  (OTA_EXT_FLASH_SIZE - OTA_EXT_FLASH_SECTOR_SIZE)
#define OTA_EXT_FLASH_TEST_SECTOR_SIZE  OTA_EXT_FLASH_SECTOR_SIZE
#define OTA_OFFLINE_SIZE               (OTA_EXT_FLASH_TEST_SECTOR_BASE - OTA_OFFLINE_BASE)

#define OTA_METADATA_MAGIC             0x47574F54UL /* "GWOT" little-endian */
/* schema 1 -> 2：offset 44 增加 image_sha256[32]，76 增加 backup_sha256[32]。
 * App 与 Bootloader 共用；旧记录不兼容，安装及回滚使用 SHA-256 校验。
 */
#define OTA_METADATA_SCHEMA_VERSION    2u
#define OTA_METADATA_RECORD_SIZE       128u
#define OTA_METADATA_COMMIT_MARKER     0xA55A5AA5UL
#define OTA_METADATA_EMPTY_MARKER      0xFFFFFFFFUL

/** 镜像 SHA-256 摘要长度，与 gw_sha256 保持一致。 */
#define OTA_IMAGE_SHA256_SIZE          32u

typedef enum
{
    OTA_STATE_EMPTY = 0,
    OTA_STATE_NORMAL = 1,
    OTA_STATE_DOWNLOADING = 2,
    OTA_STATE_DOWNLOAD_READY = 3,
    OTA_STATE_INSTALL_PENDING = 4,
    OTA_STATE_INSTALLING = 5,
    OTA_STATE_TRIAL_BOOT = 6,
    OTA_STATE_CONFIRMED = 7,
    OTA_STATE_ROLLBACK_REQUIRED = 8,
    OTA_STATE_RESTORING_BACKUP = 9,
    OTA_STATE_RECOVERY = 10
} ota_state_t;

/* TRIAL_BOOT 每次启动增加持久化 trial_attempts；上限初值 3。
 * 达上限仍无 OTA_STATE_CONFIRMED 时从 backup 回滚。
 */
#define OTA_MAX_TRIAL_ATTEMPTS         3u

/* 未确认 App 的 IWDG 试运行窗口；按标称 32 kHz LSI 约为 32 s。 */
#define OTA_TRIAL_IWDG_PRESCALER       6u
#define OTA_TRIAL_IWDG_RELOAD          4095u

typedef enum
{
    OTA_ERR_NONE = 0,
    OTA_ERR_BAD_ARGUMENT = 1,
    OTA_ERR_SIZE_OVERFLOW = 2,
    OTA_ERR_FLASH_IO = 3,
    OTA_ERR_CRC = 4,
    OTA_ERR_BAD_VECTOR = 5,
    OTA_ERR_BAD_STATE = 6,
    OTA_ERR_UNSUPPORTED_DEVICE = 7,
    /**
     * 缺少可信 recovery 镜像时拒绝安装。
     * 独立错误码区分镜像不兼容与缺少回滚镜像。
     */
    OTA_ERR_NO_RECOVERY = 8
} ota_error_t;

typedef struct
{
    uint32_t generation;
    uint8_t state;
    uint32_t target_version;
    uint32_t image_size;
    uint32_t downloaded_bytes;
    uint32_t image_crc32;
    uint32_t backup_size;
    uint32_t backup_crc32;
    uint8_t trial_attempts;
    uint16_t last_error;
    /**
     * 暂存镜像的完整 SHA-256。
     *
     * App 从 manifest.firmware_sha256 写入；Bootloader 安装时校验 staging 回读结果。
     * BIN 哈希字段不驻留在暂存区，摘要必须保存在元数据中。
     */
    uint8_t image_sha256[OTA_IMAGE_SHA256_SIZE];
    /**
     * 恢复（旧版）镜像的完整 SHA-256。
     *
     * App 备份当前运行镜像时写入；Bootloader 回滚时校验 backup 区。
     */
    uint8_t backup_sha256[OTA_IMAGE_SHA256_SIZE];
} ota_metadata_view_t;

/* 用相对偏移比较判断访问是否落在分区内，避免末地址加法溢出。 */
static inline uint8_t ota_range_is_inside(uint32_t base, uint32_t size, uint32_t offset, uint32_t length)
{
    if (length == 0u) {
        return 0u;
    }
    if (offset >= size) {
        return 0u;
    }
    if (length > (size - offset)) {
        return 0u;
    }
    (void)base;
    return 1u;
}

#ifdef __cplusplus
}
#endif

#endif
