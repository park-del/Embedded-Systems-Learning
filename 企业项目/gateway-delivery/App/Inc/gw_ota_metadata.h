/**
 ******************************************************************************
 * @file    gw_ota_metadata.h
 * @brief   OTA 元数据编解码与日志提交接口
 * @details 声明类型、参数及调用接口。检查记录格式和校验信息，以代次和提交标记选择有效元数据。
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
#ifndef GW_OTA_METADATA_H
#define GW_OTA_METADATA_H

/* OTA 元数据采用 128 B 小端记录和双槽日志。
 * CRC32 覆盖记录数据；commit marker 最后写，区分半写入记录。
 * 新槽写入并读回校验后才成为有效槽；启动时选最高有效代次。
 * 全部无效时向上层返回未就绪。
 */

#include "gw_error.h"
#include "ota_layout.h"

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** 双副本槽位数量。 */
#define GW_OTA_JOURNAL_SLOT_COUNT 2u

/**
 * @brief 记录编解码。
 *
 * @param record 至少 OTA_METADATA_RECORD_SIZE 字节；编码前会被填成 0xFF，
 *               因此调用方可以直接把缓冲交给页编程。
 */
gw_status_t gw_ota_metadata_encode(const ota_metadata_view_t *meta,
                                   uint8_t *record,
                                   uint32_t record_size);

/**
 * @brief 解码一条记录。
 *
 * 校验顺序：Magic -> schema 版本 -> commit marker -> CRC32 -> 字段范围。
 * 任一步失败返回对应错误码，out 内容不可信。
 */
gw_status_t gw_ota_metadata_decode(const uint8_t *record,
                                   uint32_t record_size,
                                   ota_metadata_view_t *out);

/**
 * @brief 槽位读写回调。
 *
 * write_slot 必须自行完成"必要时擦除扇区 + 页编程"，并在返回 GW_OK 前确认写入成功；
 * 允许实现为"部分写入后掉电"的模拟，日志层会据此判定记录无效。
 */
typedef struct
{
    void *context;
    gw_status_t (*read_slot)(void *context, uint8_t slot, uint8_t *record, uint32_t length);
    gw_status_t (*write_slot)(void *context, uint8_t slot, const uint8_t *record, uint32_t length);
} gw_ota_journal_ops_t;

/** 日志运行上下文。 */
typedef struct
{
    gw_ota_journal_ops_t ops;
    uint32_t last_generation;
    uint8_t active_slot;
    uint8_t has_valid;
} gw_ota_journal_t;

/** 绑定槽位回调并复位本地状态（不读 Flash）。 */
gw_status_t gw_ota_journal_init(gw_ota_journal_t *journal, const gw_ota_journal_ops_t *ops);

/**
 * @brief 扫描两个槽位，选出代次最高且校验通过的记录。
 * @return GW_OK 表示选出有效记录；GW_ERR_NOT_READY 表示两槽都无效（非致命）。
 */
gw_status_t gw_ota_journal_load(gw_ota_journal_t *journal, ota_metadata_view_t *out);

/**
 * @brief 提交一条新记录。
 *
 * 写入非活动槽、读回校验、确认代次一致后才切换活动槽；失败时保持原有效记录不变。
 * meta->generation 会被忽略，由日志层用 last_generation + 1 覆盖。
 */
gw_status_t gw_ota_journal_commit(gw_ota_journal_t *journal, const ota_metadata_view_t *meta);

/** 当前有效槽位；未 load/commit 过时返回 0。 */
uint8_t gw_ota_journal_active_slot(const gw_ota_journal_t *journal);

/** 是否存在通过校验的有效记录。 */
uint8_t gw_ota_journal_has_valid(const gw_ota_journal_t *journal);

/** 当前最大代次；无有效记录时为 0。 */
uint32_t gw_ota_journal_generation(const gw_ota_journal_t *journal);

#ifdef __cplusplus
}
#endif

#endif
