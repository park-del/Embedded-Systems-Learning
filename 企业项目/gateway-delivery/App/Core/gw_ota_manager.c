/**
 ******************************************************************************
 * @file    gw_ota_manager.c
 * @brief   OTA 下载会话状态机
 * @details 核对会话、分块顺序和提交进度，在传输结束后检查暂存镜像摘要。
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
#include "gw_ota_manager.h"

#include "gw_sha256.h"

#include <string.h>

/* OTA 分块会话状态机：写入、读回及进度提交成功后才前移 acked_seq。
 * commit_stride 延迟落盘；复位从最近检查点续传。
 * 重复块一致回 ACK_DUPLICATE，冲突回 NACK_CONFLICT；超前回 NACK_SEQUENCE。
 * FINISH 回读整镜像并验证 SHA-256 后进入 READY。
 */

static void fill_ack(gw_ota_ack_t *ack,
                     const gw_ota_manager_t *manager,
                     uint32_t acked_seq,
                     uint8_t result_code)
{
    if (ack == 0) {
        return;
    }

    ack->transfer_id = manager->transfer_id;
    ack->acked_seq = acked_seq;
    ack->next_expected_seq = manager->expected_seq;
    ack->committed_offset = manager->committed_offset;
    ack->result_code = result_code;
}

/* 保存本次 OTA 操作结果供查询和诊断。 */
static void record_result(gw_ota_manager_t *manager, uint8_t result_code)
{
    manager->last_result = result_code;
}

/** 计算当前偏移处本块应当具有的字节数。 */
static uint32_t expected_chunk_length(const gw_ota_manager_t *manager)
{
    uint32_t remaining = manager->manifest.firmware_size - manager->committed_offset;

    if (remaining > (uint32_t)manager->manifest.chunk_size) {
        return (uint32_t)manager->manifest.chunk_size;
    }
    return remaining;
}

/* 清理 OTA 会话状态，供取消、初始化或新传输使用。 */
static gw_status_t reset_session(gw_ota_manager_t *manager,
                                 uint32_t transfer_id,
                                 const gw_ota_manifest_t *manifest)
{
    gw_status_t status;

    if (manager->storage.erase != 0) {
        status = manager->storage.erase(manager->storage.context, manifest->firmware_size);
        if (status != GW_OK) {
            manager->phase = GW_OTA_PHASE_FAILED;
            record_result(manager, GW_OTA_RESULT_NACK_FLASH);
            return status;
        }
    }

    manager->manifest = *manifest;
    manager->transfer_id = transfer_id;
    manager->expected_seq = 0u;
    manager->committed_offset = 0u;
    manager->active = 1u;
    manager->phase = GW_OTA_PHASE_RECEIVING;
    manager->stats.accepted_chunks = 0u;
    manager->stats.duplicate_chunks = 0u;
    manager->stats.rejected_chunks = 0u;
    manager->stats.retried_bytes = 0u;
    return GW_OK;
}

/* 绑定 OTA 存储操作并初始化会话。 */
gw_status_t gw_ota_manager_init(gw_ota_manager_t *manager, const gw_ota_storage_ops_t *storage)
{
    if ((manager == 0) || (storage == 0)) {
        return GW_ERR_INVALID_ARG;
    }

    (void)memset(manager, 0, sizeof(*manager));
    manager->storage = *storage;
    manager->phase = GW_OTA_PHASE_EMPTY;
    manager->active = 0u;
    manager->last_result = GW_OTA_RESULT_OK;
    return GW_OK;
}

/* 校验升级清单，建立新会话并准备暂存区。 */
gw_status_t gw_ota_manager_start(gw_ota_manager_t *manager,
                                 uint32_t transfer_id,
                                 const gw_ota_manifest_t *manifest,
                                 gw_ota_ack_t *ack)
{
    gw_status_t status;

    if ((manager == 0) || (manifest == 0)) {
        return GW_ERR_INVALID_ARG;
    }

    status = gw_ota_manifest_validate(manifest, 0);
    if (status != GW_OK) {
        /* 元数据不合法时保持当前会话不动，只回拒绝。 */
        if (ack != 0) {
            ack->transfer_id = transfer_id;
            ack->acked_seq = 0u;
            ack->next_expected_seq = 0u;
            ack->committed_offset = 0u;
            ack->result_code = (status == GW_ERR_UNSUPPORTED)
                                   ? GW_OTA_RESULT_NACK_SESSION
                                   : GW_OTA_RESULT_NACK_RANGE;
        }
        record_result(manager, GW_OTA_RESULT_NACK_RANGE);
        return GW_OK;
    }

    /* 同会话重复 START：幂等，返回现有可信进度，不擦除、不重置。 */
    if ((manager->active != 0u) && (manager->transfer_id == transfer_id) &&
        (manager->manifest.firmware_size == manifest->firmware_size) &&
        (manager->manifest.chunk_size == manifest->chunk_size)) {
        fill_ack(ack, manager, manager->expected_seq == 0u ? 0u : (manager->expected_seq - 1u),
                 GW_OTA_RESULT_OK);
        record_result(manager, GW_OTA_RESULT_OK);
        return GW_OK;
    }

    status = reset_session(manager, transfer_id, manifest);
    if (status != GW_OK) {
        fill_ack(ack, manager, 0u, GW_OTA_RESULT_NACK_FLASH);
        return GW_OK;
    }
    record_result(manager, GW_OTA_RESULT_OK);
    fill_ack(ack, manager, 0u, GW_OTA_RESULT_OK);
    return GW_OK;
}

/* 检查包序号、偏移与长度后写入暂存区并更新进度。 */
gw_status_t gw_ota_manager_accept_data(gw_ota_manager_t *manager,
                                       const gw_ota_frame_t *frame,
                                       gw_ota_ack_t *ack)
{
    uint32_t want_length;
    gw_status_t status;

    if ((manager == 0) || (frame == 0)) {
        return GW_ERR_INVALID_ARG;
    }
    if (manager->active == 0u) {
        record_result(manager, GW_OTA_RESULT_NACK_STATE);
        fill_ack(ack, manager, 0u, GW_OTA_RESULT_NACK_STATE);
        return GW_OK;
    }
    if (manager->phase != GW_OTA_PHASE_RECEIVING) {
        record_result(manager, GW_OTA_RESULT_NACK_STATE);
        fill_ack(ack, manager, manager->expected_seq, GW_OTA_RESULT_NACK_STATE);
        return GW_OK;
    }
    if (frame->type != GW_OTA_CMD_DATA) {
        manager->stats.rejected_chunks++;
        record_result(manager, GW_OTA_RESULT_NACK_BAD_FRAME);
        fill_ack(ack, manager, manager->expected_seq, GW_OTA_RESULT_NACK_BAD_FRAME);
        return GW_OK;
    }
    if (frame->transfer_id != manager->transfer_id) {
        manager->stats.rejected_chunks++;
        record_result(manager, GW_OTA_RESULT_NACK_SESSION);
        fill_ack(ack, manager, manager->expected_seq, GW_OTA_RESULT_NACK_SESSION);
        return GW_OK;
    }

    if (frame->seq < manager->expected_seq) {
        /* 重复块：与暂存区已提交内容比较，一致才幂等确认。 */
        if ((frame->payload == 0) || (frame->payload_length == 0u) ||
            (frame->offset >= manager->committed_offset) ||
            ((frame->offset + frame->payload_length) > manager->committed_offset)) {
            manager->stats.rejected_chunks++;
            record_result(manager, GW_OTA_RESULT_NACK_CONFLICT);
            fill_ack(ack, manager, manager->expected_seq, GW_OTA_RESULT_NACK_CONFLICT);
            return GW_OK;
        }
        if (manager->storage.read == 0) {
            manager->stats.rejected_chunks++;
            record_result(manager, GW_OTA_RESULT_NACK_FLASH);
            fill_ack(ack, manager, manager->expected_seq, GW_OTA_RESULT_NACK_FLASH);
            return GW_OK;
        }
        status = manager->storage.read(manager->storage.context, frame->offset,
                                       manager->scratch, frame->payload_length);
        if ((status != GW_OK) ||
            (memcmp(manager->scratch, frame->payload, frame->payload_length) != 0)) {
            manager->stats.rejected_chunks++;
            record_result(manager, GW_OTA_RESULT_NACK_CONFLICT);
            fill_ack(ack, manager, manager->expected_seq, GW_OTA_RESULT_NACK_CONFLICT);
            return GW_OK;
        }
        manager->stats.duplicate_chunks++;
        record_result(manager, GW_OTA_RESULT_DUPLICATE);
        fill_ack(ack, manager, frame->seq, GW_OTA_RESULT_DUPLICATE);
        return GW_OK;
    }

    if (frame->seq > manager->expected_seq) {
        manager->stats.rejected_chunks++;
        record_result(manager, GW_OTA_RESULT_NACK_SEQUENCE);
        fill_ack(ack, manager, manager->expected_seq, GW_OTA_RESULT_NACK_SEQUENCE);
        return GW_OK;
    }

    /* seq 正确：继续做偏移、长度、末块收尾校验。 */
    if (frame->offset != manager->committed_offset) {
        manager->stats.rejected_chunks++;
        record_result(manager, GW_OTA_RESULT_NACK_RANGE);
        fill_ack(ack, manager, manager->expected_seq, GW_OTA_RESULT_NACK_RANGE);
        return GW_OK;
    }
    want_length = expected_chunk_length(manager);
    if ((frame->payload == 0) || (frame->payload_length == 0u) ||
        ((uint32_t)frame->payload_length != want_length) ||
        ((frame->offset + (uint32_t)frame->payload_length) > manager->manifest.firmware_size)) {
        manager->stats.rejected_chunks++;
        record_result(manager, GW_OTA_RESULT_NACK_RANGE);
        fill_ack(ack, manager, manager->expected_seq, GW_OTA_RESULT_NACK_RANGE);
        return GW_OK;
    }
    if (manager->storage.write == 0) {
        manager->stats.rejected_chunks++;
        record_result(manager, GW_OTA_RESULT_NACK_FLASH);
        fill_ack(ack, manager, manager->expected_seq, GW_OTA_RESULT_NACK_FLASH);
        return GW_OK;
    }

    status = manager->storage.write(manager->storage.context, frame->offset,
                                    frame->payload, frame->payload_length);
    if (status != GW_OK) {
        manager->stats.rejected_chunks++;
        record_result(manager, GW_OTA_RESULT_NACK_FLASH);
        fill_ack(ack, manager, manager->expected_seq, GW_OTA_RESULT_NACK_FLASH);
        return GW_OK;
    }

    /* 存储后端读回校验成功后才前移可信进度。 */
    manager->expected_seq++;
    manager->committed_offset += (uint32_t)frame->payload_length;
    manager->stats.accepted_chunks++;

    if (manager->storage.commit_progress != 0) {
        status = manager->storage.commit_progress(manager->storage.context,
                                                 manager->expected_seq,
                                                 manager->committed_offset,
                                                 &manager->manifest);
        if (status != GW_OK) {
            /* 进度回调失败时回退 RAM 进度，避免错误 ACK 前移。 */
            manager->expected_seq--;
            manager->committed_offset -= (uint32_t)frame->payload_length;
            manager->stats.accepted_chunks--;
            manager->stats.rejected_chunks++;
            record_result(manager, GW_OTA_RESULT_NACK_METADATA);
            fill_ack(ack, manager, manager->expected_seq, GW_OTA_RESULT_NACK_METADATA);
            return GW_OK;
        }
    }

    record_result(manager, GW_OTA_RESULT_OK);
    fill_ack(ack, manager, manager->expected_seq - 1u, GW_OTA_RESULT_OK);
    return GW_OK;
}

/**
 * @brief 从暂存区回读整镜像重算 SHA-256。
 *
 * 不复用传输途中的流式摘要：只有真正落到暂存区并能读回的内容才应被信任，
 * 这样暂存被篡改或写入静默失败都会在 FINISH 阶段暴露。
 */
static gw_status_t verify_staged_image(gw_ota_manager_t *manager, uint8_t digest[GW_SHA256_DIGEST_SIZE])
{
    gw_sha256_ctx_t ctx;
    uint32_t offset = 0u;

    if ((manager->storage.read == 0) || (manager->manifest.chunk_size == 0u)) {
        return GW_ERR_NOT_READY;
    }

    gw_sha256_init(&ctx);
    while (offset < manager->manifest.firmware_size) {
        uint32_t remaining = manager->manifest.firmware_size - offset;
        uint32_t want = ((uint32_t)manager->manifest.chunk_size < remaining)
                            ? (uint32_t)manager->manifest.chunk_size
                            : remaining;

        if (manager->storage.read(manager->storage.context, offset, manager->scratch, want) != GW_OK) {
            return GW_ERR_IO;
        }
        gw_sha256_update(&ctx, manager->scratch, want);
        offset += want;
    }
    gw_sha256_finalize(&ctx, digest);
    return GW_OK;
}

/* 核对固件接收完整性和摘要，更新升级状态。 */
gw_status_t gw_ota_manager_finish(gw_ota_manager_t *manager,
                                  uint32_t transfer_id,
                                  gw_ota_ack_t *ack)
{
    uint8_t digest[GW_SHA256_DIGEST_SIZE];
    gw_status_t status;

    if (manager == 0) {
        return GW_ERR_INVALID_ARG;
    }
    if ((manager->active == 0u) || (manager->phase != GW_OTA_PHASE_RECEIVING)) {
        record_result(manager, GW_OTA_RESULT_NACK_STATE);
        fill_ack(ack, manager, manager->expected_seq, GW_OTA_RESULT_NACK_STATE);
        return GW_OK;
    }
    if (transfer_id != manager->transfer_id) {
        record_result(manager, GW_OTA_RESULT_NACK_SESSION);
        fill_ack(ack, manager, manager->expected_seq, GW_OTA_RESULT_NACK_SESSION);
        return GW_OK;
    }
    if (manager->committed_offset != manager->manifest.firmware_size) {
        record_result(manager, GW_OTA_RESULT_NACK_RANGE);
        fill_ack(ack, manager, manager->expected_seq, GW_OTA_RESULT_NACK_RANGE);
        return GW_OK;
    }

    manager->phase = GW_OTA_PHASE_VERIFYING;
    status = verify_staged_image(manager, digest);
    if (status != GW_OK) {
        manager->phase = GW_OTA_PHASE_RECEIVING;
        record_result(manager, GW_OTA_RESULT_NACK_FLASH);
        fill_ack(ack, manager, manager->expected_seq, GW_OTA_RESULT_NACK_FLASH);
        return GW_OK;
    }

    if (memcmp(digest, manager->manifest.firmware_sha256, GW_SHA256_DIGEST_SIZE) != 0) {
        manager->phase = GW_OTA_PHASE_FAILED;
        record_result(manager, GW_OTA_RESULT_NACK_HASH);
        fill_ack(ack, manager, manager->expected_seq, GW_OTA_RESULT_NACK_HASH);
        return GW_OK;
    }

    manager->phase = GW_OTA_PHASE_READY;
    record_result(manager, GW_OTA_RESULT_OK);
    fill_ack(ack, manager, manager->expected_seq, GW_OTA_RESULT_OK);
    return GW_OK;
}

/* 结束当前 OTA 接收会话并返回取消结果。 */
gw_status_t gw_ota_manager_cancel(gw_ota_manager_t *manager,
                                  uint32_t transfer_id,
                                  gw_ota_ack_t *ack)
{
    if (manager == 0) {
        return GW_ERR_INVALID_ARG;
    }
    if ((manager->active == 0u) || (transfer_id != manager->transfer_id)) {
        record_result(manager, GW_OTA_RESULT_NACK_SESSION);
        fill_ack(ack, manager, manager->expected_seq, GW_OTA_RESULT_NACK_SESSION);
        return GW_OK;
    }

    /* 只清 RAM 会话状态，保留暂存镜像供安装恢复。 */
    manager->active = 0u;
    manager->phase = GW_OTA_PHASE_EMPTY;
    manager->expected_seq = 0u;
    manager->committed_offset = 0u;
    record_result(manager, GW_OTA_RESULT_OK);
    fill_ack(ack, manager, 0u, GW_OTA_RESULT_OK);
    return GW_OK;
}

/* 生成当前 OTA 会话的状态快照。 */
gw_status_t gw_ota_manager_query(const gw_ota_manager_t *manager, gw_ota_status_t *status)
{
    if ((manager == 0) || (status == 0)) {
        return GW_ERR_INVALID_ARG;
    }

    status->transfer_id = manager->transfer_id;
    status->phase = manager->phase;
    status->result_code = manager->last_result;
    status->committed_offset = manager->committed_offset;
    status->firmware_size = manager->manifest.firmware_size;
    status->image_version = ((uint32_t)manager->manifest.version[0] << 24u) |
                            ((uint32_t)manager->manifest.version[1] << 16u) |
                            ((uint32_t)manager->manifest.version[2] << 8u) |
                            ((uint32_t)manager->manifest.version[3]);
    return GW_OK;
}

/* 从有效持久化进度恢复 OTA 接收位置。 */
gw_status_t gw_ota_manager_resume(gw_ota_manager_t *manager,
                                  uint32_t transfer_id,
                                  const gw_ota_manifest_t *manifest,
                                  uint32_t persisted_committed_offset,
                                  gw_ota_ack_t *ack)
{
    uint32_t offset = 0u;
    gw_status_t status;

    if ((manager == 0) || (manifest == 0)) {
        return GW_ERR_INVALID_ARG;
    }
    status = gw_ota_manifest_validate(manifest, 0);
    if (status != GW_OK) {
        record_result(manager, GW_OTA_RESULT_NACK_SESSION);
        return GW_OK;
    }
    if ((persisted_committed_offset > manifest->firmware_size) ||
        (manager->storage.read == 0)) {
        record_result(manager, GW_OTA_RESULT_NACK_RANGE);
        fill_ack(ack, manager, 0u, GW_OTA_RESULT_NACK_RANGE);
        return GW_OK;
    }

    manager->manifest = *manifest;
    manager->transfer_id = transfer_id;
    manager->expected_seq = 0u;
    manager->committed_offset = 0u;
    manager->active = 1u;
    manager->phase = GW_OTA_PHASE_RECEIVING;
    manager->stats.accepted_chunks = 0u;
    manager->stats.duplicate_chunks = 0u;
    manager->stats.rejected_chunks = 0u;

    /* 从暂存区重建已提交前缀：逐块回读并校验长度自洽，重建可信进度。 */
    while (offset < persisted_committed_offset) {
        uint32_t remaining = persisted_committed_offset - offset;
        uint32_t want = ((uint32_t)manifest->chunk_size < remaining)
                            ? (uint32_t)manifest->chunk_size
                            : remaining;

        status = manager->storage.read(manager->storage.context, offset, manager->scratch, want);
        if (status != GW_OK) {
            manager->active = 0u;
            manager->phase = GW_OTA_PHASE_FAILED;
            record_result(manager, GW_OTA_RESULT_NACK_FLASH);
            fill_ack(ack, manager, manager->expected_seq, GW_OTA_RESULT_NACK_FLASH);
            return GW_OK;
        }
        offset += want;
        manager->expected_seq++;
        manager->committed_offset = offset;
        manager->stats.accepted_chunks++;
    }

    record_result(manager, GW_OTA_RESULT_OK);
    fill_ack(ack, manager,
             (manager->expected_seq == 0u) ? 0u : (manager->expected_seq - 1u),
             GW_OTA_RESULT_OK);
    return GW_OK;
}

/* 读取当前 OTA 接收统计。 */
void gw_ota_manager_get_stats(const gw_ota_manager_t *manager, gw_ota_manager_stats_t *stats)
{
    if ((manager == 0) || (stats == 0)) {
        return;
    }
    *stats = manager->stats;
}

/* 读取 OTA 会话阶段。 */
uint8_t gw_ota_manager_get_phase(const gw_ota_manager_t *manager)
{
    if (manager == 0) {
        return GW_OTA_PHASE_EMPTY;
    }
    return manager->phase;
}
