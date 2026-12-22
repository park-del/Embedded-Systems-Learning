/**
 ******************************************************************************
 * @file    gw_ota_manager.h
 * @brief   OTA 下载会话状态机接口
 * @details 声明类型、参数及调用接口。核对会话、分块顺序和提交进度，在传输结束后检查暂存镜像摘要。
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
#ifndef GW_OTA_MANAGER_H
#define GW_OTA_MANAGER_H

/* OTA Stop-and-Wait 会话状态机，校验块序号、偏移和整镜像摘要。
 * SPI、MQTT 和进度提交经 gw_ota_storage_ops_t 回调接入。
 * 管理器含 1 KiB 块缓冲，应由长生命周期对象持有，避免占用任务栈。
 */

#include "gw_error.h"
#include "gw_ota_protocol.h"

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 暂存区后端：erase 清空 image_size 覆盖扇区；write 写后读回比较。
 * commit_progress 可空；失败返回非 GW_OK，管理器不前移 ACK。
 */
typedef struct
{
    void *context;
    gw_status_t (*erase)(void *context, uint32_t image_size);
    gw_status_t (*write)(void *context, uint32_t offset, const uint8_t *data, uint32_t length);
    gw_status_t (*read)(void *context, uint32_t offset, uint8_t *data, uint32_t length);
    gw_status_t (*commit_progress)(void *context,
                                   uint32_t next_expected_seq,
                                   uint32_t committed_offset,
                                   const gw_ota_manifest_t *manifest);
} gw_ota_storage_ops_t;

/** 会话运行时统计，用于 Web 进度展示与故障注入观测。 */
typedef struct
{
    uint32_t accepted_chunks;
    uint32_t duplicate_chunks;
    uint32_t rejected_chunks;
    uint32_t retried_bytes;
} gw_ota_manager_stats_t;

/** 会话上下文。 */
typedef struct
{
    gw_ota_storage_ops_t storage;
    gw_ota_manifest_t manifest;
    uint32_t transfer_id;
    uint32_t expected_seq;
    uint32_t committed_offset;
    uint8_t phase;
    uint8_t active;
    uint8_t last_result;
    gw_ota_manager_stats_t stats;
    uint8_t scratch[GW_OTA_PROTOCOL_MAX_PAYLOAD];
} gw_ota_manager_t;

/** 绑定存储后端并把会话复位为空闲。 */
gw_status_t gw_ota_manager_init(gw_ota_manager_t *manager, const gw_ota_storage_ops_t *storage);

/* OTA_START 的 transfer_id 为会话标识。
 * 重复 START 不擦除或重置进度，返回当前 next_expected_seq。
 */
gw_status_t gw_ota_manager_start(gw_ota_manager_t *manager,
                                 uint32_t transfer_id,
                                 const gw_ota_manifest_t *manifest,
                                 gw_ota_ack_t *ack);

/** 处理 OTA_DATA。无论成功或拒绝，都会填充 ack 供上层回发。 */
gw_status_t gw_ota_manager_accept_data(gw_ota_manager_t *manager,
                                       const gw_ota_frame_t *frame,
                                       gw_ota_ack_t *ack);

/** 处理 OTA_FINISH：校验字节数并做整镜像 SHA-256 比对。 */
gw_status_t gw_ota_manager_finish(gw_ota_manager_t *manager,
                                  uint32_t transfer_id,
                                  gw_ota_ack_t *ack);

/** 处理 OTA_CANCEL：丢弃未安装的会话，不擦除暂存镜像。 */
gw_status_t gw_ota_manager_cancel(gw_ota_manager_t *manager,
                                  uint32_t transfer_id,
                                  gw_ota_ack_t *ack);

/** 处理 OTA_QUERY：返回设备侧可信进度。 */
gw_status_t gw_ota_manager_query(const gw_ota_manager_t *manager, gw_ota_status_t *status);

/* 按 chunk_size 回读并校验暂存区已提交前缀，失败则不进入 RECEIVING。
 * 整镜像哈希在 FINISH 时重新计算，不在续传阶段缓存。
 */
gw_status_t gw_ota_manager_resume(gw_ota_manager_t *manager,
                                  uint32_t transfer_id,
                                  const gw_ota_manifest_t *manifest,
                                  uint32_t persisted_committed_offset,
                                  gw_ota_ack_t *ack);

/** 读取会话统计副本。 */
void gw_ota_manager_get_stats(const gw_ota_manager_t *manager, gw_ota_manager_stats_t *stats);

/** 读取当前阶段（gw_ota_phase_t）。 */
uint8_t gw_ota_manager_get_phase(const gw_ota_manager_t *manager);

#ifdef __cplusplus
}
#endif

#endif
