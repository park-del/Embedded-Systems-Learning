/**
 ******************************************************************************
 * @file    test_offline_store.c
 * @brief   离线存储主机回归
 * @details 模拟 NOR 擦写限制，检查恢复、追加、读取和确认。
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

#define FLASH_SIZE (4u * 4096u)

static uint8_t flash_bytes[FLASH_SIZE];
static uint8_t write_torn_once;

static gw_status_t fake_read(void *context, uint32_t address,
                             uint8_t *buffer, uint32_t length)
{
    (void)context;
    if (address + length > FLASH_SIZE) {
        return GW_ERR_OVERFLOW;
    }
    memcpy(buffer, flash_bytes + address, length);
    return GW_OK;
}

static gw_status_t fake_erase(void *context, uint32_t address)
{
    (void)context;
    if ((address % 4096u) != 0u || address + 4096u > FLASH_SIZE) {
        return GW_ERR_INVALID_ARG;
    }
    memset(flash_bytes + address, 0xFF, 4096u);
    return GW_OK;
}

static gw_status_t fake_write(void *context, uint32_t address,
                              const uint8_t *buffer, uint32_t length)
{
    (void)context;
    if (address + length > FLASH_SIZE) {
        return GW_ERR_OVERFLOW;
    }
    if (write_torn_once != 0u) {
        write_torn_once = 0u;
        flash_bytes[address] &= buffer[0];
        return GW_ERR_IO;
    }
    for (uint32_t i = 0u; i < length; ++i) {
        if ((flash_bytes[address + i] & buffer[i]) != buffer[i]) {
            return GW_ERR_IO;
        }
        flash_bytes[address + i] &= buffer[i];
    }
    return GW_OK;
}

int main(void)
{
    gw_offline_store_t store;
    gw_offline_store_t rebooted;
    gw_offline_record_t record;
    const uint8_t first[] = {1u, 2u, 3u, 4u};
    uint64_t id1 = 0u;
    uint64_t id2 = 0u;
    uint64_t id3 = 0u;
    const uint8_t fault_text[] = "MQTT reconnect failed";

    memset(flash_bytes, 0xFF, sizeof(flash_bytes));
    assert(gw_offline_store_bind(&store, fake_read, fake_erase, fake_write,
                                 NULL, 0u, FLASH_SIZE, 4096u) == GW_OK);
    assert(gw_offline_store_init(&store) == GW_OK);
    assert(gw_offline_store_free_bytes(&store) == 4u * 15u * 256u);
    assert(gw_offline_store_append(&store, GW_OFFLINE_RECORD_TELEMETRY,
                                   0x8004u, 100u, 0u, first,
                                   sizeof(first), &id1) == GW_OK);
    assert(gw_offline_store_append(&store, GW_OFFLINE_RECORD_ALARM,
                                   0x800Eu, 200u, 1u, first,
                                   sizeof(first), &id2) == GW_OK);
    assert(id1 == 1u && id2 == 2u);
    assert(gw_offline_store_peek(&store, 0u, &record) == GW_OK);
    assert(record.record_id == id1 && record.command == 0x8004u);
    assert(record.data_length == sizeof(first));
    assert(memcmp(record.data, first, sizeof(first)) == 0);
    assert(gw_offline_store_append_fault(&store, 2u, 250u, 3u,
                                         fault_text, sizeof(fault_text) - 1u) == GW_OK);
    assert(gw_offline_store_pending(&store) == 3u);
    {
        uint32_t original_sector = store.replay_sector;
        uint32_t original_slot = store.replay_slot;
        assert(gw_offline_store_peek_step(&store, GW_OFFLINE_RECORD_FAULT, &record, 1u) == GW_ERR_BUSY);
        assert(gw_offline_store_peek_step(&store, GW_OFFLINE_RECORD_FAULT, &record, 1u) == GW_ERR_BUSY);
        assert(gw_offline_store_peek_step(&store, GW_OFFLINE_RECORD_FAULT, &record, 1u) == GW_OK);
        assert(record.record_id == 3u);
        store.replay_sector = original_sector;
        store.replay_slot = original_slot;
    }
    assert(gw_offline_store_latest_fault(&store, &record) == GW_OK);
    assert(record.command == 2u && record.flags == 3u);
    assert(memcmp(record.data, fault_text, sizeof(fault_text) - 1u) == 0);
    assert(gw_offline_store_confirm(&store, id1) == GW_OK);
    assert(gw_offline_store_peek(&store, 0u, &record) == GW_OK);
    assert(record.record_id == id2);

    /* A reset reconstructs the append position without erasing valid records. */
    assert(gw_offline_store_bind(&rebooted, fake_read, fake_erase, fake_write,
                                 NULL, 0u, FLASH_SIZE, 4096u) == GW_OK);
    assert(gw_offline_store_init(&rebooted) == GW_OK);
    assert(gw_offline_store_pending(&rebooted) == 2u);
    assert(gw_offline_store_latest_fault(&rebooted, &record) == GW_OK);
    assert(memcmp(record.data, fault_text, sizeof(fault_text) - 1u) == 0);
    assert(gw_offline_store_free_bytes(&rebooted) == 4u * 15u * 256u - 3u * 256u);
    assert(gw_offline_store_peek(&rebooted, 0u, &record) == GW_OK);
    assert(record.record_id == id2);
    assert(gw_offline_store_find(&rebooted, GW_OFFLINE_RECORD_ALARM,
                                 150u, 250u, 0u, &record) == GW_OK);
    assert(record.record_id == id2);
    assert(gw_offline_store_append(&rebooted, GW_OFFLINE_RECORD_CAN,
                                   0x800Fu, 300u, 0u, first,
                                   sizeof(first), &id3) == GW_OK);
    assert(gw_offline_store_confirm_through(&rebooted,
                                            GW_OFFLINE_RECORD_CAN,
                                            id3) == GW_OK);
    assert(gw_offline_store_peek(&rebooted,
                                 GW_OFFLINE_RECORD_CAN,
                                 &record) == GW_ERR_NOT_READY);
    assert(gw_offline_store_bind(&rebooted, fake_read, fake_erase, fake_write,
                                 NULL, 0u, FLASH_SIZE, 4096u) == GW_OK);
    assert(gw_offline_store_init(&rebooted) == GW_OK);
    assert(gw_offline_store_peek(&rebooted, GW_OFFLINE_RECORD_FAULT, &record) == GW_OK);
    assert(record.record_id == 3u);
    assert(gw_offline_store_confirm(&rebooted, record.record_id) == GW_OK);
    assert(gw_offline_store_find(&rebooted, GW_OFFLINE_RECORD_FAULT,
                                 0u, 0u, 0u, &record) == GW_OK);
    assert(record.command == 2u);
    assert(gw_offline_store_bind(&store, fake_read, fake_erase, fake_write,
                                 NULL, 0u, FLASH_SIZE, 4096u) == GW_OK);
    assert(gw_offline_store_init(&store) == GW_OK);
    assert(gw_offline_store_peek(&store, GW_OFFLINE_RECORD_FAULT, &record) == GW_ERR_NOT_READY);
    assert(gw_offline_store_latest_fault(&store, &record) == GW_OK);

    /* Recycle a full ring: count overwritten, unconfirmed records. */
    memset(flash_bytes, 0xFF, sizeof(flash_bytes));
    assert(gw_offline_store_bind(&store, fake_read, fake_erase, fake_write,
                                 NULL, 0u, FLASH_SIZE, 4096u) == GW_OK);
    assert(gw_offline_store_init(&store) == GW_OK);
    for (uint32_t i = 0u; i < 60u; ++i) {
        assert(gw_offline_store_append(&store, GW_OFFLINE_RECORD_TELEMETRY,
                                       0x8004u, i, 0u, first,
                                       sizeof(first), NULL) == GW_OK);
    }
    assert(gw_offline_store_free_bytes(&store) == 0u);
    assert(gw_offline_store_append(&store, GW_OFFLINE_RECORD_TELEMETRY,
                                   0x8004u, 61u, 0u, first,
                                   sizeof(first), NULL) == GW_OK);
    assert(gw_offline_store_pending(&store) == 46u);
    assert(gw_offline_store_overwritten(&store) == 15u);
    assert(gw_offline_store_free_bytes(&store) == 14u * 256u);
    assert(gw_offline_store_bind(&rebooted, fake_read, fake_erase, fake_write,
                                 NULL, 0u, FLASH_SIZE, 4096u) == GW_OK);
    assert(gw_offline_store_init(&rebooted) == GW_OK);
    assert(gw_offline_store_overwritten(&rebooted) == 15u);
    assert(gw_offline_store_free_bytes(&rebooted) == 14u * 256u);

    /* An interrupted page program must not be reused as an erased slot. */
    flash_bytes[rebooted.current_sector * 4096u +
                rebooted.write_slot * 256u] = 0u;
    assert(gw_offline_store_bind(&store, fake_read, fake_erase, fake_write,
                                 NULL, 0u, FLASH_SIZE, 4096u) == GW_OK);
    assert(gw_offline_store_init(&store) == GW_OK);
    assert(gw_offline_store_free_bytes(&store) == 13u * 256u);
    assert(gw_offline_store_append(&store, GW_OFFLINE_RECORD_TELEMETRY,
                                   0x8004u, 62u, 0u, first,
                                   sizeof(first), NULL) == GW_OK);
    assert(gw_offline_store_bind(&rebooted, fake_read, fake_erase, fake_write,
                                 NULL, 0u, FLASH_SIZE, 4096u) == GW_OK);
    assert(gw_offline_store_init(&rebooted) == GW_OK);
    assert(gw_offline_store_find(&rebooted, GW_OFFLINE_RECORD_TELEMETRY,
                                 62u, 62u, 0u, &record) == GW_OK);
    assert(record.timestamp_ms == 62u);
    assert(gw_offline_store_overwritten(&rebooted) == 15u);
    assert(gw_offline_store_free_bytes(&rebooted) == 12u * 256u);
    write_torn_once = 1u;
    assert(gw_offline_store_append(&rebooted, GW_OFFLINE_RECORD_TELEMETRY,
                                   0x8004u, 63u, 0u, first,
                                   sizeof(first), NULL) == GW_ERR_IO);
    assert(gw_offline_store_free_bytes(&rebooted) == 11u * 256u);
    assert(gw_offline_store_append(&rebooted, GW_OFFLINE_RECORD_TELEMETRY,
                                   0x8004u, 64u, 0u, first,
                                   sizeof(first), NULL) == GW_OK);
    assert(gw_offline_store_bind(&store, fake_read, fake_erase, fake_write,
                                 NULL, 0u, FLASH_SIZE, 4096u) == GW_OK);
    assert(gw_offline_store_init(&store) == GW_OK);
    assert(gw_offline_store_find(&store, GW_OFFLINE_RECORD_TELEMETRY,
                                 64u, 64u, 0u, &record) == GW_OK);

    /* Normal replay resumes at its cursor after a bounded scan. */
    memset(flash_bytes, 0xFF, sizeof(flash_bytes));
    assert(gw_offline_store_bind(&store, fake_read, fake_erase, fake_write,
                                 NULL, 0u, FLASH_SIZE, 4096u) == GW_OK);
    assert(gw_offline_store_init(&store) == GW_OK);
    for (uint32_t i = 0u; i < 40u; ++i) {
        assert(gw_offline_store_append(&store, GW_OFFLINE_RECORD_TELEMETRY,
                                       0x8004u, i, 0u, first,
                                       sizeof(first), NULL) == GW_OK);
    }
    assert(gw_offline_store_confirm_through(&store,
                                            GW_OFFLINE_RECORD_TELEMETRY,
                                            39u) == GW_OK);
    assert(gw_offline_store_peek_step(&store, 0u, &record, 16u) == GW_ERR_BUSY);
    assert(gw_offline_store_peek_step(&store, 0u, &record, 16u) == GW_ERR_BUSY);
    assert(gw_offline_store_peek_step(&store, 0u, &record, 16u) == GW_OK);
    assert(record.record_id == 40u);

    /* Priority fault ACK must leave older telemetry pending and replayable. */
    memset(flash_bytes, 0xFF, sizeof(flash_bytes));
    assert(gw_offline_store_bind(&store, fake_read, fake_erase, fake_write,
                                 NULL, 0u, FLASH_SIZE, 4096u) == GW_OK);
    assert(gw_offline_store_init(&store) == GW_OK);
    for (uint32_t i = 0u; i < 40u; ++i) {
        assert(gw_offline_store_append(&store, GW_OFFLINE_RECORD_TELEMETRY,
            0x8004u, i, 0u, first, sizeof(first), NULL) == GW_OK);
    }
    assert(gw_offline_store_append_fault(&store, 6u, 100u, 3u,
        fault_text, sizeof(fault_text) - 1u) == GW_OK);
    {
        uint32_t normal_sector = store.replay_sector, normal_slot = store.replay_slot;
        gw_status_t status = GW_ERR_BUSY;
        uint32_t slices = 0u;
        while (status == GW_ERR_BUSY && slices++ < 10u) {
            status = gw_offline_store_peek_step(&store, GW_OFFLINE_RECORD_FAULT, &record, 4u);
        }
        assert(status == GW_ERR_BUSY);
        while (status == GW_ERR_BUSY && slices++ < 20u) {
            status = gw_offline_store_peek_step(&store, GW_OFFLINE_RECORD_FAULT, &record, 4u);
        }
        assert(status == GW_OK && record.record_id == 41u);
        assert(gw_offline_store_confirm(&store, record.record_id) == GW_OK);
        assert(gw_offline_store_pending(&store) == 40u);
        store.replay_sector = normal_sector;
        store.replay_slot = normal_slot;
        assert(gw_offline_store_peek(&store, 0u, &record) == GW_OK);
        assert(record.record_id == 1u);
    }
    assert(gw_offline_store_bind(&rebooted, fake_read, fake_erase, fake_write,
                                 NULL, 0u, FLASH_SIZE, 4096u) == GW_OK);
    assert(gw_offline_store_init(&rebooted) == GW_OK);
    assert(gw_offline_store_pending(&rebooted) == 40u);
    assert(gw_offline_store_peek(&rebooted, GW_OFFLINE_RECORD_FAULT, &record) == GW_ERR_NOT_READY);

    puts("PASS offline NOR ring store");
    return 0;
}
