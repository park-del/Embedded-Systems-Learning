/**
 ******************************************************************************
 * @file    boot_ota.h
 * @brief   Bootloader OTA 决策与安装接口
 * @details 声明类型、参数及调用接口。按持久化状态选择启动动作，校验镜像后安装或恢复备份并提交状态。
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
#ifndef BOOT_OTA_H
#define BOOT_OTA_H

/* Bootloader OTA 安装与回滚接口，Flash 和元数据日志经回调绑定。
 * 安装前校验 staging SHA-256、长度及 backup 身份。
 * 擦除 App 前提交 OTA_STATE_INSTALLING；掉电后可重新安装。
 * 试运行未确认且计数达到 OTA_MAX_TRIAL_ATTEMPTS 时回滚。
 */

#include "boot_vector.h"
#include "gw_error.h"
#include "gw_ota_metadata.h"
#include "gw_sha256.h"
#include "ota_layout.h"

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** 安装/回滚时的搬运块长度；与 NOR 页大小对齐，便于读回校验分片。 */
#define BOOT_OTA_CHUNK_BYTES 1024u

/**
 * @brief 外部分区读取回调。
 *
 * @param offset 相对所属分区基址的偏移（staging 基址为 OTA_STAGING_BASE，
 *               backup 基址为 OTA_BACKUP_BASE），实现负责加上基址。
 */
typedef gw_status_t (*boot_ota_read_fn)(void *context, uint32_t offset, uint8_t *buffer, uint32_t length);

/** 内部 Flash 操作回调。地址均为绝对地址（0x0801xxxx）。 */
typedef struct
{
    void *context;
    /** 擦除整个 App 分区（Sector 4~11）。严禁触碰 Sector 0~3。 */
    gw_status_t (*erase_app)(void *context);
    /** 按 4 字节粒度编程到已擦除区域；实现必须自行处理尾字节补齐。 */
    gw_status_t (*program)(void *context, uint32_t address, const uint8_t *data, uint32_t length);
    /** 从内存映射地址读回，用于写后校验。 */
    gw_status_t (*read_app)(void *context, uint32_t address, uint8_t *buffer, uint32_t length);
} boot_ota_iflash_ops_t;

/** 外部分区读取集合。 */
typedef struct
{
    void *context;
    boot_ota_read_fn read_staging;
    boot_ota_read_fn read_backup;
} boot_ota_ext_ops_t;

/** 启动决策动作。 */
typedef enum
{
    BOOT_OTA_ACT_NONE = 0,
    /** 校验通过，直接跳转当前 App。 */
    BOOT_OTA_ACT_BOOT_APP,
    /** 从 staging 安装新镜像。 */
    BOOT_OTA_ACT_INSTALL,
    /**
     * 已请求安装但前置条件不满足（缺 staging 身份或缺少可信回退镜像）。
     *
     * 独立动作表示 App 区尚未擦除，调用方可启动当前 App。
     */
    BOOT_OTA_ACT_INSTALL_BLOCKED,
    /** 试运行超限，从 backup 回滚旧镜像。 */
    BOOT_OTA_ACT_ROLLBACK,
    /** 无需改动 App，只需把试运行计数 +1 后继续跳转新 App。 */
    BOOT_OTA_ACT_TRIAL,
    /** 无任何可信镜像可启动，停在救援模式。 */
    BOOT_OTA_ACT_RESCUE
} boot_ota_action_t;

/** 决策结果。 */
typedef struct
{
    boot_ota_action_t action;
    /** 是否载入到有效元数据记录；0 表示冷启动（两槽都无效）。 */
    uint8_t has_metadata;
    /** 载入元数据的返回值，便于串口诊断（GW_OK / GW_ERR_NOT_READY / ...）。 */
    gw_status_t metadata_status;
    ota_metadata_view_t metadata;
} boot_ota_decision_t;

/** 运行上下文。调用方持有，Bootloader 中为静态对象。 */
typedef struct
{
    gw_ota_journal_t *journal;
    boot_ota_ext_ops_t ext;
    boot_ota_iflash_ops_t iflash;
    ota_metadata_view_t metadata;
    uint8_t has_metadata;
    /** 最近一次失败原因（ota_error_t），随元数据 last_error 落盘。 */
    uint16_t last_error;
    /** 本次已搬运字节数，用于串口进度输出。 */
    uint32_t moved_bytes;
    /** 搬运缓冲；放结构体里避免在 Bootloader 栈上开 1 KiB。 */
    uint8_t buffer[BOOT_OTA_CHUNK_BYTES];
    uint8_t digest[GW_SHA256_DIGEST_SIZE];
    uint8_t expect[GW_SHA256_DIGEST_SIZE];
} boot_ota_t;

/** 绑定日志与回调。不读 Flash，只做参数校验。 */
gw_status_t boot_ota_init(boot_ota_t *ota,
                          gw_ota_journal_t *journal,
                          const boot_ota_ext_ops_t *ext,
                          const boot_ota_iflash_ops_t *iflash);

/**
 * @brief 载入元数据并给出本次启动要执行的动作。只读，不写任何 Flash。
 */
gw_status_t boot_ota_decide(boot_ota_t *ota, boot_ota_decision_t *decision);

/**
 * @brief 从 backup 区恢复旧镜像到 App 区。
 *
 * 调用方按 `boot_ota_decide` 结果调用；内部再次校验 backup，
 * 全部通过才擦除 App 区。成功后把元数据提交为 `OTA_STATE_CONFIRMED`。
 */
gw_status_t boot_ota_rollback(boot_ota_t *ota);

/* staging 安装可重入：擦除 App 前提交 OTA_STATE_INSTALLING，期间不改 staging。
 * 成功后提交 OTA_STATE_TRIAL_BOOT，trial_attempts = 1。
 */
gw_status_t boot_ota_install(boot_ota_t *ota);

/**
 * @brief 试运行计数 +1 并落盘（状态保持 `OTA_STATE_TRIAL_BOOT`）。
 *
 * 每次试运行重启单独提交计数，安装完成后的首次计数不在此重复。
 */
gw_status_t boot_ota_note_trial(boot_ota_t *ota);

/**
 * @brief 校验 App 区当前内容是否是可跳转的镜像。
 *
 * @param app_size 可执行区长度；跳转前传 OTA_APP_MAX_SIZE。
 */
boot_status_t boot_ota_validate_app(boot_ota_t *ota, uint32_t app_size);

/**
 * @brief 记录"请求安装但前置条件不满足"，把状态退回 `OTA_STATE_DOWNLOAD_READY`。
 *
 * 不能直接置 `OTA_STATE_RECOVERY`：App 区一个字节都没动，当前 App 仍然健康，
 * 服务器需要看到"下载已完成、等待可回退资源"才能在补齐 recovery 后重试安装。
 */
gw_status_t boot_ota_mark_install_blocked(boot_ota_t *ota, uint16_t ota_error);

/** 当前 backup 区是否具备"已校验的旧版镜像"（backup_size 合法且 backup_sha256 非全 0）。 */
uint8_t boot_ota_backup_is_usable(const ota_metadata_view_t *metadata);

/** 镜像需要的搬运块数；供调用方估算安装时长。 */
uint32_t boot_ota_chunk_count(uint32_t image_size);

#ifdef __cplusplus
}
#endif

#endif
