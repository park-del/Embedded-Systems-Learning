/**
 ******************************************************************************
 * @file    boot_ota.c
 * @brief   Bootloader OTA 决策与安装
 * @details 按持久化状态选择启动动作，校验镜像后安装或恢复备份并提交状态。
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
#include "boot_ota.h"

#include "gw_sha256.h"

#include <string.h>

/* Bootloader OTA 启动决策、安装及回滚；Flash 访问经回调注入。
 * staging 校验后提交 INSTALLING，安装读回通过才进入 TRIAL_BOOT。
 * backup 校验后提交 RESTORING_BACKUP，恢复读回通过进入 CONFIRMED。
 * 试运行只更新持久化计数，不擦写 App。
 */

/* 元数据状态提交。 */

static uint8_t sha256_is_zero(const uint8_t digest[GW_SHA256_DIGEST_SIZE])
{
    for (uint32_t i = 0u; i < GW_SHA256_DIGEST_SIZE; ++i) {
        if (digest[i] != 0u) {
            return 0u;
        }
    }
    return 1u;
}

/* 检查回滚镜像所需的备份元数据是否有效。 */
uint8_t boot_ota_backup_is_usable(const ota_metadata_view_t *metadata)
{
    if (metadata == 0) {
        return 0u;
    }
    if ((metadata->backup_size == 0u) || (metadata->backup_size > OTA_APP_MAX_SIZE)) {
        return 0u;
    }
    /* 全 0 摘要表示"从未准备过恢复镜像"，不能当成合法校验值。 */
    if (sha256_is_zero(metadata->backup_sha256) != 0u) {
        return 0u;
    }
    return 1u;
}

/* 按固定搬运块大小向上取整，覆盖镜像最后的不足一块。 */
uint32_t boot_ota_chunk_count(uint32_t image_size)
{
    if (image_size == 0u) {
        return 0u;
    }
    return (image_size + BOOT_OTA_CHUNK_BYTES - 1u) / BOOT_OTA_CHUNK_BYTES;
}

/* 持久化 Bootloader 的 OTA 状态变更。 */
static gw_status_t commit_state(boot_ota_t *ota, uint8_t state, uint16_t last_error)
{
    ota->metadata.state = state;
    ota->metadata.last_error = last_error;
    ota->last_error = last_error;
    return gw_ota_journal_commit(ota->journal, &ota->metadata);
}

/* 从双槽日志重新装载有效 OTA 元数据。 */
static gw_status_t reload_metadata(boot_ota_t *ota)
{
    gw_status_t status = gw_ota_journal_load(ota->journal, &ota->metadata);

    if (status == GW_OK) {
        ota->has_metadata = 1u;
    } else {
        ota->has_metadata = 0u;
        (void)memset(&ota->metadata, 0, sizeof(ota->metadata));
    }
    return status;
}

/**
 * @brief 写操作入口的公共前置：从日志重新载入元数据。
 *
 * 写操作各自重载元数据，调用方无需先执行只读的 `boot_ota_decide`。
 * 这样可以避免依赖隐含的调用顺序。
 */
static gw_status_t begin_write(boot_ota_t *ota)
{
    if ((ota == 0) || (ota->journal == 0)) {
        return GW_ERR_INVALID_ARG;
    }

    (void)reload_metadata(ota);
    if (ota->has_metadata == 0u) {
        return GW_ERR_NOT_READY;
    }
    return GW_OK;
}

/* ==================== 初始化与决策 ==================== */

gw_status_t boot_ota_init(boot_ota_t *ota,
                          gw_ota_journal_t *journal,
                          const boot_ota_ext_ops_t *ext,
                          const boot_ota_iflash_ops_t *iflash)
{
    if ((ota == 0) || (journal == 0) || (ext == 0) || (iflash == 0)) {
        return GW_ERR_INVALID_ARG;
    }
    if ((ext->read_staging == 0) || (ext->read_backup == 0)) {
        return GW_ERR_INVALID_ARG;
    }
    if ((iflash->erase_app == 0) || (iflash->program == 0) || (iflash->read_app == 0)) {
        return GW_ERR_INVALID_ARG;
    }

    (void)memset(ota, 0, sizeof(*ota));
    ota->journal = journal;
    ota->ext = *ext;
    ota->iflash = *iflash;
    return GW_OK;
}

/* 校验当前片内 App 的启动向量。 */
boot_status_t boot_ota_validate_app(boot_ota_t *ota, uint32_t app_size)
{
    uint8_t head[8];
    uint32_t initial_sp;
    uint32_t reset_vector;

    if ((ota == 0) || (ota->iflash.read_app == 0)) {
        return BOOT_ERR_BAD_ARG;
    }
    if (ota->iflash.read_app(ota->iflash.context, OTA_APP_BASE, head, sizeof(head)) != GW_OK) {
        return BOOT_ERR_BAD_ARG;
    }

    initial_sp = ((uint32_t)head[0]) | ((uint32_t)head[1] << 8u) |
                 ((uint32_t)head[2] << 16u) | ((uint32_t)head[3] << 24u);
    reset_vector = ((uint32_t)head[4]) | ((uint32_t)head[5] << 8u) |
                   ((uint32_t)head[6] << 16u) | ((uint32_t)head[7] << 24u);

    return boot_vector_check(OTA_APP_BASE, app_size, initial_sp, reset_vector);
}

/* 根据 OTA 持久化状态和 App 校验结果选择启动动作。 */
gw_status_t boot_ota_decide(boot_ota_t *ota, boot_ota_decision_t *decision)
{
    gw_status_t load_status;

    if ((ota == 0) || (decision == 0)) {
        return GW_ERR_INVALID_ARG;
    }

    (void)memset(decision, 0, sizeof(*decision));

    load_status = reload_metadata(ota);
    decision->metadata_status = load_status;
    decision->has_metadata = ota->has_metadata;
    if (ota->has_metadata != 0u) {
        decision->metadata = ota->metadata;
    }

    /* 冷启动：两槽都无效。App 有效就启动，否则只能救援。 */
    if (ota->has_metadata == 0u) {
        decision->action = (boot_ota_validate_app(ota, OTA_APP_MAX_SIZE) == BOOT_OK)
                               ? BOOT_OTA_ACT_BOOT_APP
                               : BOOT_OTA_ACT_RESCUE;
        return GW_OK;
    }

    switch (ota->metadata.state) {
    case OTA_STATE_INSTALL_PENDING:
    case OTA_STATE_INSTALLING:
        /*
         * 只有"镜像长度合法 + 记录里有非零 SHA-256"才认为存在可安装对象；
         * 缺任一条件就明确判为被阻塞，绝不在身份不明的情况下去擦 App。
         */
        if ((ota->metadata.image_size == 0u) ||
            (ota->metadata.image_size > OTA_APP_MAX_SIZE) ||
            (sha256_is_zero(ota->metadata.image_sha256) != 0u) ||
            (boot_ota_backup_is_usable(&ota->metadata) == 0u)) {
            decision->action = BOOT_OTA_ACT_INSTALL_BLOCKED;
        } else {
            decision->action = BOOT_OTA_ACT_INSTALL;
        }
        break;

    case OTA_STATE_TRIAL_BOOT:
        if (ota->metadata.trial_attempts >= OTA_MAX_TRIAL_ATTEMPTS) {
            decision->action = (boot_ota_backup_is_usable(&ota->metadata) != 0u)
                                   ? BOOT_OTA_ACT_ROLLBACK
                                   : BOOT_OTA_ACT_RESCUE;
        } else {
            decision->action = BOOT_OTA_ACT_TRIAL;
        }
        break;

    case OTA_STATE_ROLLBACK_REQUIRED:
    case OTA_STATE_RESTORING_BACKUP:
        /* 回滚中途掉电：状态已落盘，重入同一次幂等回滚。 */
        decision->action = (boot_ota_backup_is_usable(&ota->metadata) != 0u)
                               ? BOOT_OTA_ACT_ROLLBACK
                               : BOOT_OTA_ACT_RESCUE;
        break;

    case OTA_STATE_RECOVERY:
        /* 已经判定无路可退，不要再假装能启动。 */
        decision->action = BOOT_OTA_ACT_RESCUE;
        break;

    default:
        /* EMPTY / NORMAL / DOWNLOADING / DOWNLOAD_READY / CONFIRMED：当前 App 就是可信镜像。 */
        decision->action = (boot_ota_validate_app(ota, OTA_APP_MAX_SIZE) == BOOT_OK)
                               ? BOOT_OTA_ACT_BOOT_APP
                               : BOOT_OTA_ACT_RESCUE;
        break;
    }

    return GW_OK;
}

/* ==================== 镜像搬运与校验 ==================== */

/** 对外部分区做流式 SHA-256。 */
static gw_status_t hash_external(boot_ota_t *ota,
                                 boot_ota_read_fn read_fn,
                                 uint32_t size,
                                 uint8_t out[GW_SHA256_DIGEST_SIZE])
{
    gw_sha256_ctx_t ctx;
    uint32_t offset = 0u;

    if ((read_fn == 0) || (size == 0u) || (size > OTA_APP_MAX_SIZE)) {
        return GW_ERR_INVALID_ARG;
    }

    gw_sha256_init(&ctx);
    /* 按工作缓冲区容量分块处理镜像，末块只处理真实长度。 */
    while (offset < size) {
        uint32_t want = size - offset;

        if (want > BOOT_OTA_CHUNK_BYTES) {
            want = BOOT_OTA_CHUNK_BYTES;
        }
        if (read_fn(ota->ext.context, offset, ota->buffer, want) != GW_OK) {
            return GW_ERR_IO;
        }
        gw_sha256_update(&ctx, ota->buffer, want);
        offset += want;
        ota->moved_bytes = offset;
    }
    gw_sha256_finalize(&ctx, out);
    return GW_OK;
}

/** 对刚写入的内部 App 区做流式 SHA-256（内存映射读回）。 */
static gw_status_t hash_internal_app(boot_ota_t *ota,
                                     uint32_t size,
                                     uint8_t out[GW_SHA256_DIGEST_SIZE])
{
    gw_sha256_ctx_t ctx;
    uint32_t offset = 0u;

    if ((ota->iflash.read_app == 0) || (size == 0u) || (size > OTA_APP_MAX_SIZE)) {
        return GW_ERR_INVALID_ARG;
    }

    gw_sha256_init(&ctx);
    /* 按工作缓冲区容量分块处理镜像，末块只处理真实长度。 */
    while (offset < size) {
        uint32_t want = size - offset;

        if (want > BOOT_OTA_CHUNK_BYTES) {
            want = BOOT_OTA_CHUNK_BYTES;
        }
        if (ota->iflash.read_app(ota->iflash.context, OTA_APP_BASE + offset, ota->buffer, want) != GW_OK) {
            return GW_ERR_IO;
        }
        gw_sha256_update(&ctx, ota->buffer, want);
        offset += want;
        ota->moved_bytes = offset;
    }
    gw_sha256_finalize(&ctx, out);
    return GW_OK;
}

/** 从外部分区搬运镜像；调用前 App 区须已擦除。 */
static gw_status_t program_image(boot_ota_t *ota, boot_ota_read_fn read_fn, uint32_t size)
{
    uint32_t offset = 0u;

    ota->moved_bytes = 0u;
    /* 按工作缓冲区容量分块处理镜像，末块只处理真实长度。 */
    while (offset < size) {
        uint32_t want = size - offset;

        if (want > BOOT_OTA_CHUNK_BYTES) {
            want = BOOT_OTA_CHUNK_BYTES;
        }
        if (read_fn(ota->ext.context, offset, ota->buffer, want) != GW_OK) {
            return GW_ERR_IO;
        }
        if (ota->iflash.program(ota->iflash.context, OTA_APP_BASE + offset, ota->buffer, want) != GW_OK) {
            return GW_ERR_IO;
        }
        offset += want;
        ota->moved_bytes = offset;
    }
    return GW_OK;
}

/**
 * @brief App 区已被破坏后的收尾：能回滚就去回滚，否则进救援。
 *
 * 失败状态先持久化；搬运由调用方在下一轮决策执行，
 * 掉电与校验失败由同一恢复状态处理。
 */
static gw_status_t fail_after_app_touched(boot_ota_t *ota, uint16_t ota_error, gw_status_t ret)
{
    ota->last_error = ota_error;

    if (boot_ota_backup_is_usable(&ota->metadata) != 0u) {
        (void)commit_state(ota, OTA_STATE_ROLLBACK_REQUIRED, ota_error);
    } else {
        (void)commit_state(ota, OTA_STATE_RECOVERY, ota_error);
    }
    return ret;
}

/**
 * @brief App 区尚未被触碰时的收尾。
 *
 * @param resuming 1 表示本次是从 `OTA_STATE_INSTALLING` 重入的——说明上一轮已经在擦写
 *                 途中掉电，App 内容不可信，必须交给回滚/救援路径处理。
 */
static gw_status_t fail_before_app_touched(boot_ota_t *ota, uint8_t resuming, uint16_t ota_error, gw_status_t ret)
{
    if (resuming != 0u) {
        return fail_after_app_touched(ota, ota_error, ret);
    }

    /*
     * 从 INSTALL_PENDING 进入且校验失败：App 保持原样，把状态退回"下载就绪 + 失败原因"，
     * 服务器补齐条件后可以重发安装请求，而不是被迫回滚一个本来好好的镜像。
     */
    ota->last_error = ota_error;
    (void)commit_state(ota, OTA_STATE_DOWNLOAD_READY, ota_error);
    return ret;
}

/* 安装、回滚与试运行。 */

gw_status_t boot_ota_install(boot_ota_t *ota)
{
    ota_metadata_view_t *metadata;
    gw_status_t status;
    uint8_t resuming;

    status = begin_write(ota);
    if (status != GW_OK) {
        return status;
    }

    metadata = &ota->metadata;
    resuming = (metadata->state == OTA_STATE_INSTALLING) ? 1u : 0u;

    /* 校验 staging 和 backup 身份；此阶段不擦写 App。 */
    if ((metadata->image_size == 0u) || (metadata->image_size > OTA_APP_MAX_SIZE) ||
        (sha256_is_zero(metadata->image_sha256) != 0u)) {
        return fail_before_app_touched(ota, resuming, OTA_ERR_BAD_STATE, GW_ERR_NOT_READY);
    }
    if (boot_ota_backup_is_usable(metadata) == 0u) {
        /* 缺少可信 recovery 镜像时拒绝安装。 */
        return fail_before_app_touched(ota, resuming, OTA_ERR_NO_RECOVERY, GW_ERR_UNSUPPORTED);
    }

    status = hash_external(ota, ota->ext.read_staging, metadata->image_size, ota->expect);
    if (status != GW_OK) {
        return fail_before_app_touched(ota, resuming, OTA_ERR_FLASH_IO, status);
    }
    if (memcmp(ota->expect, metadata->image_sha256, GW_SHA256_DIGEST_SIZE) != 0) {
        /* staging 与记录不符：说明暂存被破坏，绝不能用它覆盖 App。 */
        return fail_before_app_touched(ota, resuming, OTA_ERR_CRC, GW_ERR_CRC);
    }

    /* 擦写前提交 INSTALLING，掉电后可重入。 */
    status = commit_state(ota, OTA_STATE_INSTALLING, OTA_ERR_NONE);
    if (status != GW_OK) {
        return status;
    }

    status = ota->iflash.erase_app(ota->iflash.context);
    if (status != GW_OK) {
        return fail_after_app_touched(ota, OTA_ERR_FLASH_IO, GW_ERR_IO);
    }

    status = program_image(ota, ota->ext.read_staging, metadata->image_size);
    if (status != GW_OK) {
        return fail_after_app_touched(ota, OTA_ERR_FLASH_IO, GW_ERR_IO);
    }

    /* 以内部 Flash 读回内容校验 SHA-256 和向量表。 */
    ota->moved_bytes = 0u;
    status = hash_internal_app(ota, metadata->image_size, ota->digest);
    if (status != GW_OK) {
        return fail_after_app_touched(ota, OTA_ERR_FLASH_IO, GW_ERR_IO);
    }
    if (memcmp(ota->digest, metadata->image_sha256, GW_SHA256_DIGEST_SIZE) != 0) {
        return fail_after_app_touched(ota, OTA_ERR_CRC, GW_ERR_CRC);
    }
    if (boot_ota_validate_app(ota, metadata->image_size) != BOOT_OK) {
        return fail_after_app_touched(ota, OTA_ERR_BAD_VECTOR, GW_ERR_IO);
    }

    /* 首次试运行计数为 1。 */
    metadata->trial_attempts = 1u;
    return commit_state(ota, OTA_STATE_TRIAL_BOOT, OTA_ERR_NONE);
}

/* 从 NOR 备份恢复 App 并提交回滚结果。 */
gw_status_t boot_ota_rollback(boot_ota_t *ota)
{
    ota_metadata_view_t *metadata;
    gw_status_t status;

    status = begin_write(ota);
    if (status != GW_OK) {
        return status;
    }

    metadata = &ota->metadata;
    if (boot_ota_backup_is_usable(metadata) == 0u) {
        ota->last_error = OTA_ERR_NO_RECOVERY;
        (void)commit_state(ota, OTA_STATE_RECOVERY, OTA_ERR_NO_RECOVERY);
        return GW_ERR_NOT_READY;
    }

    /* backup 校验通过前不擦写当前 App。 */
    status = hash_external(ota, ota->ext.read_backup, metadata->backup_size, ota->expect);
    if (status != GW_OK) {
        ota->last_error = OTA_ERR_FLASH_IO;
        (void)commit_state(ota, OTA_STATE_RECOVERY, OTA_ERR_FLASH_IO);
        return status;
    }
    if (memcmp(ota->expect, metadata->backup_sha256, GW_SHA256_DIGEST_SIZE) != 0) {
        ota->last_error = OTA_ERR_CRC;
        (void)commit_state(ota, OTA_STATE_RECOVERY, OTA_ERR_CRC);
        return GW_ERR_CRC;
    }

    /* 擦写前提交 RESTORING_BACKUP。 */
    status = commit_state(ota, OTA_STATE_RESTORING_BACKUP, OTA_ERR_NONE);
    if (status != GW_OK) {
        return status;
    }

    status = ota->iflash.erase_app(ota->iflash.context);
    if (status != GW_OK) {
        return fail_after_app_touched(ota, OTA_ERR_FLASH_IO, GW_ERR_IO);
    }

    status = program_image(ota, ota->ext.read_backup, metadata->backup_size);
    if (status != GW_OK) {
        return fail_after_app_touched(ota, OTA_ERR_FLASH_IO, GW_ERR_IO);
    }

    /* 回滚镜像从内部 Flash 读回校验。 */
    ota->moved_bytes = 0u;
    status = hash_internal_app(ota, metadata->backup_size, ota->digest);
    if (status != GW_OK) {
        return fail_after_app_touched(ota, OTA_ERR_FLASH_IO, GW_ERR_IO);
    }
    if (memcmp(ota->digest, metadata->backup_sha256, GW_SHA256_DIGEST_SIZE) != 0) {
        return fail_after_app_touched(ota, OTA_ERR_CRC, GW_ERR_CRC);
    }
    if (boot_ota_validate_app(ota, metadata->backup_size) != BOOT_OK) {
        return fail_after_app_touched(ota, OTA_ERR_BAD_VECTOR, GW_ERR_IO);
    }

    /*
     * 回滚完成后以 backup 身份替换失败的新镜像身份。
     *
     * 元数据的当前镜像身份须与已恢复的 App 一致。
     * trial_attempts 清零，状态回到 CONFIRMED。
     */
    (void)memcpy(metadata->image_sha256, metadata->backup_sha256, GW_SHA256_DIGEST_SIZE);
    metadata->image_size = metadata->backup_size;
    metadata->image_crc32 = metadata->backup_crc32;
    metadata->downloaded_bytes = metadata->backup_size;
    metadata->trial_attempts = 0u;

    return commit_state(ota, OTA_STATE_CONFIRMED, OTA_ERR_NONE);
}

/* 记录一次试运行启动。 */
gw_status_t boot_ota_note_trial(boot_ota_t *ota)
{
    gw_status_t status = begin_write(ota);

    if (status != GW_OK) {
        return status;
    }

    if (ota->metadata.trial_attempts < 0xFFu) {
        ota->metadata.trial_attempts++;
    }
    return commit_state(ota, OTA_STATE_TRIAL_BOOT, OTA_ERR_NONE);
}

/* 标记当前升级安装被阻止。 */
gw_status_t boot_ota_mark_install_blocked(boot_ota_t *ota, uint16_t ota_error)
{
    gw_status_t status = begin_write(ota);

    if (status != GW_OK) {
        return status;
    }

    /*
     * 退回 DOWNLOAD_READY 而不是 FAILED/RECOVERY：暂存镜像和 App 都还好好的，
     * 缺的只是"可回退的旧版镜像"。服务器补齐后可直接重发安装请求。
     */
    return commit_state(ota, OTA_STATE_DOWNLOAD_READY, ota_error);
}
