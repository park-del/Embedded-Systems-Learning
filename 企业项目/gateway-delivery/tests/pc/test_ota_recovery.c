/**
 ******************************************************************************
 * @file    test_ota_recovery.c
 * @brief   OTA 恢复准备主机回归
 * @details 模拟运行镜像和备份 Flash，检查备份与恢复信息生成。
 *          使用约束与原有说明：
 *          App 侧恢复镜像准备（测长 + 验身 + 备份 + 落盘）的单元测试。
 *          覆盖设计书 7.3 的三条要点：
 *          - 不能把 App 区整段 960 KiB 当镜像：必须靠"反向找最后一个非 0xFF 字节"测出真实长度；
 *          - 长度与哈希必须来自实际读回的字节；
 *          - 备份写入被截断/篡改时必须以读回哈希发现，而不是相信写调用返回成功。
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
#include "gw_ota_recovery.h"
#include "gw_crc.h"
#include "gw_sha256.h"

#include <stdio.h>
#include <string.h>



#define TEST_APP_CAPACITY 16384u
#define TEST_IMAGE_SIZE 5000u          /* 故意不是 4 的倍数，也不与扇区对齐 */
#define TEST_SECTOR_SIZE OTA_EXT_FLASH_SECTOR_SIZE
#define TEST_BACKUP_SPAN (TEST_APP_CAPACITY + 2u * TEST_SECTOR_SIZE)

#define FAKE_FLASH_SIZE (OTA_BACKUP_BASE + TEST_BACKUP_SPAN)

static int s_failures;

static void expect_status_internal(const char *label, gw_status_t actual, gw_status_t expected)
{
    if (actual != expected) {
        (void)fprintf(stderr, "%-52s expected=%d actual=%d\n", label, (int)expected, (int)actual);
        s_failures++;
    }
}

static void expect_u32(const char *label, uint32_t actual, uint32_t expected)
{
    if (actual != expected) {
        (void)fprintf(stderr, "%-52s expected=%lu actual=%lu\n",
                      label, (unsigned long)expected, (unsigned long)actual);
        s_failures++;
    }
}

/* ---------------- 假源镜像（当前运行的 App） ---------------- */

static uint8_t s_source[TEST_APP_CAPACITY];

static gw_status_t source_read(void *context, uint32_t offset, uint8_t *buffer, uint32_t length)
{
    (void)context;

    if ((offset + length) > TEST_APP_CAPACITY) {
        return GW_ERR_OVERFLOW;
    }
    (void)memcpy(buffer, &s_source[offset], length);
    return GW_OK;
}

/* ---------------- 假 NOR（backup 分区） ---------------- */

typedef struct
{
    uint8_t bytes[FAKE_FLASH_SIZE];
    uint32_t erase_calls;
    /** 非 0 表示写入时丢弃数据，模拟编程失败/掉电。 */
    uint32_t drop_writes;
    /** 非 0 表示首个写事务后翻转一个字节，模拟静默位翻转。 */
    uint32_t flip_after_write;
    uint32_t flip_done;
} fake_flash_t;

static fake_flash_t s_flash;

static gw_status_t flash_read(void *context, uint32_t address, uint8_t *buffer, uint32_t length)
{
    fake_flash_t *flash = (fake_flash_t *)context;

    if ((address + length) > FAKE_FLASH_SIZE) {
        return GW_ERR_OVERFLOW;
    }
    (void)memcpy(buffer, &flash->bytes[address], length);
    return GW_OK;
}

static gw_status_t flash_erase_sector(void *context, uint32_t address)
{
    fake_flash_t *flash = (fake_flash_t *)context;

    if (((address % TEST_SECTOR_SIZE) != 0u) || ((address + TEST_SECTOR_SIZE) > FAKE_FLASH_SIZE)) {
        return GW_ERR_INVALID_ARG;
    }
    (void)memset(&flash->bytes[address], 0xFF, TEST_SECTOR_SIZE);
    flash->erase_calls++;
    return GW_OK;
}

static gw_status_t flash_write(void *context, uint32_t address, const uint8_t *buffer, uint32_t length)
{
    fake_flash_t *flash = (fake_flash_t *)context;

    if ((address + length) > FAKE_FLASH_SIZE) {
        return GW_ERR_OVERFLOW;
    }
    if (flash->drop_writes != 0u) {
        return GW_OK; /* 假装写成功但什么都没落盘 */
    }

    (void)memcpy(&flash->bytes[address], buffer, length);

    if ((flash->flip_after_write != 0u) && (flash->flip_done == 0u) && (length > 0u)) {
        flash->bytes[address] ^= 0x5Au;
        flash->flip_done = 1u;
    }
    return GW_OK;
}

/* ---------------- 组装 ---------------- */

static gw_ota_recovery_t s_recovery;

static void fake_wipe(void)
{
    (void)memset(&s_flash, 0, sizeof(s_flash));
    (void)memset(s_flash.bytes, 0xFF, sizeof(s_flash.bytes));
}

static void build_source(void)
{
    (void)memset(s_source, 0xFF, sizeof(s_source));
    for (uint32_t i = 0u; i < TEST_IMAGE_SIZE; ++i) {
        /* 保证首两字像合法向量表：MSP 落在 SRAM、Reset_Handler 带 Thumb 位。 */
        s_source[i] = (uint8_t)((i * 13u + 3u) & 0xFFu);
    }
}

static void make_backup_ops(gw_ota_flash_ops_t *ops)
{
    ops->context = &s_flash;
    ops->read = flash_read;
    ops->erase_sector = flash_erase_sector;
    ops->write = flash_write;
}

static void setup_recovery(void)
{
    gw_ota_flash_ops_t ops;

    make_backup_ops(&ops);
    expect_status_internal("recovery init",
                           gw_ota_recovery_init(&s_recovery, source_read, NULL, &ops, NULL, NULL),
                           GW_OK);
}

static uint32_t backup_matches_source(uint32_t size)
{
    return (uint32_t)memcmp(&s_flash.bytes[OTA_BACKUP_BASE], s_source, size) == 0u ? 1u : 0u;
}

/* ---------------- 1. 测长 ---------------- */

static void test_measure(void)
{
    gw_ota_recovery_result_t result;
    uint8_t expect_sha[GW_SHA256_DIGEST_SIZE];

    fake_wipe();
    setup_recovery();

    /* 整段 0xFF：没有任何正在运行的镜像可备份。 */
    (void)memset(s_source, 0xFF, sizeof(s_source));
    expect_status_internal("measure all-erased",
                           gw_ota_recovery_measure(&s_recovery, TEST_APP_CAPACITY, &result),
                           GW_ERR_NOT_READY);
    expect_u32("measure all-erased size", result.backup_size, 0u);

    /* 正常镜像：长度必须落在最后一个非 0xFF 字节之后。 */
    build_source();
    /* 尾字节刻意不是 0xFF，确保"反向找非 FF"不会把它漏掉。 */
    s_source[TEST_IMAGE_SIZE - 1u] = 0x11u;

    expect_status_internal("measure",
                           gw_ota_recovery_measure(&s_recovery, TEST_APP_CAPACITY, &result),
                           GW_OK);
    expect_u32("measure size", result.backup_size, TEST_IMAGE_SIZE);
    expect_u32("measure crc32", result.backup_crc32,
               gw_crc32(s_source, TEST_IMAGE_SIZE));

    gw_sha256(s_source, TEST_IMAGE_SIZE, expect_sha);
    expect_u32("measure sha256", (uint32_t)memcmp(result.backup_sha256, expect_sha,
                                                 GW_SHA256_DIGEST_SIZE), 0u);

    /* 尾部只有一个 0xFF 之外的字节时，长度必须精确停在它后面，不能被扇区粒度放大。 */
    (void)memset(s_source, 0xFF, sizeof(s_source));
    s_source[1] = 0x7Fu;
    expect_status_internal("measure tiny",
                           gw_ota_recovery_measure(&s_recovery, TEST_APP_CAPACITY, &result),
                           GW_OK);
    expect_u32("measure tiny size", result.backup_size, 2u);

    /* 参数校验。 */
    expect_status_internal("measure null result",
                           gw_ota_recovery_measure(&s_recovery, TEST_APP_CAPACITY, NULL),
                           GW_ERR_INVALID_ARG);
    expect_status_internal("measure over limit",
                           gw_ota_recovery_measure(&s_recovery, OTA_APP_MAX_SIZE + 1u, &result),
                           GW_ERR_INVALID_ARG);
}

/* ---------------- 2. 备份与读回校验 ---------------- */

static void test_backup(void)
{
    gw_ota_recovery_result_t result;
    uint32_t expected_sectors;

    fake_wipe();
    build_source();
    setup_recovery();

    expect_status_internal("measure before backup",
                           gw_ota_recovery_measure(&s_recovery, TEST_APP_CAPACITY, &result),
                           GW_OK);
    expect_status_internal("backup",
                           gw_ota_recovery_backup(&s_recovery, &result), GW_OK);
    expect_u32("backup content matches", backup_matches_source(TEST_IMAGE_SIZE), 1u);

    /* 只擦到覆盖镜像所需的最小扇区数，绝不能整片擦除（同片还有 staging 与音频）。 */
    expected_sectors = (TEST_IMAGE_SIZE + TEST_SECTOR_SIZE - 1u) / TEST_SECTOR_SIZE;
    expect_u32("backup erase sectors", s_flash.erase_calls, expected_sectors);

    /* 备份区尾部仍保持擦除态：多余内容不应被写成垃圾。 */
    expect_u32("backup tail untouched",
               s_flash.bytes[OTA_BACKUP_BASE + expected_sectors * TEST_SECTOR_SIZE], 0xFFu);
}

static void test_backup_write_lost(void)
{
    gw_ota_recovery_result_t result;

    fake_wipe();
    build_source();
    setup_recovery();

    expect_status_internal("measure before lost write",
                           gw_ota_recovery_measure(&s_recovery, TEST_APP_CAPACITY, &result),
                           GW_OK);

    /* 写调用全部"成功"但数据没落盘：必须靠读回 SHA-256 发现。 */
    s_flash.drop_writes = 1u;
    expect_status_internal("backup with lost writes",
                           gw_ota_recovery_backup(&s_recovery, &result), GW_ERR_CRC);
    s_flash.drop_writes = 0u;
}

static void test_backup_bit_flip(void)
{
    gw_ota_recovery_result_t result;

    fake_wipe();
    build_source();
    setup_recovery();

    expect_status_internal("measure before bit flip",
                           gw_ota_recovery_measure(&s_recovery, TEST_APP_CAPACITY, &result),
                           GW_OK);

    /* 首个写事务后被翻转一位：源与结果不再一致，必须判 CRC 不符。 */
    s_flash.flip_after_write = 1u;
    s_flash.flip_done = 0u;
    expect_status_internal("backup with bit flip",
                           gw_ota_recovery_backup(&s_recovery, &result), GW_ERR_CRC);
    s_flash.flip_after_write = 0u;
}

/* ---------------- 3. 与元数据存储桥联动 ---------------- */

static void test_prepare_persists_metadata(void)
{
    gw_ota_store_t store;
    gw_ota_flash_ops_t ops;
    gw_ota_recovery_result_t result;
    ota_metadata_view_t progress;

    fake_wipe();
    build_source();
    setup_recovery();

    make_backup_ops(&ops);
    expect_status_internal("store init", gw_ota_store_init(&store, &ops), GW_OK);

    expect_status_internal("prepare recovery",
                           gw_ota_prepare_recovery(&s_recovery, &store, TEST_APP_CAPACITY, &result),
                           GW_OK);
    expect_u32("prepared size", result.backup_size, TEST_IMAGE_SIZE);

    gw_ota_store_get_progress(&store, &progress);
    expect_u32("metadata backup_size", progress.backup_size, TEST_IMAGE_SIZE);
    expect_u32("metadata backup_crc32", progress.backup_crc32,
               gw_crc32(s_source, TEST_IMAGE_SIZE));
    expect_u32("metadata backup_sha256",
               (uint32_t)memcmp(progress.backup_sha256, result.backup_sha256,
                                GW_SHA256_DIGEST_SIZE),
               0u);

    /* 元数据必须真的落到 Flash 上：重建存储桥后仍能读回同一份 backup 身份。 */
    {
        gw_ota_store_t reloaded;
        ota_metadata_view_t replayed;

        expect_status_internal("store reload", gw_ota_store_init(&reloaded, &ops), GW_OK);
        expect_status_internal("store recover", gw_ota_store_recover(&reloaded), GW_OK);
        gw_ota_store_get_progress(&reloaded, &replayed);
        expect_u32("reloaded backup_size", replayed.backup_size, TEST_IMAGE_SIZE);
        expect_u32("reloaded backup_sha256",
                   (uint32_t)memcmp(replayed.backup_sha256, result.backup_sha256,
                                    GW_SHA256_DIGEST_SIZE),
                   0u);
    }

    /*
     * 没有正在运行的镜像时必须整体失败：既不能留下脏 backup，也不能写元数据，
     * 否则 Bootloader 会拿到一个"有 backup 身份但内容不可信"的记录。
     */
    (void)memset(s_source, 0xFF, sizeof(s_source));
    expect_status_internal("prepare with no image",
                           gw_ota_prepare_recovery(&s_recovery, &store, TEST_APP_CAPACITY, &result),
                           GW_ERR_NOT_READY);
}

/* ---------------- 4. 搬运进度上报（看门狗心跳） ---------------- */

/*
 * 这一组测的是"设备会不会被自己的看门狗打死"：备份一份 App 的阻塞时间接近
 * StorageTask 的存活性预算（心跳阈值 2000 ms + IWDG 8000 ms），因此必须保证
 * 每个工作单元结束后都上报一次。断言的是调用次数下界而非精确值——
 * 调整分块粒度不应让测试变红，少报一次就必须变红。
 */

static uint32_t s_progress_calls;
static uint32_t s_progress_last_done;
static uint32_t s_progress_last_total;
static uint32_t s_progress_total_regression;
static void *s_progress_context_seen;

static void progress_counter(void *context, uint32_t done, uint32_t total)
{
    s_progress_calls++;
    s_progress_context_seen = context;
    if (done > total) {
        s_progress_total_regression++;
    }
    s_progress_last_done = done;
    s_progress_last_total = total;
}

static void reset_progress_probe(void)
{
    s_progress_calls = 0u;
    s_progress_last_done = 0u;
    s_progress_last_total = 0u;
    s_progress_total_regression = 0u;
    s_progress_context_seen = NULL;
}

static void test_progress_callback(void)
{
    gw_ota_flash_ops_t ops;
    gw_ota_recovery_result_t result;
    uint32_t expected_sectors = (TEST_IMAGE_SIZE + TEST_SECTOR_SIZE - 1u) / TEST_SECTOR_SIZE;
    uint32_t expected_chunks = (TEST_IMAGE_SIZE + GW_OTA_RECOVERY_CHUNK_BYTES - 1u) /
                               GW_OTA_RECOVERY_CHUNK_BYTES;

    fake_wipe();
    build_source();

    make_backup_ops(&ops);
    expect_status_internal("progress recovery init",
                           gw_ota_recovery_init(&s_recovery, source_read, NULL, &ops,
                                                progress_counter, &s_flash),
                           GW_OK);

    /* 测长阶段至少要在反向扫描结束后报一次（含哈希分块）。 */
    reset_progress_probe();
    expect_status_internal("measure with progress",
                           gw_ota_recovery_measure(&s_recovery, TEST_APP_CAPACITY, &result),
                           GW_OK);
    expect_u32("measure reported progress", (s_progress_calls > 0u) ? 1u : 0u, 1u);
    expect_u32("measure progress reached image size", s_progress_last_done, TEST_IMAGE_SIZE);
    expect_u32("measure progress total", s_progress_last_total, TEST_IMAGE_SIZE);
    expect_u32("measure progress context passed", (s_progress_context_seen == &s_flash) ? 1u : 0u, 1u);

    /* 备份阶段：擦除逐扇区一次 + 写入逐块一次 + 回读逐块一次，一次都不能少。 */
    reset_progress_probe();
    expect_status_internal("backup with progress",
                           gw_ota_recovery_backup(&s_recovery, &result), GW_OK);
    expect_u32("backup progress one call per work unit",
               (s_progress_calls >= (expected_sectors + 2u * expected_chunks)) ? 1u : 0u, 1u);
    expect_u32("backup progress ends at full image", s_progress_last_done, TEST_IMAGE_SIZE);
    expect_u32("backup progress total is backup size", s_progress_last_total, TEST_IMAGE_SIZE);
    expect_u32("progress never reported done > total", s_progress_total_regression, 0u);

    /*
     * 回调是可选的：不绑定（NULL）时上述所有路径仍必须完整跑通。
     * 上面 1~3 组的 setup_recovery() 就是 NULL 场景的回归覆盖。
     */
    fake_wipe();
    build_source();
    make_backup_ops(&ops);
    expect_status_internal("progress optional init",
                           gw_ota_recovery_init(&s_recovery, source_read, NULL, &ops, NULL, NULL),
                           GW_OK);
    expect_status_internal("measure without progress callback",
                           gw_ota_recovery_measure(&s_recovery, TEST_APP_CAPACITY, &result),
                           GW_OK);
    expect_status_internal("backup without progress callback",
                           gw_ota_recovery_backup(&s_recovery, &result), GW_OK);
    expect_u32("backup without callback still correct",
               backup_matches_source(TEST_IMAGE_SIZE), 1u);

    /* 底层擦除失败时必须把错误原样返回，不能被进度上报掩盖。 */
    fake_wipe();
    build_source();
    make_backup_ops(&ops);
    expect_status_internal("progress failing init",
                           gw_ota_recovery_init(&s_recovery, source_read, NULL, &ops,
                                                progress_counter, &s_flash),
                           GW_OK);
    expect_status_internal("measure before failing backup",
                           gw_ota_recovery_measure(&s_recovery, TEST_APP_CAPACITY, &result),
                           GW_OK);
    s_flash.drop_writes = 1u;
    reset_progress_probe();
    expect_status_internal("backup failure still reported",
                           gw_ota_recovery_backup(&s_recovery, &result), GW_ERR_CRC);
    expect_u32("failed backup still reported progress",
               (s_progress_calls >= expected_sectors) ? 1u : 0u, 1u);
    s_flash.drop_writes = 0u;
}

int main(void)
{
    test_measure();
    test_backup();
    test_backup_write_lost();
    test_backup_bit_flip();
    test_prepare_persists_metadata();
    test_progress_callback();

    if (s_failures != 0) {
        (void)fprintf(stderr, "OTA recovery failures: %d\n", s_failures);
        return 1;
    }
    (void)puts("OTA recovery image measure/backup: PASS");
    return 0;
}
