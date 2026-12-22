/**
 ******************************************************************************
 * @file    gw_offline_store.c
 * @brief   NOR 离线与故障记录管理
 * @details 管理扇区和记录槽位，执行恢复扫描、追加、待确认读取与逻辑确认。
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
#include "gw_offline_store.h"

#include "gw_crc.h"

#include <string.h>

#define OFFLINE_SECTOR_MAGIC 0x47574F53u /* GWOS */
#define OFFLINE_RECORD_MAGIC 0x47574F52u /* GWOR */
#define OFFLINE_SECTOR_HEADER_VERSION 2u
#define OFFLINE_RECORD_STATE_PENDING 0x7Fu
#define OFFLINE_RECORD_STATE_CONFIRMED 0x3Fu
#define OFFLINE_UNUSED_U32 0xFFFFFFFFu
#define OFFLINE_MAX_SECTOR_SIZE 4096u

/* 仅由 StorageTask 调用；共用扫描缓冲区，避免占用任务栈。 */
static uint8_t s_sector_scan[OFFLINE_MAX_SECTOR_SIZE];

/* 回调离线区进度钩子，长时间扫描期间可刷新任务心跳。 */
static void report_progress(gw_offline_store_t *store)
{
    if (store->progress != NULL) {
        store->progress(store->progress_context);
    }
}

/* 按小端字节序写入 16 位字段。 */
static void put16(uint8_t *p, uint16_t value)
{
    p[0] = (uint8_t)value;
    p[1] = (uint8_t)(value >> 8u);
}

/* 按小端字节序写入 32 位字段。 */
static void put32(uint8_t *p, uint32_t value)
{
    p[0] = (uint8_t)value;
    p[1] = (uint8_t)(value >> 8u);
    p[2] = (uint8_t)(value >> 16u);
    p[3] = (uint8_t)(value >> 24u);
}

/* 按小端字节序写入 64 位字段。 */
static void put64(uint8_t *p, uint64_t value)
{
    put32(p, (uint32_t)value);
    put32(p + 4u, (uint32_t)(value >> 32u));
}

/* 按小端字节序读取 16 位字段。 */
static uint16_t get16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8u));
}

/* 按小端字节序读取 32 位字段。 */
static uint32_t get32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8u) |
           ((uint32_t)p[2] << 16u) | ((uint32_t)p[3] << 24u);
}

/* 按小端字节序读取 64 位字段。 */
static uint64_t get64(const uint8_t *p)
{
    return (uint64_t)get32(p) | ((uint64_t)get32(p + 4u) << 32u);
}

/* 把离线扇区索引换算为 NOR 绝对地址。 */
static uint32_t sector_address(const gw_offline_store_t *store, uint32_t sector)
{
    return store->base + sector * store->sector_size;
}

/* 根据扇区及记录槽索引计算记录起始地址。 */
static uint32_t slot_address(const gw_offline_store_t *store,
                             uint32_t sector, uint32_t slot)
{
    return sector_address(store, sector) + slot * GW_OFFLINE_SLOT_SIZE;
}

/* 计算扣除扇区头后可容纳的记录槽数。 */
static uint32_t slots_per_sector(const gw_offline_store_t *store)
{
    return store->sector_size / GW_OFFLINE_SLOT_SIZE;
}

/* 按无符号计数器回绕规则比较扇区代数。 */
static uint8_t generation_after(uint32_t lhs, uint32_t rhs)
{
    return ((int32_t)(lhs - rhs) > 0) ? 1u : 0u;
}

/* 读取离线扇区头供后续代数和有效性检查。 */
static gw_status_t read_sector_header(gw_offline_store_t *store,
                                      uint32_t sector,
                                      uint32_t *generation,
                                      uint32_t *overwritten)
{
    uint8_t header[24];
    uint16_t version;
    uint32_t expected;
    gw_status_t status = store->read(store->context, sector_address(store, sector),
                                     header, sizeof(header));
    if (status != GW_OK) {
        return status;
    }
    if (get32(header) == OFFLINE_UNUSED_U32) {
        return GW_ERR_NOT_READY;
    }
    version = get16(header + 4u);
    if ((get32(header) != OFFLINE_SECTOR_MAGIC) ||
        ((version != 1u) && (version != OFFLINE_SECTOR_HEADER_VERSION))) {
        return GW_ERR_CRC;
    }
    expected = gw_crc32(header, (version == 1u) ? 12u : 20u);
    if (expected != get32(header + ((version == 1u) ? 12u : 20u))) {
        return GW_ERR_CRC;
    }
    *generation = get32(header + 8u);
    if (overwritten != NULL) {
        *overwritten = (version == 1u) ? 0u : get32(header + 16u);
    }
    return GW_OK;
}

/* 取有效扇区头的代数。 */
static gw_status_t read_sector_generation(gw_offline_store_t *store,
                                          uint32_t sector,
                                          uint32_t *generation)
{
    return read_sector_header(store, sector, generation, NULL);
}

/* 绑定离线区扫描进度回调。 */
void gw_offline_store_set_progress(gw_offline_store_t *store,
                                   gw_offline_progress_fn progress,
                                   void *context)
{
    if (store != NULL) {
        store->progress = progress;
        store->progress_context = context;
    }
}

/* 擦除待复用扇区并写入本轮扇区头。 */
static gw_status_t format_sector(gw_offline_store_t *store,
                                 uint32_t sector, uint32_t generation,
                                 uint32_t overwritten)
{
    uint8_t header[GW_OFFLINE_SECTOR_HEADER_SIZE];
    gw_status_t status;

    memset(header, 0xFF, sizeof(header));
    put32(header, OFFLINE_SECTOR_MAGIC);
    put16(header + 4u, OFFLINE_SECTOR_HEADER_VERSION);
    put16(header + 6u, 0u);
    put32(header + 8u, generation);
    put32(header + 16u, overwritten);
    put32(header + 20u, gw_crc32(header, 20u));

    status = store->erase_sector(store->context, sector_address(store, sector));
    if (status == GW_OK) {
        status = store->write_erased(store->context, sector_address(store, sector),
                                     header, sizeof(header));
    }
    return status;
}

/* 解析离线记录格式并核对记录有效性。 */
static gw_status_t decode_record(const uint8_t *raw, gw_offline_record_t *record,
                                 uint8_t *state)
{
    uint16_t length;
    uint32_t crc;

    if (get32(raw) == OFFLINE_UNUSED_U32) {
        return GW_ERR_NOT_READY;
    }
    if (get32(raw) != OFFLINE_RECORD_MAGIC) {
        return GW_ERR_CRC;
    }
    if ((raw[4] != OFFLINE_RECORD_STATE_PENDING) &&
        (raw[4] != OFFLINE_RECORD_STATE_CONFIRMED)) {
        return GW_ERR_CRC;
    }
    length = get16(raw + 26u);
    if (length > GW_OFFLINE_RECORD_DATA_MAX) {
        return GW_ERR_OVERFLOW;
    }
    crc = GW_CRC32_INIT;
    crc = gw_crc32_update(crc, raw + 5u, 23u);
    crc = gw_crc32_update(crc, raw + GW_OFFLINE_RECORD_HEADER_SIZE, length);
    if (gw_crc32_finalize(crc) != get32(raw + 28u)) {
        return GW_ERR_CRC;
    }
    if (record != NULL) {
        memset(record, 0, sizeof(*record));
        record->record_type = raw[5];
        record->flags = raw[6];
        record->command = get16(raw + 8u);
        record->record_id = get64(raw + 10u);
        record->timestamp_ms = get64(raw + 18u);
        record->data_length = length;
        if (length != 0u) {
            memcpy(record->data, raw + GW_OFFLINE_RECORD_HEADER_SIZE, length);
        }
    }
    if (state != NULL) {
        *state = raw[4];
    }
    return GW_OK;
}

/* 把 NOR 访问回调和地址范围绑定给离线记录区。 */
gw_status_t gw_offline_store_bind(gw_offline_store_t *store,
                                  gw_offline_read_fn read_fn,
                                  gw_offline_erase_fn erase_fn,
                                  gw_offline_write_fn write_fn,
                                  void *context,
                                  uint32_t base,
                                  uint32_t size,
                                  uint32_t sector_size)
{
    if ((store == NULL) || (read_fn == NULL) || (erase_fn == NULL) ||
        (write_fn == NULL) || (size < sector_size) ||
        (sector_size < (2u * GW_OFFLINE_SLOT_SIZE)) ||
        (sector_size > OFFLINE_MAX_SECTOR_SIZE) ||
        ((sector_size % GW_OFFLINE_SLOT_SIZE) != 0u) ||
        ((base % sector_size) != 0u) || ((size % sector_size) != 0u)) {
        return GW_ERR_INVALID_ARG;
    }
    memset(store, 0, sizeof(*store));
    store->read = read_fn;
    store->erase_sector = erase_fn;
    store->write_erased = write_fn;
    store->context = context;
    store->base = base;
    store->size = size;
    store->sector_size = sector_size;
    store->sector_count = size / sector_size;
    store->next_record_id = 1u;
    store->write_slot = 1u;
    store->replay_slot = 1u;
    return GW_OK;
}

/* 扫描扇区和记录槽，恢复读写位置及计数。 */
/* 离线区启动恢复
 * 比较有效扇区头的代数，定位当前写入扇区与最早的补传扇区。
 * 扫描记录槽恢复写入位置和未确认计数，半写入槽位仍占用空间。
 */
gw_status_t gw_offline_store_init(gw_offline_store_t *store)
{
    uint32_t newest_sector = 0u;
    uint32_t newest_generation = 0u;
    uint32_t oldest_sector = 0u;
    uint32_t oldest_generation = 0u;
    uint8_t found = 0u;
    uint32_t slots;

    if ((store == NULL) || (store->read == NULL)) {
        return GW_ERR_INVALID_ARG;
    }
    slots = slots_per_sector(store);
    for (uint32_t sector = 0u; sector < store->sector_count; ++sector) {
        uint32_t generation;
        report_progress(store);
        if (read_sector_generation(store, sector, &generation) != GW_OK) {
            continue;
        }
        if ((found == 0u) || generation_after(generation, newest_generation)) {
            newest_generation = generation;
            newest_sector = sector;
        }
        if ((found == 0u) || generation_after(oldest_generation, generation)) {
            oldest_generation = generation;
            oldest_sector = sector;
        }
        found = 1u;
    }
    if (found == 0u) {
        gw_status_t status = format_sector(store, 0u, 1u, 0u);
        if (status != GW_OK) {
            return status;
        }
        newest_sector = 0u;
        newest_generation = 1u;
        oldest_sector = 0u;
    }

    store->current_sector = newest_sector;
    store->current_generation = newest_generation;
    store->replay_sector = oldest_sector;
    store->replay_slot = 1u;
    store->write_slot = 1u;
    store->next_record_id = 1u;
    (void)read_sector_header(store, newest_sector, &newest_generation,
                             &store->overwritten_records);

    for (uint32_t sector = 0u; sector < store->sector_count; ++sector) {
        uint32_t generation;
        report_progress(store);
        if (read_sector_generation(store, sector, &generation) != GW_OK) {
            continue;
        }
        if (store->read(store->context, sector_address(store, sector),
                        s_sector_scan, store->sector_size) != GW_OK) {
            return GW_ERR_IO;
        }
        for (uint32_t slot = 1u; slot < slots; ++slot) {
            gw_offline_record_t record;
            uint8_t state;
            uint8_t erased = 1u;
            for (uint32_t byte = 0u; byte < GW_OFFLINE_SLOT_SIZE; ++byte) {
                if (s_sector_scan[slot * GW_OFFLINE_SLOT_SIZE + byte] != 0xFFu) {
                    erased = 0u;
                    break;
                }
            }
            gw_status_t status = decode_record(
                s_sector_scan + slot * GW_OFFLINE_SLOT_SIZE, &record, &state);
            if (erased != 0u) {
                if (sector == newest_sector) {
                    store->write_slot = slot;
                }
                break;
            }
            store->used_slots++;
            if (sector == newest_sector) {
                /* 掉电中断的写入也占用槽位，直到整个扇区循环擦除。 */
                store->write_slot = slot + 1u;
            }
            if (status == GW_OK) {
                if (record.record_id >= store->next_record_id) {
                    store->next_record_id = record.record_id + 1u;
                }
                if ((record.record_type == GW_OFFLINE_RECORD_FAULT) &&
                    (record.record_id > store->latest_fault_id)) {
                    store->latest_fault_id = record.record_id;
                    store->latest_fault_sector = sector;
                    store->latest_fault_slot = slot;
                }
                if (state == OFFLINE_RECORD_STATE_PENDING) {
                    store->pending_records++;
                } else if (record.record_type != GW_OFFLINE_RECORD_FAULT &&
                           record.record_id > store->last_confirmed_id) {
                    store->last_confirmed_id = record.record_id;
                }
            }
        }
    }
    store->initialized = 1u;
    return GW_OK;
}

/* 统计指定扇区中尚未确认的有效记录。 */
static gw_status_t count_pending_sector(gw_offline_store_t *store,
                                        uint32_t sector, uint32_t *used,
                                        uint32_t *pending)
{
    uint8_t raw[GW_OFFLINE_SLOT_SIZE];
    *used = 0u;
    *pending = 0u;
    for (uint32_t slot = 1u; slot < slots_per_sector(store); ++slot) {
        uint8_t state;
        if (store->read(store->context, slot_address(store, sector, slot),
                        raw, sizeof(raw)) != GW_OK) {
            return GW_ERR_IO;
        }
        uint32_t byte = 0u;
        for (; byte < sizeof(raw); ++byte) {
            if (raw[byte] != 0xFFu) {
                break;
            }
        }
        if (byte == sizeof(raw)) {
            break;
        }
        (*used)++;
        if (decode_record(raw, NULL, &state) == GW_OK &&
            state == OFFLINE_RECORD_STATE_PENDING) {
            (*pending)++;
        }
    }
    return GW_OK;
}

/* 分配记录槽并写入记录，必要时切换循环扇区。 */
static gw_status_t append_record(gw_offline_store_t *store,
                                 uint8_t record_type, uint16_t command,
                                 uint64_t timestamp_ms, uint8_t flags,
                                 const uint8_t *data, uint16_t data_length,
                                 uint8_t state, uint64_t *record_id)
{
    uint8_t raw[GW_OFFLINE_SLOT_SIZE];
    uint32_t crc;
    gw_status_t status;

    if ((store == NULL) || (store->initialized == 0u) ||
        (record_type == 0u) || (data_length > GW_OFFLINE_RECORD_DATA_MAX) ||
        ((data_length != 0u) && (data == NULL))) {
        return GW_ERR_INVALID_ARG;
    }
    if (store->write_slot >= slots_per_sector(store)) {
        /* 复用下一个扇区前统计未确认记录，覆盖数只计入实际丢失的记录。 */
        uint32_t next_sector = (store->current_sector + 1u) % store->sector_count;
        uint32_t used = 0u;
        uint32_t lost = 0u;
        status = count_pending_sector(store, next_sector, &used, &lost);
        if (status != GW_OK) {
            return status;
        }
        status = format_sector(store, next_sector, store->current_generation + 1u,
                               store->overwritten_records + lost);
        if (status != GW_OK) {
            return status;
        }
        if (next_sector == store->replay_sector) {
            store->replay_sector = (store->replay_sector + 1u) % store->sector_count;
            store->replay_slot = 1u;
        }
        store->overwritten_records += lost;
        store->used_slots -= used;
        if (store->latest_fault_id != 0u &&
            store->latest_fault_sector == next_sector) {
            store->latest_fault_id = 0u;
            store->latest_fault_lookup_needed = 1u;
        }
        store->pending_records = (lost >= store->pending_records) ?
                                 0u : (store->pending_records - lost);
        store->current_sector = next_sector;
        store->current_generation++;
        store->write_slot = 1u;
    }

    memset(raw, 0xFF, sizeof(raw));
    put32(raw, OFFLINE_RECORD_MAGIC);
    raw[4] = state;
    raw[5] = record_type;
    raw[6] = flags;
    raw[7] = 0u;
    put16(raw + 8u, command);
    put64(raw + 10u, store->next_record_id);
    put64(raw + 18u, timestamp_ms);
    put16(raw + 26u, data_length);
    if (data_length != 0u) {
        memcpy(raw + GW_OFFLINE_RECORD_HEADER_SIZE, data, data_length);
    }
    crc = GW_CRC32_INIT;
    crc = gw_crc32_update(crc, raw + 5u, 23u);
    crc = gw_crc32_update(crc, raw + GW_OFFLINE_RECORD_HEADER_SIZE, data_length);
    put32(raw + 28u, gw_crc32_finalize(crc));
    status = store->write_erased(store->context,
                                 slot_address(store, store->current_sector,
                                              store->write_slot),
                                 raw, sizeof(raw));
    if (status != GW_OK) {
        /* 页写失败后检查槽位是否仍为空；已改变的槽位不能重用。 */
        if (store->read(store->context,
                        slot_address(store, store->current_sector,
                                     store->write_slot), raw,
                        sizeof(raw)) == GW_OK) {
            for (uint32_t byte = 0u; byte < sizeof(raw); ++byte) {
                if (raw[byte] != 0xFFu) {
                    store->write_slot++;
                    store->used_slots++;
                    break;
                }
            }
        }
        return status;
    }
    if (record_id != NULL) {
        *record_id = store->next_record_id;
    }
    store->next_record_id++;
    store->write_slot++;
    store->used_slots++;
    if (state == OFFLINE_RECORD_STATE_PENDING) {
        store->pending_records++;
    }
    if (record_type == GW_OFFLINE_RECORD_FAULT) {
        store->latest_fault_id = store->next_record_id - 1u;
        store->latest_fault_sector = store->current_sector;
        store->latest_fault_slot = store->write_slot - 1u;
        store->latest_fault_lookup_needed = 0u;
    }
    return GW_OK;
}

/* 向离线区追加监测记录。 */
gw_status_t gw_offline_store_append(gw_offline_store_t *store,
                                    uint8_t record_type, uint16_t command,
                                    uint64_t timestamp_ms, uint8_t flags,
                                    const uint8_t *data, uint16_t data_length,
                                    uint64_t *record_id)
{
    return append_record(store, record_type, command, timestamp_ms, flags,
                         data, data_length, OFFLINE_RECORD_STATE_PENDING, record_id);
}

/* 向离线区追加故障日志并关联日志编号。 */
gw_status_t gw_offline_store_append_fault(gw_offline_store_t *store,
                                         uint16_t event_code,
                                         uint64_t timestamp_ms,
                                         uint8_t severity,
                                         const uint8_t *text,
                                         uint16_t text_length)
{
    return append_record(store, GW_OFFLINE_RECORD_FAULT, event_code,
                         timestamp_ms, severity, text, text_length,
                         OFFLINE_RECORD_STATE_PENDING, NULL);
}

/* 定位最近一条有效故障日志。 */
gw_status_t gw_offline_store_latest_fault(gw_offline_store_t *store,
                                         gw_offline_record_t *record)
{
    uint8_t raw[GW_OFFLINE_SLOT_SIZE];
    gw_status_t status;

    if (store == NULL || record == NULL || store->initialized == 0u) {
        return GW_ERR_INVALID_ARG;
    }
    if (store->latest_fault_id == 0u) {
        if (store->latest_fault_lookup_needed == 0u) {
            return GW_ERR_NOT_READY;
        }
        store->latest_fault_lookup_needed = 0u;
        for (uint32_t sector = 0u; sector < store->sector_count; ++sector) {
            uint32_t generation;
            if (read_sector_generation(store, sector, &generation) != GW_OK) {
                continue;
            }
            report_progress(store);
            for (uint32_t slot = 1u; slot < slots_per_sector(store); ++slot) {
                gw_offline_record_t candidate;
                status = store->read(store->context,
                                     slot_address(store, sector, slot), raw,
                                     sizeof(raw));
                if (status != GW_OK) {
                    store->latest_fault_lookup_needed = 1u;
                    return status;
                }
                status = decode_record(raw, &candidate, NULL);
                if (status == GW_OK &&
                    candidate.record_type == GW_OFFLINE_RECORD_FAULT &&
                    candidate.record_id > store->latest_fault_id) {
                    store->latest_fault_id = candidate.record_id;
                    store->latest_fault_sector = sector;
                    store->latest_fault_slot = slot;
                }
            }
        }
        if (store->latest_fault_id == 0u) {
            return GW_ERR_NOT_READY;
        }
    }
    status = store->read(store->context,
                         slot_address(store, store->latest_fault_sector,
                                      store->latest_fault_slot), raw, sizeof(raw));
    if (status != GW_OK) {
        return status;
    }
    status = decode_record(raw, record, NULL);
    return (status == GW_OK && record->record_id == store->latest_fault_id) ?
           GW_OK : GW_ERR_CRC;
}

/* 查找下一条待补传的未确认记录。 */
gw_status_t gw_offline_store_peek(gw_offline_store_t *store,
                                  uint8_t record_type,
                                  gw_offline_record_t *record)
{
    gw_status_t status;
    if (store == NULL) return GW_ERR_INVALID_ARG;
    status = gw_offline_store_peek_step(store, record_type, record,
        store->sector_count * (slots_per_sector(store) - 1u));
    return (status == GW_ERR_BUSY) ? GW_ERR_NOT_READY : status;
}

/* 按扫描预算查找待确认记录，保留跨轮进度。 */
gw_status_t gw_offline_store_peek_step(gw_offline_store_t *store,
                                      uint8_t record_type,
                                      gw_offline_record_t *record,
                                      uint32_t budget)
{
    uint8_t raw[GW_OFFLINE_SLOT_SIZE];
    uint32_t checked = 0u;
    uint32_t max_checks;

    if ((store == NULL) || (record == NULL) || (store->initialized == 0u) || budget == 0u) {
        return GW_ERR_INVALID_ARG;
    }
    max_checks = store->sector_count * (slots_per_sector(store) - 1u);
    if (budget < max_checks) max_checks = budget;
    /* 限制单次查找的槽位数。尚未扫完时由下次调用继续。 */
    while (checked++ < max_checks) {
        uint32_t generation;
        uint8_t state;
        gw_status_t status;

        if (store->replay_slot >= slots_per_sector(store)) {
            store->replay_sector = (store->replay_sector + 1u) % store->sector_count;
            store->replay_slot = 1u;
        }
        if (read_sector_generation(store, store->replay_sector, &generation) != GW_OK) {
            store->replay_sector = (store->replay_sector + 1u) % store->sector_count;
            store->replay_slot = 1u;
            continue;
        }
        status = store->read(store->context,
                             slot_address(store, store->replay_sector,
                                          store->replay_slot), raw, sizeof(raw));
        if (status != GW_OK) {
            return status;
        }
        status = decode_record(raw, record, &state);
        if (status == GW_ERR_NOT_READY) {
            uint8_t erased = 1u;
            for (uint32_t byte = 0u; byte < sizeof(raw); ++byte) {
                if (raw[byte] != 0xFFu) {
                    erased = 0u;
                    break;
                }
            }
            if (erased == 0u) {
                store->replay_slot++;
                continue;
            }
            if (store->replay_sector == store->current_sector) {
                return GW_ERR_NOT_READY;
            }
            store->replay_sector = (store->replay_sector + 1u) % store->sector_count;
            store->replay_slot = 1u;
            continue;
        }
        if (status != GW_OK || state == OFFLINE_RECORD_STATE_CONFIRMED ||
            (record_type != 0u && record->record_type != record_type)) {
            store->replay_slot++;
            continue;
        }
        return GW_OK;
    }
    return GW_ERR_BUSY;
}

/* 持久化指定记录的确认标志。 */
gw_status_t gw_offline_store_confirm(gw_offline_store_t *store,
                                     uint64_t record_id)
{
    uint8_t raw[GW_OFFLINE_SLOT_SIZE];
    gw_offline_record_t record;
    uint8_t state = OFFLINE_RECORD_STATE_CONFIRMED;
    gw_status_t status;

    if ((store == NULL) || (store->initialized == 0u)) {
        return GW_ERR_INVALID_ARG;
    }
    status = store->read(store->context,
                         slot_address(store, store->replay_sector,
                                      store->replay_slot), raw, sizeof(raw));
    if (status != GW_OK) {
        return status;
    }
    status = decode_record(raw, &record, NULL);
    if ((status != GW_OK) || (record.record_id != record_id)) {
        return (status == GW_OK) ? GW_ERR_NOT_READY : status;
    }
    status = store->write_erased(store->context,
                                 slot_address(store, store->replay_sector,
                                              store->replay_slot) + 4u,
                                 &state, 1u);
    if (status == GW_OK) {
        store->last_confirmed_id = record_id;
        store->replay_slot++;
        if (store->pending_records != 0u) {
            store->pending_records--;
        }
    }
    return status;
}

/* 按记录编号在离线区定位有效记录。 */
gw_status_t gw_offline_store_find(gw_offline_store_t *store,
                                  uint8_t record_type,
                                  uint64_t from_timestamp_ms,
                                  uint64_t to_timestamp_ms,
                                  uint64_t after_record_id,
                                  gw_offline_record_t *record)
{
    uint8_t raw[GW_OFFLINE_SLOT_SIZE];
    gw_offline_record_t candidate;
    uint8_t found = 0u;

    if ((store == NULL) || (record == NULL) || (store->initialized == 0u)) {
        return GW_ERR_INVALID_ARG;
    }
    for (uint32_t sector = 0u; sector < store->sector_count; ++sector) {
        uint32_t generation;
        report_progress(store);
        if (read_sector_generation(store, sector, &generation) != GW_OK) {
            continue;
        }
        for (uint32_t slot = 1u; slot < slots_per_sector(store); ++slot) {
            gw_status_t status = store->read(store->context,
                                             slot_address(store, sector, slot),
                                             raw, sizeof(raw));
            if (status != GW_OK) {
                return status;
            }
            status = decode_record(raw, &candidate, NULL);
            if (status == GW_ERR_NOT_READY) {
                uint8_t erased = 1u;
                for (uint32_t byte = 0u; byte < sizeof(raw); ++byte) {
                    if (raw[byte] != 0xFFu) {
                        erased = 0u;
                        break;
                    }
                }
                if (erased != 0u) {
                    break;
                }
                continue;
            }
            if (status != GW_OK || candidate.record_id <= after_record_id ||
                (record_type != 0u && candidate.record_type != record_type) ||
                candidate.timestamp_ms < from_timestamp_ms ||
                (to_timestamp_ms != 0u && candidate.timestamp_ms > to_timestamp_ms)) {
                continue;
            }
            if (found == 0u || candidate.record_id < record->record_id) {
                *record = candidate;
                found = 1u;
            }
        }
    }
    return (found != 0u) ? GW_OK : GW_ERR_NOT_READY;
}

/* 按给定记录编号批量推进确认。 */
gw_status_t gw_offline_store_confirm_through(gw_offline_store_t *store,
                                             uint8_t record_type,
                                             uint64_t record_id)
{
    uint8_t raw[GW_OFFLINE_SLOT_SIZE];
    uint8_t confirmed_state = OFFLINE_RECORD_STATE_CONFIRMED;
    uint32_t confirmed = 0u;

    if ((store == NULL) || (store->initialized == 0u) ||
        (record_type == 0u) || (record_id == 0u)) {
        return GW_ERR_INVALID_ARG;
    }
    for (uint32_t sector = 0u; sector < store->sector_count; ++sector) {
        uint32_t generation;
        report_progress(store);
        if (read_sector_generation(store, sector, &generation) != GW_OK) {
            continue;
        }
        for (uint32_t slot = 1u; slot < slots_per_sector(store); ++slot) {
            gw_offline_record_t record;
            uint8_t state;
            gw_status_t status = store->read(store->context,
                                             slot_address(store, sector, slot),
                                             raw, sizeof(raw));
            if (status != GW_OK) {
                return status;
            }
            status = decode_record(raw, &record, &state);
            if (status == GW_ERR_NOT_READY) {
                break;
            }
            if ((status != GW_OK) || (state != OFFLINE_RECORD_STATE_PENDING) ||
                (record.record_type != record_type) ||
                (record.record_id > record_id)) {
                continue;
            }
            status = store->write_erased(store->context,
                                         slot_address(store, sector, slot) + 4u,
                                         &confirmed_state, 1u);
            if (status != GW_OK) {
                return status;
            }
            confirmed++;
        }
    }
    store->pending_records = (confirmed >= store->pending_records) ?
                             0u : (store->pending_records - confirmed);
    if (record_id > store->last_confirmed_id) {
        store->last_confirmed_id = record_id;
    }
    return GW_OK;
}

/* 返回当前尚未确认的记录计数。 */
uint32_t gw_offline_store_pending(const gw_offline_store_t *store)
{
    return (store == NULL) ? 0u : store->pending_records;
}

/* 返回复用扇区时累计覆盖的未确认记录数。 */
uint32_t gw_offline_store_overwritten(const gw_offline_store_t *store)
{
    return (store == NULL) ? 0u : store->overwritten_records;
}

/* 返回离线区当前剩余可写空间，单位 B。 */
uint32_t gw_offline_store_free_bytes(const gw_offline_store_t *store)
{
    uint32_t capacity_slots;
    if (store == NULL || store->initialized == 0u) {
        return 0u;
    }
    capacity_slots = store->sector_count * (slots_per_sector(store) - 1u);
    return (capacity_slots - store->used_slots) * GW_OFFLINE_SLOT_SIZE;
}
