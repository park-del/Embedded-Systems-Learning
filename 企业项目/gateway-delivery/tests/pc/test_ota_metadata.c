/**
 ******************************************************************************
 * @file    test_ota_metadata.c
 * @brief   OTA 元数据日志主机回归
 * @details 模拟记录槽位，检查编解码、提交、选择和错误恢复。
 *          使用约束与原有说明：
 *          OTA 元数据记录与双副本日志的断电/损坏场景测试。
 *          覆盖设计书 6.2 与 12 章 T10：写元数据过程中断电、单槽 CRC 损坏、代次选择、
 *          两槽交替写入，以及 records 字段范围校验。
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
#include "gw_ota_metadata.h"

#include <stdio.h>
#include <string.h>



static int s_failures;

typedef struct
{
    uint8_t slot[GW_OTA_JOURNAL_SLOT_COUNT][OTA_METADATA_RECORD_SIZE];
    uint32_t write_calls[GW_OTA_JOURNAL_SLOT_COUNT];
    int fail_next_write;
    int fail_next_read;
    /* -1 表示完整写入；>=0 表示只写前 N 字节，模拟页编程中途掉电。 */
    int torn_write_bytes;
} fake_journal_t;

static gw_status_t fake_read_slot(void *context, uint8_t slot, uint8_t *record, uint32_t length)
{
    fake_journal_t *fake = (fake_journal_t *)context;

    if ((slot >= GW_OTA_JOURNAL_SLOT_COUNT) || (length > OTA_METADATA_RECORD_SIZE)) {
        return GW_ERR_INVALID_ARG;
    }
    if (fake->fail_next_read != 0) {
        fake->fail_next_read = 0;
        return GW_ERR_IO;
    }
    (void)memcpy(record, fake->slot[slot], length);
    return GW_OK;
}

static gw_status_t fake_write_slot(void *context, uint8_t slot, const uint8_t *record, uint32_t length)
{
    fake_journal_t *fake = (fake_journal_t *)context;
    uint32_t write_length = length;

    if ((slot >= GW_OTA_JOURNAL_SLOT_COUNT) || (length > OTA_METADATA_RECORD_SIZE)) {
        return GW_ERR_INVALID_ARG;
    }
    if (fake->fail_next_write != 0) {
        fake->fail_next_write = 0;
        return GW_ERR_IO;
    }
    if ((fake->torn_write_bytes >= 0) && ((uint32_t)fake->torn_write_bytes < write_length)) {
        write_length = (uint32_t)fake->torn_write_bytes;
    }
    (void)memcpy(fake->slot[slot], record, write_length);
    fake->write_calls[slot]++;
    return GW_OK;
}

static void fake_reset(fake_journal_t *fake)
{
    (void)memset(fake, 0, sizeof(*fake));
    (void)memset(fake->slot, 0xFF, sizeof(fake->slot));
    fake->torn_write_bytes = -1;
}

static void expect_u32(const char *label, uint32_t actual, uint32_t expected)
{
    if (actual != expected) {
        (void)fprintf(stderr, "%-50s expected=%lu actual=%lu\n",
                      label, (unsigned long)expected, (unsigned long)actual);
        s_failures++;
    }
}

static void expect_status(const char *label, gw_status_t actual, gw_status_t expected)
{
    if (actual != expected) {
        (void)fprintf(stderr, "%-50s expected=%d actual=%d\n", label, (int)expected, (int)actual);
        s_failures++;
    }
}

static void make_meta(ota_metadata_view_t *meta, uint8_t state, uint32_t image_size, uint32_t downloaded)
{
    (void)memset(meta, 0, sizeof(*meta));
    meta->state = state;
    meta->target_version = 0x00010300u;
    meta->image_size = image_size;
    meta->downloaded_bytes = downloaded;
    meta->image_crc32 = 0x12345678u;
    meta->backup_size = 4096u;
    meta->backup_crc32 = 0x9ABCDEF0u;
    meta->trial_attempts = 0u;
    meta->last_error = 0u;
    for (uint32_t i = 0u; i < OTA_IMAGE_SHA256_SIZE; ++i) {
        meta->image_sha256[i] = (uint8_t)(0xA0u + i);
        meta->backup_sha256[i] = (uint8_t)(0x50u + i);
    }
}

static fake_journal_t s_fake;
static gw_ota_journal_ops_t s_ops;
static gw_ota_journal_t s_journal;

static void setup(void)
{
    fake_reset(&s_fake);
    s_ops.context = &s_fake;
    s_ops.read_slot = fake_read_slot;
    s_ops.write_slot = fake_write_slot;
    expect_status("journal init", gw_ota_journal_init(&s_journal, &s_ops), GW_OK);
}

static void test_record_roundtrip(void)
{
    ota_metadata_view_t meta;
    ota_metadata_view_t decoded;
    uint8_t record[OTA_METADATA_RECORD_SIZE];

    make_meta(&meta, OTA_STATE_DOWNLOADING, 131072u, 65536u);
    meta.generation = 42u;

    expect_status("encode", gw_ota_metadata_encode(&meta, record, sizeof(record)), GW_OK);
    /* 记录尾部 commit marker 必须存在，且 CRC 之前字段为小端。 */
    expect_u32("record magic le byte0", record[0], 0x54u);
    expect_u32("record generation byte0", record[8], 42u);
    expect_u32("record commit byte0", record[124], 0xA5u);
    /* schema 2：两个 SHA-256 分别落在 offset 44 与 76。 */
    expect_u32("record image_sha256 byte0", record[44], 0xA0u);
    expect_u32("record backup_sha256 byte0", record[76], 0x50u);

    expect_status("decode", gw_ota_metadata_decode(record, sizeof(record), &decoded), GW_OK);
    expect_u32("decoded generation", decoded.generation, 42u);
    expect_u32("decoded state", decoded.state, OTA_STATE_DOWNLOADING);
    expect_u32("decoded image_size", decoded.image_size, 131072u);
    expect_u32("decoded downloaded", decoded.downloaded_bytes, 65536u);
    expect_u32("decoded image_crc32", decoded.image_crc32, 0x12345678u);
    expect_u32("decoded backup_size", decoded.backup_size, 4096u);
    expect_u32("decoded target_version", decoded.target_version, 0x00010300u);
    expect_u32("decoded image_sha256", decoded.image_sha256[0], 0xA0u);
    expect_u32("decoded image_sha256 last", decoded.image_sha256[OTA_IMAGE_SHA256_SIZE - 1u], 0xBFu);
    expect_u32("decoded backup_sha256", decoded.backup_sha256[0], 0x50u);

    /* SHA-256 字段必须被 CRC 覆盖：单独改一个摘要字节即应判 CRC 不符。 */
    record[44] ^= 0x01u;
    expect_status("decode sha256 tampered",
                  gw_ota_metadata_decode(record, sizeof(record), &decoded), GW_ERR_CRC);
    record[44] ^= 0x01u;
    expect_status("decode after sha256 restore",
                  gw_ota_metadata_decode(record, sizeof(record), &decoded), GW_OK);

    /* 超 App 分区容量必须在编码阶段就被拒绝。 */
    meta.image_size = OTA_APP_MAX_SIZE + 1u;
    expect_status("encode oversize", gw_ota_metadata_encode(&meta, record, sizeof(record)),
                  GW_ERR_OVERFLOW);
    meta.image_size = 131072u;

    /* 缓冲太小。 */
    expect_status("encode short buffer",
                  gw_ota_metadata_encode(&meta, record, OTA_METADATA_RECORD_SIZE - 1u),
                  GW_ERR_INVALID_ARG);
    expect_status("decode short buffer",
                  gw_ota_metadata_decode(record, OTA_METADATA_RECORD_SIZE - 1u, &decoded),
                  GW_ERR_INVALID_ARG);
}

static void test_record_rejection(void)
{
    ota_metadata_view_t meta;
    ota_metadata_view_t decoded;
    uint8_t record[OTA_METADATA_RECORD_SIZE];

    make_meta(&meta, OTA_STATE_DOWNLOAD_READY, 32768u, 32768u);
    meta.generation = 1u;
    expect_status("encode", gw_ota_metadata_encode(&meta, record, sizeof(record)), GW_OK);

    /* 全 0xFF（未写过）必须判为未就绪而不是有效空记录。 */
    {
        uint8_t erased[OTA_METADATA_RECORD_SIZE];

        (void)memset(erased, 0xFF, sizeof(erased));
        expect_status("decode erased",
                      gw_ota_metadata_decode(erased, sizeof(erased), &decoded), GW_ERR_NOT_READY);
    }

    record[0] ^= 0xFFu;
    expect_status("decode bad magic",
                  gw_ota_metadata_decode(record, sizeof(record), &decoded), GW_ERR_NOT_READY);
    record[0] ^= 0xFFu;

    /* commit marker 缺失 = 半写入，必须拒绝（T10 的核心判据）。 */
    record[124] = 0xFFu;
    expect_status("decode missing commit",
                  gw_ota_metadata_decode(record, sizeof(record), &decoded), GW_ERR_NOT_READY);
    record[124] = 0xA5u;
    record[125] = 0x5Au;
    record[126] = 0x5Au;
    record[127] = 0xA5u;

    record[20] ^= 0x01u;
    expect_status("decode crc mismatch",
                  gw_ota_metadata_decode(record, sizeof(record), &decoded), GW_ERR_CRC);
    record[20] ^= 0x01u;

    /* schema 版本不匹配：当前期望 2，写 3 必须被判为不兼容。 */
    record[4] = 0x03u;
    expect_status("decode bad schema",
                  gw_ota_metadata_decode(record, sizeof(record), &decoded), GW_ERR_UNSUPPORTED);
    record[4] = (uint8_t)(OTA_METADATA_SCHEMA_VERSION & 0xFFu);

    expect_status("decode recovered",
                  gw_ota_metadata_decode(record, sizeof(record), &decoded), GW_OK);
}

static void test_empty_and_alternating_commit(void)
{
    ota_metadata_view_t meta;
    ota_metadata_view_t loaded;

    setup();

    /* 空 Flash：明确返回未就绪，而不是伪造一条记录。 */
    expect_status("load empty", gw_ota_journal_load(&s_journal, &loaded), GW_ERR_NOT_READY);
    expect_u32("empty has_valid", gw_ota_journal_has_valid(&s_journal), 0u);

    make_meta(&meta, OTA_STATE_DOWNLOADING, 131072u, 1024u);
    expect_status("commit 1", gw_ota_journal_commit(&s_journal, &meta), GW_OK);
    expect_u32("commit1 slot", gw_ota_journal_active_slot(&s_journal), 0u);
    expect_u32("commit1 generation", gw_ota_journal_generation(&s_journal), 1u);

    expect_status("load after commit1", gw_ota_journal_load(&s_journal, &loaded), GW_OK);
    expect_u32("loaded generation 1", loaded.generation, 1u);
    expect_u32("loaded downloaded", loaded.downloaded_bytes, 1024u);

    meta.downloaded_bytes = 2048u;
    expect_status("commit 2", gw_ota_journal_commit(&s_journal, &meta), GW_OK);
    expect_u32("commit2 slot", gw_ota_journal_active_slot(&s_journal), 1u);
    expect_u32("commit2 generation", gw_ota_journal_generation(&s_journal), 2u);
    expect_u32("slot0 writes", s_fake.write_calls[0], 1u);
    expect_u32("slot1 writes", s_fake.write_calls[1], 1u);

    /* 第三次提交回到槽 0：两槽交替，避免持续磨损同一扇区。 */
    meta.downloaded_bytes = 4096u;
    expect_status("commit 3", gw_ota_journal_commit(&s_journal, &meta), GW_OK);
    expect_u32("commit3 slot", gw_ota_journal_active_slot(&s_journal), 0u);
    expect_u32("commit3 generation", gw_ota_journal_generation(&s_journal), 3u);
    expect_u32("slot0 writes again", s_fake.write_calls[0], 2u);

    expect_status("load after commit3", gw_ota_journal_load(&s_journal, &loaded), GW_OK);
    expect_u32("loaded generation 3", loaded.generation, 3u);
    expect_u32("loaded downloaded 3", loaded.downloaded_bytes, 4096u);
}

static void test_torn_write_keeps_previous(void)
{
    ota_metadata_view_t meta;
    ota_metadata_view_t loaded;

    setup();
    make_meta(&meta, OTA_STATE_DOWNLOADING, 131072u, 1024u);
    expect_status("commit 1", gw_ota_journal_commit(&s_journal, &meta), GW_OK);

    /* T10：第二次提交只写前 100 字节，commit marker 停在 0xFF。 */
    s_fake.torn_write_bytes = 100;
    meta.downloaded_bytes = 65536u;
    expect_status("torn commit", gw_ota_journal_commit(&s_journal, &meta), GW_ERR_NOT_READY);

    /* 关键：活动槽与代次不得前移，旧记录必须仍然可用。 */
    expect_u32("torn keeps slot", gw_ota_journal_active_slot(&s_journal), 0u);
    expect_u32("torn keeps generation", gw_ota_journal_generation(&s_journal), 1u);

    expect_status("load after torn", gw_ota_journal_load(&s_journal, &loaded), GW_OK);
    expect_u32("torn loaded generation", loaded.generation, 1u);
    expect_u32("torn loaded downloaded", loaded.downloaded_bytes, 1024u);

    /* 掉电后重试同一份数据：应正常提交成功。 */
    s_fake.torn_write_bytes = -1;
    expect_status("retry commit", gw_ota_journal_commit(&s_journal, &meta), GW_OK);
    expect_u32("retry generation", gw_ota_journal_generation(&s_journal), 2u);
    expect_status("load after retry", gw_ota_journal_load(&s_journal, &loaded), GW_OK);
    expect_u32("retry loaded downloaded", loaded.downloaded_bytes, 65536u);
}

static void test_corrupt_active_slot_falls_back(void)
{
    ota_metadata_view_t meta;
    ota_metadata_view_t loaded;

    setup();
    make_meta(&meta, OTA_STATE_DOWNLOADING, 131072u, 1024u);
    expect_status("commit 1", gw_ota_journal_commit(&s_journal, &meta), GW_OK);
    meta.downloaded_bytes = 2048u;
    expect_status("commit 2", gw_ota_journal_commit(&s_journal, &meta), GW_OK);
    expect_u32("active is slot1", gw_ota_journal_active_slot(&s_journal), 1u);

    /* 破坏活动槽（槽 1）的载荷，CRC 校验将失败。 */
    s_fake.slot[1][24] ^= 0x01u;
    expect_status("load with corrupt active", gw_ota_journal_load(&s_journal, &loaded), GW_OK);
    expect_u32("fallback slot", gw_ota_journal_active_slot(&s_journal), 0u);
    expect_u32("fallback generation", loaded.generation, 1u);
    expect_u32("fallback downloaded", loaded.downloaded_bytes, 1024u);

    /* 两槽都损坏时必须报未就绪，不能瞎选。 */
    s_fake.slot[0][24] ^= 0x01u;
    expect_status("load both corrupt", gw_ota_journal_load(&s_journal, &loaded), GW_ERR_NOT_READY);
    expect_u32("both corrupt has_valid", gw_ota_journal_has_valid(&s_journal), 0u);
}

static void test_generation_selection(void)
{
    ota_metadata_view_t newer;
    ota_metadata_view_t older;
    ota_metadata_view_t loaded;
    uint8_t record[OTA_METADATA_RECORD_SIZE];

    setup();

    /* 手工把"代次更高"的记录放进槽 0，验证选择依据是代次而不是槽位顺序。 */
    make_meta(&newer, OTA_STATE_DOWNLOAD_READY, 131072u, 131072u);
    newer.generation = 9u;
    expect_status("encode newer", gw_ota_metadata_encode(&newer, record, sizeof(record)), GW_OK);
    (void)memcpy(s_fake.slot[0], record, sizeof(record));

    make_meta(&older, OTA_STATE_DOWNLOADING, 131072u, 4096u);
    older.generation = 4u;
    expect_status("encode older", gw_ota_metadata_encode(&older, record, sizeof(record)), GW_OK);
    (void)memcpy(s_fake.slot[1], record, sizeof(record));

    expect_status("load selects higher", gw_ota_journal_load(&s_journal, &loaded), GW_OK);
    expect_u32("selected slot", gw_ota_journal_active_slot(&s_journal), 0u);
    expect_u32("selected generation", loaded.generation, 9u);
    expect_u32("selected state", loaded.state, OTA_STATE_DOWNLOAD_READY);

    /* 之后提交必须写到非活动槽（槽 1），并沿用最高代次 +1。 */
    expect_status("commit after select", gw_ota_journal_commit(&s_journal, &older), GW_OK);
    expect_u32("commit slot after select", gw_ota_journal_active_slot(&s_journal), 1u);
    expect_u32("commit generation after select", gw_ota_journal_generation(&s_journal), 10u);
}

static void test_write_and_read_failures(void)
{
    ota_metadata_view_t meta;
    ota_metadata_view_t loaded;

    setup();
    expect_status("init read fail", gw_ota_journal_init(&s_journal, &s_ops), GW_OK);

    /* 读槽位失败时 load 应报未就绪而不是崩溃。 */
    s_fake.fail_next_read = 1;
    expect_status("load read fail", gw_ota_journal_load(&s_journal, &loaded), GW_ERR_NOT_READY);

    make_meta(&meta, OTA_STATE_DOWNLOADING, 131072u, 512u);
    s_fake.fail_next_write = 1;
    expect_status("commit write fail", gw_ota_journal_commit(&s_journal, &meta), GW_ERR_IO);
    expect_u32("write fail has_valid", gw_ota_journal_has_valid(&s_journal), 0u);

    expect_status("commit after write fail", gw_ota_journal_commit(&s_journal, &meta), GW_OK);
    expect_status("load after write fail", gw_ota_journal_load(&s_journal, &loaded), GW_OK);
    expect_u32("recovered generation", loaded.generation, 1u);

    /* 写成功但读回失败：提交必须失败，活动槽不前移。 */
    s_fake.fail_next_read = 0;
    s_fake.fail_next_write = 0;
    expect_status("commit ok", gw_ota_journal_commit(&s_journal, &meta), GW_OK);
    s_fake.fail_next_read = 1;
    expect_status("commit readback fail", gw_ota_journal_commit(&s_journal, &meta), GW_ERR_IO);
    expect_u32("readback fail keeps generation", gw_ota_journal_generation(&s_journal), 2u);

    /* 初始化参数校验。 */
    expect_status("init null ops", gw_ota_journal_init(&s_journal, 0), GW_ERR_INVALID_ARG);
    {
        gw_ota_journal_ops_t bad;

        bad.context = &s_fake;
        bad.read_slot = 0;
        bad.write_slot = fake_write_slot;
        expect_status("init missing read", gw_ota_journal_init(&s_journal, &bad), GW_ERR_INVALID_ARG);
    }
}

int main(void)
{
    test_record_roundtrip();
    test_record_rejection();
    test_empty_and_alternating_commit();
    test_torn_write_keeps_previous();
    test_corrupt_active_slot_falls_back();
    test_generation_selection();
    test_write_and_read_failures();

    if (s_failures != 0) {
        (void)fprintf(stderr, "OTA metadata failures: %d\n", s_failures);
        return 1;
    }
    (void)puts("OTA metadata record and dual-slot journal: PASS");
    return 0;
}
