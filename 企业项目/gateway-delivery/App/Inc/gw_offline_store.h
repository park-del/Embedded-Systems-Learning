/**
 ******************************************************************************
 * @file    gw_offline_store.h
 * @brief   NOR 离线与故障记录管理接口
 * @details 声明类型、参数及调用接口。管理扇区和记录槽位，执行恢复扫描、追加、待确认读取与逻辑确认。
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
#ifndef GW_OFFLINE_STORE_H
#define GW_OFFLINE_STORE_H

#include "gw_error.h"

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define GW_OFFLINE_SLOT_SIZE 256u
#define GW_OFFLINE_SECTOR_HEADER_SIZE GW_OFFLINE_SLOT_SIZE
#define GW_OFFLINE_RECORD_HEADER_SIZE 32u
#define GW_OFFLINE_RECORD_DATA_MAX (GW_OFFLINE_SLOT_SIZE - GW_OFFLINE_RECORD_HEADER_SIZE)

#define GW_OFFLINE_RECORD_TELEMETRY 1u
#define GW_OFFLINE_RECORD_VIBRATION 2u
#define GW_OFFLINE_RECORD_ALARM 3u
#define GW_OFFLINE_RECORD_CAN 4u
#define GW_OFFLINE_RECORD_FAULT 5u

/* 以下接口由 StorageTask 串行调用；写入确认只把状态字节由 1 编程为 0。 */

typedef gw_status_t (*gw_offline_read_fn)(void *context, uint32_t address,
                                          uint8_t *buffer, uint32_t length);
typedef gw_status_t (*gw_offline_erase_fn)(void *context, uint32_t sector_address);
typedef gw_status_t (*gw_offline_write_fn)(void *context, uint32_t address,
                                           const uint8_t *buffer, uint32_t length);
typedef void (*gw_offline_progress_fn)(void *context);

typedef struct {
    uint64_t record_id;
    uint64_t timestamp_ms;
    uint16_t command;
    uint8_t record_type;
    uint8_t flags;
    uint16_t data_length;
    uint8_t data[GW_OFFLINE_RECORD_DATA_MAX];
} gw_offline_record_t;

typedef struct {
    gw_offline_read_fn read;
    gw_offline_erase_fn erase_sector;
    gw_offline_write_fn write_erased;
    gw_offline_progress_fn progress;
    void *context;
    void *progress_context;
    uint32_t base;
    uint32_t size;
    uint32_t sector_size;
    uint32_t sector_count;
    uint32_t current_sector;
    uint32_t current_generation;
    uint32_t write_slot;
    uint32_t replay_sector;
    uint32_t replay_slot;
    uint64_t next_record_id;
    uint64_t last_confirmed_id;
    uint32_t pending_records;
    uint32_t overwritten_records;
    uint32_t used_slots;
    uint32_t latest_fault_sector;
    uint32_t latest_fault_slot;
    uint64_t latest_fault_id;
    uint8_t latest_fault_lookup_needed;
    uint8_t initialized;
} gw_offline_store_t;

/* 把 NOR 访问回调和地址范围绑定给离线记录区。 */
gw_status_t gw_offline_store_bind(gw_offline_store_t *store,
                                  gw_offline_read_fn read_fn,
                                  gw_offline_erase_fn erase_fn,
                                  gw_offline_write_fn write_fn,
                                  void *context,
                                  uint32_t base,
                                  uint32_t size,
                                  uint32_t sector_size);
/* 扫描扇区和记录槽，恢复读写位置及计数。 */
gw_status_t gw_offline_store_init(gw_offline_store_t *store);
/* 绑定离线区扫描进度回调。 */
void gw_offline_store_set_progress(gw_offline_store_t *store,
                                   gw_offline_progress_fn progress,
                                   void *context);
/* 向离线区追加监测记录。 */
gw_status_t gw_offline_store_append(gw_offline_store_t *store,
                                    uint8_t record_type,
                                    uint16_t command,
                                    uint64_t timestamp_ms,
                                    uint8_t flags,
                                    const uint8_t *data,
                                    uint16_t data_length,
                                    uint64_t *record_id);
/* 故障记录在服务器确认后仍保留于本地历史，直到所在扇区被循环覆盖。 */
gw_status_t gw_offline_store_append_fault(gw_offline_store_t *store,
                                         uint16_t event_code,
                                         uint64_t timestamp_ms,
                                         uint8_t severity,
                                         const uint8_t *text,
                                         uint16_t text_length);
/* 定位最近一条有效故障日志。 */
gw_status_t gw_offline_store_latest_fault(gw_offline_store_t *store,
                                         gw_offline_record_t *record);
/* 查找下一条待补传的未确认记录。 */
gw_status_t gw_offline_store_peek(gw_offline_store_t *store,
                                  uint8_t record_type,
                                  gw_offline_record_t *record);
/* 按 budget 限制每次扫描量；返回 GW_ERR_BUSY 时从当前补传游标继续。 */
gw_status_t gw_offline_store_peek_step(gw_offline_store_t *store,
                                      uint8_t record_type,
                                      gw_offline_record_t *record,
                                      uint32_t budget);
/* 查找游标之后最小的记录 ID，包含已经确认的历史记录。 */
gw_status_t gw_offline_store_find(gw_offline_store_t *store,
                                  uint8_t record_type,
                                  uint64_t from_timestamp_ms,
                                  uint64_t to_timestamp_ms,
                                  uint64_t after_record_id,
                                  gw_offline_record_t *record);
/* 持久化指定记录的确认标志。 */
gw_status_t gw_offline_store_confirm(gw_offline_store_t *store,
                                     uint64_t record_id);
/* 按给定记录编号批量推进确认。 */
gw_status_t gw_offline_store_confirm_through(gw_offline_store_t *store,
                                             uint8_t record_type,
                                             uint64_t record_id);
/* 返回当前尚未确认的记录计数。 */
uint32_t gw_offline_store_pending(const gw_offline_store_t *store);
/* 返回复用扇区时累计覆盖的未确认记录数。 */
uint32_t gw_offline_store_overwritten(const gw_offline_store_t *store);
/* 返回离线区当前剩余可写空间，单位 B。 */
uint32_t gw_offline_store_free_bytes(const gw_offline_store_t *store);

#ifdef __cplusplus
}
#endif

#endif
