/**
 ******************************************************************************
 * @file    test_storage_scan.c
 * @brief   离线扫描对照主机回归
 * @details 对比扫描实现的查询、确认和容量统计结果。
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
#include <assert.h>
#include <stdio.h>
#include <string.h>

#define SECTORS 32u
#define SIZE (SECTORS * 4096u)
typedef struct {
    uint8_t bytes[SIZE];
    uint64_t read_bytes;
    uint32_t reads, writes, state_writes;
    uint32_t fail_read_address, fail_state_write;
    uint8_t torn_payload_once;
} flash_t;
static flash_t old_flash, new_flash;
static gw_offline_store_t old_store, new_store;
static const uint8_t payload[224] = {0x41u, 0x00u, 0xFFu, 0x0Au, 0x0Du};

gw_status_t reference_bind(gw_offline_store_t *, gw_offline_read_fn, gw_offline_erase_fn,
    gw_offline_write_fn, void *, uint32_t, uint32_t, uint32_t);
gw_status_t reference_init(gw_offline_store_t *);
gw_status_t reference_find(gw_offline_store_t *, uint8_t, uint64_t, uint64_t,
    uint64_t, gw_offline_record_t *);
gw_status_t reference_peek_step(gw_offline_store_t *, uint8_t, gw_offline_record_t *, uint32_t);
gw_status_t reference_confirm(gw_offline_store_t *, uint64_t);
gw_status_t reference_confirm_through(gw_offline_store_t *, uint8_t, uint64_t);

static gw_status_t read_flash(void *context, uint32_t address, uint8_t *out, uint32_t n)
{
    flash_t *f = context;
    assert(address <= SIZE && n <= SIZE - address);
    ++f->reads; f->read_bytes += n;
    if (f->fail_read_address >= address && f->fail_read_address - address < n)
        return GW_ERR_IO;
    memcpy(out, f->bytes + address, n);
    return GW_OK;
}
static gw_status_t erase_flash(void *context, uint32_t address)
{
    flash_t *f = context;
    assert(address % 4096u == 0u && address <= SIZE - 4096u);
    memset(f->bytes + address, 0xFF, 4096u);
    return GW_OK;
}
static gw_status_t write_flash(void *context, uint32_t address, const uint8_t *data, uint32_t n)
{
    flash_t *f = context;
    assert(address <= SIZE && n <= SIZE - address);
    ++f->writes;
    if (n == 1u && address % 256u == 4u) {
        ++f->state_writes;
        if (f->state_writes == f->fail_state_write) return GW_ERR_IO;
    }
    if (f->torn_payload_once && n == 256u) {
        f->torn_payload_once = 0u;
        f->bytes[address + 40u] &= 0x11u; /* Entire header stays FF. */
        return GW_ERR_IO;
    }
    for (uint32_t i = 0; i < n; ++i) {
        assert((f->bytes[address + i] & data[i]) == data[i]);
        f->bytes[address + i] &= data[i];
    }
    return GW_OK;
}
static void reset_counts(flash_t *f)
{
    f->read_bytes = 0u; f->reads = f->writes = f->state_writes = 0u;
    f->fail_read_address = UINT32_MAX; f->fail_state_write = 0u; f->torn_payload_once = 0u;
}
static void fresh(void)
{
    memset(&new_flash, 0, sizeof(new_flash));
    memset(new_flash.bytes, 0xFF, SIZE); reset_counts(&new_flash);
    assert(gw_offline_store_bind(&new_store, read_flash, erase_flash, write_flash,
        &new_flash, 0u, SIZE, 4096u) == GW_OK);
    assert(gw_offline_store_init(&new_store) == GW_OK);
}
static void append(uint8_t type, uint16_t length, uint64_t timestamp)
{
    assert(gw_offline_store_append(&new_store, type, 0x8004u, timestamp, 0u,
        payload, length, NULL) == GW_OK);
}
static void clone_reference(void)
{
    memcpy(&old_flash, &new_flash, sizeof(old_flash)); reset_counts(&old_flash);
    assert(reference_bind(&old_store, read_flash, erase_flash, write_flash,
        &old_flash, 0u, SIZE, 4096u) == GW_OK);
    assert(reference_init(&old_store) == GW_OK);
    reset_counts(&old_flash); reset_counts(&new_flash);
}
static void compare_record(const gw_offline_record_t *a, const gw_offline_record_t *b)
{
    assert(a->record_id == b->record_id && a->timestamp_ms == b->timestamp_ms);
    assert(a->record_type == b->record_type && a->command == b->command);
    assert(a->flags == b->flags && a->data_length == b->data_length);
    assert(memcmp(a->data, b->data, a->data_length) == 0);
}
static void print_work(const char *name)
{
    printf("SCAN %-18s old_reads=%lu old_bytes=%llu new_reads=%lu new_bytes=%llu\n",
        name, (unsigned long)old_flash.reads, (unsigned long long)old_flash.read_bytes,
        (unsigned long)new_flash.reads, (unsigned long long)new_flash.read_bytes);
}
static void mixed_queries_and_confirmation(void)
{
    gw_offline_record_t a, b;
    uint64_t cursor = 0u;
    fresh();
    for (uint32_t i = 1u; i <= 460u; ++i)
        append((i % 37u == 0u) ? GW_OFFLINE_RECORD_FAULT : GW_OFFLINE_RECORD_TELEMETRY,
               (i % 37u == 0u) ? 96u : 48u, i * 2u);
    clone_reference();
    for (unsigned i = 0; i < 8u; ++i) {
        assert(reference_find(&old_store, GW_OFFLINE_RECORD_FAULT, 0, 0, cursor, &a) == GW_OK);
        assert(gw_offline_store_find(&new_store, GW_OFFLINE_RECORD_FAULT, 0, 0, cursor, &b) == GW_OK);
        compare_record(&a, &b); cursor = a.record_id;
    }
    print_work("fault_history_8"); assert(new_flash.read_bytes < old_flash.read_bytes / 3u);
    reset_counts(&old_flash); reset_counts(&new_flash);
    assert(reference_find(&old_store, 0u, 10000u, 11000u, 0u, &a) == GW_ERR_NOT_READY);
    assert(gw_offline_store_find(&new_store, 0u, 10000u, 11000u, 0u, &b) == GW_ERR_NOT_READY);
    print_work("time_filter_miss"); assert(new_flash.read_bytes < old_flash.read_bytes / 3u);
    reset_counts(&old_flash); reset_counts(&new_flash);
    assert(reference_confirm_through(&old_store, GW_OFFLINE_RECORD_TELEMETRY, 30u) == GW_OK);
    assert(gw_offline_store_confirm_through(&new_store, GW_OFFLINE_RECORD_TELEMETRY, 30u) == GW_OK);
    assert(old_store.pending_records == new_store.pending_records);
    assert(memcmp(old_flash.bytes, new_flash.bytes, SIZE) == 0);
    print_work("confirm_prefix"); assert(new_flash.read_bytes < old_flash.read_bytes / 3u);
    reset_counts(&old_flash); reset_counts(&new_flash);
    assert(reference_confirm_through(&old_store, GW_OFFLINE_RECORD_TELEMETRY, 30u) == GW_OK);
    assert(gw_offline_store_confirm_through(&new_store, GW_OFFLINE_RECORD_TELEMETRY, 30u) == GW_OK);
    assert(old_store.pending_records == new_store.pending_records);
    print_work("duplicate_confirm"); assert(new_flash.read_bytes < old_flash.read_bytes / 3u);
    for (uint32_t slice = 0u; slice < 10u; ++slice) {
        gw_status_t sa = reference_peek_step(&old_store, GW_OFFLINE_RECORD_FAULT, &a, 4u);
        gw_status_t sb = gw_offline_store_peek_step(&new_store, GW_OFFLINE_RECORD_FAULT, &b, 4u);
        assert(sa == sb && old_store.replay_sector == new_store.replay_sector &&
               old_store.replay_slot == new_store.replay_slot);
        if (sa == GW_OK) { compare_record(&a, &b); break; }
        assert(sa == GW_ERR_BUSY);
    }
}
static void crc_corruption_and_payload_error(void)
{
    gw_offline_record_t record;
    fresh(); append(GW_OFFLINE_RECORD_FAULT, 48u, 10u);
    new_flash.bytes[256u + 32u + 47u] ^= 1u;
    assert(gw_offline_store_find(&new_store, GW_OFFLINE_RECORD_FAULT, 0, 0, 0, &record) == GW_ERR_NOT_READY);
    assert(gw_offline_store_confirm_through(&new_store, GW_OFFLINE_RECORD_FAULT, 1u) == GW_OK);
    assert(new_flash.bytes[260u] == 0x7Fu); /* Bad CRC cannot be confirmed. */
    fresh(); append(GW_OFFLINE_RECORD_FAULT, 48u, 10u);
    new_flash.fail_read_address = 256u + 32u;
    assert(gw_offline_store_find(&new_store, GW_OFFLINE_RECORD_FAULT, 0, 0, 0, &record) == GW_ERR_IO);
    assert(gw_offline_store_confirm_through(&new_store, GW_OFFLINE_RECORD_FAULT, 1u) == GW_ERR_IO);
    assert(new_store.pending_records == 1u && new_flash.bytes[260u] == 0x7Fu);
    reset_counts(&new_flash);
    assert(gw_offline_store_find(&new_store, GW_OFFLINE_RECORD_FAULT, 0, 0, 0, &record) == GW_OK);
}
static void partial_confirmation_count(void)
{
    fresh();
    for (uint32_t i = 0u; i < 3u; ++i) append(GW_OFFLINE_RECORD_TELEMETRY, 48u, i);
    clone_reference(); new_flash.fail_state_write = old_flash.fail_state_write = 2u;
    assert(reference_confirm_through(&old_store, 1u, 3u) == GW_ERR_IO);
    assert(gw_offline_store_confirm_through(&new_store, 1u, 3u) == GW_ERR_IO);
    assert(memcmp(old_flash.bytes, new_flash.bytes, SIZE) == 0);
    assert(old_store.pending_records == 3u && new_store.pending_records == 2u);
    reset_counts(&new_flash);
    assert(gw_offline_store_confirm_through(&new_store, 1u, 3u) == GW_OK);
    assert(new_store.pending_records == 0u);
    assert(gw_offline_store_bind(&new_store, read_flash, erase_flash, write_flash,
        &new_flash, 0u, SIZE, 4096u) == GW_OK);
    assert(gw_offline_store_init(&new_store) == GW_OK && new_store.pending_records == 0u);
}
static void torn_header_and_reboot(void)
{
    gw_offline_record_t record;
    fresh(); append(1u, 48u, 1u);
    new_flash.torn_payload_once = 1u;
    assert(gw_offline_store_append(&new_store, 1u, 0x8004u, 2u, 0u, payload, 48u, NULL) == GW_ERR_IO);
    append(1u, 48u, 3u);
    assert(new_store.used_slots == 3u && new_store.pending_records == 2u);
    assert(gw_offline_store_find(&new_store, 1u, 3u, 3u, 0, &record) == GW_OK && record.record_id == 2u);
    clone_reference();
    assert(reference_confirm_through(&old_store, 1u, 2u) == GW_OK);
    assert(gw_offline_store_confirm_through(&new_store, 1u, 2u) == GW_OK);
    assert(old_store.pending_records == 1u && new_store.pending_records == 0u);
    assert(gw_offline_store_bind(&new_store, read_flash, erase_flash, write_flash,
        &new_flash, 0u, SIZE, 4096u) == GW_OK);
    assert(gw_offline_store_init(&new_store) == GW_OK);
    assert(new_store.pending_records == 0u && new_store.used_slots == 3u);
}
static void maximum_payload_cost_and_ring_wrap(void)
{
    gw_offline_record_t a, b;
    fresh();
    for (unsigned i = 0; i < 30u; ++i) append(1u, 224u, i);
    clone_reference();
    assert(reference_find(&old_store, 1u, 0, 0, 0, &a) == GW_OK);
    assert(gw_offline_store_find(&new_store, 1u, 0, 0, 0, &b) == GW_OK);
    compare_record(&a, &b); print_work("maximum_payload");
    assert(new_flash.read_bytes == old_flash.read_bytes && new_flash.reads > old_flash.reads);
    fresh();
    for (unsigned i = 0; i < SECTORS * 15u + 19u; ++i)
        append(i % 11u ? 1u : 5u, i % 11u ? 48u : 96u, i);
    clone_reference();
    for (unsigned i = 0; i < 20u; ++i) {
        assert(reference_find(&old_store, 0u, 0, 0, i + 20u, &a) == GW_OK);
        assert(gw_offline_store_find(&new_store, 0u, 0, 0, i + 20u, &b) == GW_OK);
        compare_record(&a, &b);
    }
    assert(gw_offline_store_confirm_through(&new_store, 1u, UINT64_MAX) == GW_OK);
    assert(reference_confirm_through(&old_store, 1u, UINT64_MAX) == GW_OK);
    assert(memcmp(old_flash.bytes, new_flash.bytes, SIZE) == 0);
    assert(old_store.pending_records == new_store.pending_records &&
           old_store.overwritten_records == new_store.overwritten_records);
}
static void zero_length_and_invalid_length(void)
{
    gw_offline_record_t a, b;
    fresh(); append(7u, 0u, 20u); clone_reference();
    assert(reference_find(&old_store, 7u, 0, 0, 0, &a) == GW_OK);
    assert(gw_offline_store_find(&new_store, 7u, 0, 0, 0, &b) == GW_OK);
    compare_record(&a, &b);
    assert(reference_confirm_through(&old_store, 7u, 1u) == GW_OK);
    assert(gw_offline_store_confirm_through(&new_store, 7u, 1u) == GW_OK);
    assert(gw_offline_store_find(&new_store, 7u, 0, 0, 0, &b) == GW_OK);
    assert(b.data_length == 0u); /* Confirmed rows remain available to history. */
    fresh(); append(1u, 48u, 1u);
    new_flash.bytes[256u + 26u] = 225u;
    new_flash.bytes[256u + 27u] = 0u;
    clone_reference();
    assert(reference_find(&old_store, 1u, 0, 0, 0, &a) == GW_ERR_NOT_READY);
    assert(gw_offline_store_find(&new_store, 1u, 0, 0, 0, &b) == GW_ERR_NOT_READY);
}
static void completed_prefix_cache(void)
{
    gw_offline_record_t record;
    fresh(); append(1u, 48u, 1u); append(5u, 48u, 2u);
    assert(gw_offline_store_confirm_through(&new_store, 1u, UINT64_MAX) == GW_OK);
    assert(new_store.confirmed_scan_type == 1u && new_store.confirmed_scan_id == 2u);
    reset_counts(&new_flash);
    assert(gw_offline_store_confirm_through(&new_store, 1u, 2u) == GW_OK);
    assert(new_flash.reads == 0u && new_flash.writes == 0u && new_store.pending_records == 1u);
    append(1u, 48u, 3u);
    reset_counts(&new_flash);
    assert(gw_offline_store_confirm_through(&new_store, 1u, 3u) == GW_OK);
    assert(new_flash.reads > 0u && new_store.pending_records == 1u);
    assert(gw_offline_store_confirm_through(&new_store, 5u, 2u) == GW_OK);
    assert(new_store.pending_records == 0u && new_flash.bytes[516u] == 0x3Fu);
    assert(gw_offline_store_bind(&new_store, read_flash, erase_flash, write_flash,
        &new_flash, 0u, SIZE, 4096u) == GW_OK);
    assert(new_store.confirmed_scan_type == 0u);
    assert(gw_offline_store_init(&new_store) == GW_OK);
    reset_counts(&new_flash);
    assert(gw_offline_store_confirm_through(&new_store, 5u, 2u) == GW_OK);
    assert(new_flash.reads > 0u); /* Reboot rebuilds the proof from NOR. */

    fresh(); append(1u, 48u, 1u); append(1u, 48u, 2u);
    new_store.replay_slot = 2u;
    assert(gw_offline_store_confirm(&new_store, 2u) == GW_OK);
    assert(new_store.confirmed_scan_type == 0u);
    assert(gw_offline_store_confirm_through(&new_store, 1u, 2u) == GW_OK);
    assert(new_store.pending_records == 0u && new_flash.bytes[260u] == 0x3Fu);

    fresh(); append(1u, 48u, 1u);
    assert(gw_offline_store_confirm_through(&new_store, 1u, 1u) == GW_OK);
    new_flash.fail_read_address = 0u;
    assert(gw_offline_store_find(&new_store, 1u, 0, 0, 0, &record) == GW_ERR_NOT_READY);
    assert(new_store.confirmed_scan_type == 0u);
    reset_counts(&new_flash);
    assert(gw_offline_store_confirm_through(&new_store, 1u, 1u) == GW_OK);
    assert(new_flash.reads > 0u);

    fresh(); append(1u, 48u, 1u); append(1u, 48u, 2u);
    new_flash.fail_state_write = 2u;
    assert(gw_offline_store_confirm_through(&new_store, 1u, 2u) == GW_ERR_IO);
    assert(new_store.confirmed_scan_type == 0u && new_store.pending_records == 1u);
}
int main(void)
{
    mixed_queries_and_confirmation();
    crc_corruption_and_payload_error();
    partial_confirmation_count();
    torn_header_and_reboot();
    maximum_payload_cost_and_ring_wrap();
    zero_length_and_invalid_length();
    completed_prefix_cache();
    {
        gw_offline_scan_metrics_t m;
        gw_offline_store_get_scan_metrics(&m);
        assert(m.enabled == 1u && m.read_errors > 0u);
        assert(m.peek_read_bytes + m.find_read_bytes + m.through_read_bytes <= m.read_bytes);
    }
    puts("PASS storage compact scan: reference equivalence, CRC, I/O failure, partial count, torn slot, reboot, wrap; host byte counts only");
    return 0;
}
