/**
 ******************************************************************************
 * @file    test_boot_ota.c
 * @brief   Bootloader 升级主机回归
 * @details 模拟 NOR 和片内 Flash，检查安装决策、试运行及回滚。
 *          使用约束与原有说明：
 *          Bootloader 安装/回滚状态机的故障注入测试（PC 内存假件）。
 *          Bootloader 的安装环节是整个升级链路里唯一"失败即变砖"的地方，所以这里不测
 *          "能不能装成功"，而是逐条验证安全不变量：
 *          - 先验后擦：staging 哈希不符时，App 区必须**一个字节都没动**；
 *          - 无 backup 不安装：缺少可信回退镜像时只能给 INSTALL_BLOCKED，不能擦 App；
 *          - 状态先落盘：erase 失败/掉电后状态落在 INSTALLING/ROLLBACK_REQUIRED，重启能重入；
 *          - 计数而非标志：试运行 3 次未确认即回滚；
 *          - backup 校验不过时绝不擦掉可能还有救的 App。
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

#include "gw_ota_storage.h"
#include "gw_sha256.h"

#include <stdio.h>
#include <string.h>



#define TEST_IMAGE_SIZE 8192u
#define TEST_APP_MODEL 16384u
#define TEST_SECTOR_SIZE OTA_EXT_FLASH_SECTOR_SIZE
#define FAKE_NOR_SIZE (OTA_BACKUP_BASE + TEST_APP_MODEL)

/* 与 0x08xxxxxx 无关的哨兵值：用于判断"App 区是否被写入过"。 */
#define APP_ERASED_BYTE 0xFFu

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

/* ---------------- 假外部 NOR（元数据 + staging + backup） ---------------- */

static uint8_t s_nor[FAKE_NOR_SIZE];
static uint32_t s_nor_erase_calls;

static gw_status_t nor_read(void *context, uint32_t address, uint8_t *buffer, uint32_t length)
{
    (void)context;
    if ((address + length) > FAKE_NOR_SIZE) {
        return GW_ERR_OVERFLOW;
    }
    (void)memcpy(buffer, &s_nor[address], length);
    return GW_OK;
}

static gw_status_t nor_erase_sector(void *context, uint32_t address)
{
    (void)context;
    if (((address % TEST_SECTOR_SIZE) != 0u) || ((address + TEST_SECTOR_SIZE) > FAKE_NOR_SIZE)) {
        return GW_ERR_INVALID_ARG;
    }
    (void)memset(&s_nor[address], 0xFF, TEST_SECTOR_SIZE);
    s_nor_erase_calls++;
    return GW_OK;
}

static gw_status_t nor_write(void *context, uint32_t address, const uint8_t *buffer, uint32_t length)
{
    (void)context;
    if ((address + length) > FAKE_NOR_SIZE) {
        return GW_ERR_OVERFLOW;
    }
    (void)memcpy(&s_nor[address], buffer, length);
    return GW_OK;
}

/* ---------------- 假内部 Flash（App 区） ---------------- */

static uint8_t s_app[TEST_APP_MODEL];
static uint32_t s_app_erase_calls;
static uint32_t s_app_fail_erase;
static uint32_t s_app_fail_program;

static gw_status_t app_erase(void *context)
{
    (void)context;
    if (s_app_fail_erase != 0u) {
        return GW_ERR_IO;
    }
    (void)memset(s_app, APP_ERASED_BYTE, sizeof(s_app));
    s_app_erase_calls++;
    return GW_OK;
}

static gw_status_t app_program(void *context, uint32_t address, const uint8_t *data, uint32_t length)
{
    uint32_t offset;

    (void)context;
    if (s_app_fail_program != 0u) {
        return GW_ERR_IO;
    }
    if ((address < OTA_APP_BASE) || ((address + length) > (OTA_APP_BASE + TEST_APP_MODEL))) {
        return GW_ERR_OVERFLOW;
    }

    offset = address - OTA_APP_BASE;
    (void)memcpy(&s_app[offset], data, length);
    return GW_OK;
}

static gw_status_t app_read(void *context, uint32_t address, uint8_t *buffer, uint32_t length)
{
    uint32_t offset;

    (void)context;
    if ((address < OTA_APP_BASE) || ((address + length) > (OTA_APP_BASE + TEST_APP_MODEL))) {
        return GW_ERR_OVERFLOW;
    }

    offset = address - OTA_APP_BASE;
    (void)memcpy(buffer, &s_app[offset], length);
    return GW_OK;
}

/* ---------------- 组装 ---------------- */

static gw_ota_flash_ops_t s_nor_ops;
static gw_ota_journal_t s_journal;
static boot_ota_t s_ota;

/** 生成一份"向量表合法"的假镜像。 */
static void build_image(uint8_t *out, uint32_t size, uint8_t seed)
{
    (void)memset(out, 0xFF, size);
    for (uint32_t i = 8u; i < size; ++i) {
        out[i] = (uint8_t)((i * 7u + seed) & 0xFFu);
    }
    /* MSP 落在 SRAM 且 8 字节对齐；Reset_Handler 带 Thumb 位并落在镜像内。 */
    out[0] = 0x00u;
    out[1] = 0x80u;
    out[2] = 0x01u;
    out[3] = 0x20u; /* 0x20018000 */
    out[4] = 0x01u;
    out[5] = 0x01u;
    out[6] = 0x01u;
    out[7] = 0x08u; /* 0x08010101，bit0 = 1 */
}

static void fake_wipe(void)
{
    (void)memset(s_nor, 0xFF, sizeof(s_nor));
    (void)memset(s_app, 0xFF, sizeof(s_app));
    s_nor_erase_calls = 0u;
    s_app_erase_calls = 0u;
    s_app_fail_erase = 0u;
    s_app_fail_program = 0u;
}

/** 把 staging 区填成给定镜像。 */
static void stage_image(const uint8_t *image, uint32_t size)
{
    (void)memcpy(&s_nor[OTA_STAGING_BASE], image, size);
}

/** 把 backup 区填成给定镜像。 */
static void backup_image(const uint8_t *image, uint32_t size)
{
    (void)memcpy(&s_nor[OTA_BACKUP_BASE], image, size);
}

/** 直接把 App 区填成给定镜像（模拟"当前正在运行的旧固件"）。 */
static void install_app_direct(const uint8_t *image, uint32_t size)
{
    (void)memset(s_app, APP_ERASED_BYTE, sizeof(s_app));
    (void)memcpy(s_app, image, size);
}

/* read_staging / read_backup 的实际实现：把绝对地址换成假件索引。 */
static gw_status_t ext_read_staging(void *context, uint32_t offset, uint8_t *buffer, uint32_t length)
{
    (void)context;
    return nor_read(NULL, OTA_STAGING_BASE + offset, buffer, length);
}

static gw_status_t ext_read_backup(void *context, uint32_t offset, uint8_t *buffer, uint32_t length)
{
    (void)context;
    return nor_read(NULL, OTA_BACKUP_BASE + offset, buffer, length);
}

static void arm_boot_ota(void)
{
    boot_ota_ext_ops_t ext;
    boot_ota_iflash_ops_t iflash;

    s_nor_ops.context = NULL;
    s_nor_ops.read = nor_read;
    s_nor_ops.erase_sector = nor_erase_sector;
    s_nor_ops.write = nor_write;

    expect_status_internal("journal bind", gw_ota_journal_bind(&s_journal, &s_nor_ops), GW_OK);

    ext.context = NULL;
    ext.read_staging = ext_read_staging;
    ext.read_backup = ext_read_backup;

    iflash.context = NULL;
    iflash.erase_app = app_erase;
    iflash.program = app_program;
    iflash.read_app = app_read;

    (void)memset(&s_ota, 0, sizeof(s_ota));
    expect_status_internal("boot_ota init", boot_ota_init(&s_ota, &s_journal, &ext, &iflash), GW_OK);
}

/** 写入一条元数据记录（直接落盘，绕过任何上层状态）。 */
static void write_metadata(uint8_t state,
                           uint32_t image_size,
                           const uint8_t *image_sha,
                           uint32_t trial_attempts,
                           uint32_t backup_size,
                           const uint8_t *backup_sha)
{
    ota_metadata_view_t metadata;

    (void)memset(&metadata, 0, sizeof(metadata));
    metadata.state = state;
    metadata.target_version = 0x00020100u;
    metadata.image_size = image_size;
    metadata.downloaded_bytes = image_size;
    metadata.image_crc32 = 0x11223344u;
    metadata.trial_attempts = (uint8_t)trial_attempts;
    if (image_sha != NULL) {
        (void)memcpy(metadata.image_sha256, image_sha, OTA_IMAGE_SHA256_SIZE);
    }
    metadata.backup_size = backup_size;
    metadata.backup_crc32 = 0x55667788u;
    if (backup_sha != NULL) {
        (void)memcpy(metadata.backup_sha256, backup_sha, OTA_IMAGE_SHA256_SIZE);
    }

    expect_status_internal("metadata commit", gw_ota_journal_commit(&s_journal, &metadata), GW_OK);
}

/* ==================== 1. 冷启动 ==================== */

static void test_cold_start(void)
{
    uint8_t image[TEST_IMAGE_SIZE];
    boot_ota_decision_t decision;

    fake_wipe();
    arm_boot_ota();

    /* 无元数据 + App 有效：直接启动，不做任何写操作。 */
    build_image(image, sizeof(image), 0x11u);
    install_app_direct(image, sizeof(image));
    expect_status_internal("cold decide", boot_ota_decide(&s_ota, &decision), GW_OK);
    expect_u32("cold action", (uint32_t)decision.action, (uint32_t)BOOT_OTA_ACT_BOOT_APP);
    expect_u32("cold has metadata", (uint32_t)decision.has_metadata, 0u);
    expect_u32("cold app erase not called", s_app_erase_calls, 0u);
    /* 决策路径必须只读：它连元数据扇区都不该擦。 */
    expect_u32("cold nor erase count", s_nor_erase_calls, 0u);

    /* 无元数据 + App 全 0xFF：只能救援，绝不能跳进无效地址。 */
    (void)memset(s_app, APP_ERASED_BYTE, sizeof(s_app));
    expect_status_internal("cold invalid decide", boot_ota_decide(&s_ota, &decision), GW_OK);
    expect_u32("cold invalid action", (uint32_t)decision.action, (uint32_t)BOOT_OTA_ACT_RESCUE);
}

/* ==================== 2. 安装前置条件 ==================== */

static void test_install_blocked_without_backup(void)
{
    uint8_t image[TEST_IMAGE_SIZE];
    uint8_t image_sha[GW_SHA256_DIGEST_SIZE];
    uint8_t old[TEST_IMAGE_SIZE];
    boot_ota_decision_t decision;

    fake_wipe();
    arm_boot_ota();

    build_image(image, sizeof(image), 0x21u);
    build_image(old, sizeof(old), 0x99u);
    install_app_direct(old, sizeof(old));
    stage_image(image, sizeof(image));
    gw_sha256(image, sizeof(image), image_sha);

    /* 请求安装，但 backup_sha256 全 0 = 从未准备过回退镜像。 */
    write_metadata(OTA_STATE_INSTALL_PENDING, sizeof(image), image_sha, 0u, 0u, NULL);

    expect_status_internal("blocked decide", boot_ota_decide(&s_ota, &decision), GW_OK);
    expect_u32("blocked action", (uint32_t)decision.action,
               (uint32_t)BOOT_OTA_ACT_INSTALL_BLOCKED);
    expect_u32("blocked did not erase app", s_app_erase_calls, 0u);
    expect_u32("blocked app untouched", (uint32_t)memcmp(s_app, old, sizeof(old)), 0);

    /* 记录原因后状态退回 DOWNLOAD_READY：服务器补齐 recovery 即可重试。 */
    expect_status_internal("mark blocked",
                           boot_ota_mark_install_blocked(&s_ota, OTA_ERR_NO_RECOVERY), GW_OK);
    expect_u32("blocked persisted state", (uint32_t)s_ota.metadata.state,
               (uint32_t)OTA_STATE_DOWNLOAD_READY);
}

static void test_install_refuses_tampered_staging(void)
{
    uint8_t image[TEST_IMAGE_SIZE];
    uint8_t backup[TEST_IMAGE_SIZE];
    uint8_t image_sha[GW_SHA256_DIGEST_SIZE];
    uint8_t backup_sha[GW_SHA256_DIGEST_SIZE];
    uint8_t old[TEST_IMAGE_SIZE];
    boot_ota_decision_t decision;

    fake_wipe();
    arm_boot_ota();

    build_image(image, sizeof(image), 0x31u);
    build_image(backup, sizeof(backup), 0x41u);
    build_image(old, sizeof(old), 0x99u);
    install_app_direct(old, sizeof(old));
    backup_image(backup, sizeof(backup));
    gw_sha256(image, sizeof(image), image_sha);
    gw_sha256(backup, sizeof(backup), backup_sha);

    /* 暂存内容与记录里的哈希不符（模拟暂存被破坏）。 */
    stage_image(image, sizeof(image));
    s_nor[OTA_STAGING_BASE + 64u] ^= 0xFFu;

    write_metadata(OTA_STATE_INSTALL_PENDING, sizeof(image), image_sha, 0u, sizeof(backup), backup_sha);

    expect_status_internal("tampered decide", boot_ota_decide(&s_ota, &decision), GW_OK);
    expect_u32("tampered action", (uint32_t)decision.action, (uint32_t)BOOT_OTA_ACT_INSTALL);

    /* 关键断言：校验失败必须发生在擦除之前，App 区一个字节都没动。 */
    expect_status_internal("tampered install", boot_ota_install(&s_ota), GW_ERR_CRC);
    expect_u32("tampered erase count", s_app_erase_calls, 0u);
    expect_u32("tampered app untouched", (uint32_t)memcmp(s_app, old, sizeof(old)), 0);
    expect_u32("tampered persisted state", (uint32_t)s_ota.metadata.state,
               (uint32_t)OTA_STATE_DOWNLOAD_READY);
    expect_u32("tampered last_error", (uint32_t)s_ota.metadata.last_error,
               (uint32_t)OTA_ERR_CRC);
}

/* ==================== 3. 安装成功与掉电重入 ==================== */

static void prepare_installable(uint8_t *image,
                                uint8_t *backup,
                                uint8_t *image_sha,
                                uint8_t *backup_sha,
                                uint8_t seed)
{
    build_image(image, TEST_IMAGE_SIZE, seed);
    build_image(backup, TEST_IMAGE_SIZE, (uint8_t)(seed + 0x30u));
    stage_image(image, TEST_IMAGE_SIZE);
    backup_image(backup, TEST_IMAGE_SIZE);
    gw_sha256(image, TEST_IMAGE_SIZE, image_sha);
    gw_sha256(backup, TEST_IMAGE_SIZE, backup_sha);
}

static void test_install_happy_path(void)
{
    uint8_t image[TEST_IMAGE_SIZE];
    uint8_t backup[TEST_IMAGE_SIZE];
    uint8_t image_sha[GW_SHA256_DIGEST_SIZE];
    uint8_t backup_sha[GW_SHA256_DIGEST_SIZE];
    boot_ota_decision_t decision;

    fake_wipe();
    arm_boot_ota();
    prepare_installable(image, backup, image_sha, backup_sha, 0x51u);

    write_metadata(OTA_STATE_INSTALL_PENDING, TEST_IMAGE_SIZE, image_sha, 0u,
                   TEST_IMAGE_SIZE, backup_sha);

    expect_status_internal("install decide", boot_ota_decide(&s_ota, &decision), GW_OK);
    expect_u32("install action", (uint32_t)decision.action, (uint32_t)BOOT_OTA_ACT_INSTALL);

    expect_status_internal("install", boot_ota_install(&s_ota), GW_OK);
    expect_u32("install app matches", (uint32_t)memcmp(s_app, image, TEST_IMAGE_SIZE), 0);
    expect_u32("install erase count", s_app_erase_calls, 1u);
    expect_u32("install state", (uint32_t)s_ota.metadata.state, (uint32_t)OTA_STATE_TRIAL_BOOT);
    expect_u32("install trial attempts", (uint32_t)s_ota.metadata.trial_attempts, 1u);

    /* 安装完成后重入决策必须转入试运行，而不是再次擦写。 */
    expect_status_internal("post-install decide", boot_ota_decide(&s_ota, &decision), GW_OK);
    expect_u32("post-install action", (uint32_t)decision.action, (uint32_t)BOOT_OTA_ACT_TRIAL);
    expect_u32("post-install erase unchanged", s_app_erase_calls, 1u);
}

static void test_install_erase_failure_requests_rollback(void)
{
    uint8_t image[TEST_IMAGE_SIZE];
    uint8_t backup[TEST_IMAGE_SIZE];
    uint8_t image_sha[GW_SHA256_DIGEST_SIZE];
    uint8_t backup_sha[GW_SHA256_DIGEST_SIZE];
    boot_ota_decision_t decision;

    fake_wipe();
    arm_boot_ota();
    prepare_installable(image, backup, image_sha, backup_sha, 0x61u);
    write_metadata(OTA_STATE_INSTALL_PENDING, TEST_IMAGE_SIZE, image_sha, 0u,
                   TEST_IMAGE_SIZE, backup_sha);

    s_app_fail_erase = 1u;
    expect_status_internal("install with erase fail", boot_ota_install(&s_ota), GW_ERR_IO);
    expect_u32("erase fail state", (uint32_t)s_ota.metadata.state,
               (uint32_t)OTA_STATE_ROLLBACK_REQUIRED);

    /* 下一轮决策必须给出回滚，而不是继续尝试安装。 */
    s_app_fail_erase = 0u;
    expect_status_internal("after erase fail decide", boot_ota_decide(&s_ota, &decision), GW_OK);
    expect_u32("after erase fail action", (uint32_t)decision.action,
               (uint32_t)BOOT_OTA_ACT_ROLLBACK);
}

static void test_install_resumes_after_power_cut(void)
{
    uint8_t image[TEST_IMAGE_SIZE];
    uint8_t backup[TEST_IMAGE_SIZE];
    uint8_t image_sha[GW_SHA256_DIGEST_SIZE];
    uint8_t backup_sha[GW_SHA256_DIGEST_SIZE];
    uint8_t garbage[TEST_IMAGE_SIZE];
    boot_ota_decision_t decision;

    fake_wipe();
    arm_boot_ota();
    prepare_installable(image, backup, image_sha, backup_sha, 0x71u);

    /* 模拟"已经在擦写途中掉电"：状态是 INSTALLING，App 区已经是半擦除垃圾。 */
    write_metadata(OTA_STATE_INSTALLING, TEST_IMAGE_SIZE, image_sha, 0u,
                   TEST_IMAGE_SIZE, backup_sha);
    (void)memset(garbage, 0x5Au, sizeof(garbage));
    install_app_direct(garbage, sizeof(garbage));

    expect_status_internal("resume decide", boot_ota_decide(&s_ota, &decision), GW_OK);
    expect_u32("resume action", (uint32_t)decision.action, (uint32_t)BOOT_OTA_ACT_INSTALL);

    expect_status_internal("resume install", boot_ota_install(&s_ota), GW_OK);
    expect_u32("resume app matches", (uint32_t)memcmp(s_app, image, TEST_IMAGE_SIZE), 0);
    expect_u32("resume state", (uint32_t)s_ota.metadata.state, (uint32_t)OTA_STATE_TRIAL_BOOT);
    expect_u32("resume trial attempts", (uint32_t)s_ota.metadata.trial_attempts, 1u);
}

static void test_install_resume_with_broken_staging_rolls_back(void)
{
    uint8_t image[TEST_IMAGE_SIZE];
    uint8_t backup[TEST_IMAGE_SIZE];
    uint8_t image_sha[GW_SHA256_DIGEST_SIZE];
    uint8_t backup_sha[GW_SHA256_DIGEST_SIZE];
    boot_ota_decision_t decision;

    fake_wipe();
    arm_boot_ota();
    prepare_installable(image, backup, image_sha, backup_sha, 0x81u);

    /* INSTALLING 重入 + 暂存已被破坏：App 已不可信，必须走回滚而不是"将错就错"。 */
    s_nor[OTA_STAGING_BASE + 32u] ^= 0xFFu;
    write_metadata(OTA_STATE_INSTALLING, TEST_IMAGE_SIZE, image_sha, 0u,
                   TEST_IMAGE_SIZE, backup_sha);

    expect_status_internal("broken resume install", boot_ota_install(&s_ota), GW_ERR_CRC);
    expect_u32("broken resume state", (uint32_t)s_ota.metadata.state,
               (uint32_t)OTA_STATE_ROLLBACK_REQUIRED);

    expect_status_internal("broken resume decide", boot_ota_decide(&s_ota, &decision), GW_OK);
    expect_u32("broken resume action", (uint32_t)decision.action,
               (uint32_t)BOOT_OTA_ACT_ROLLBACK);

    expect_status_internal("broken resume rollback", boot_ota_rollback(&s_ota), GW_OK);
    expect_u32("broken resume app restored", (uint32_t)memcmp(s_app, backup, TEST_IMAGE_SIZE), 0);
}

/* ==================== 4. 试运行计数与确认 ==================== */

static void test_trial_counting_then_rollback(void)
{
    uint8_t backup[TEST_IMAGE_SIZE];
    uint8_t backup_sha[GW_SHA256_DIGEST_SIZE];
    uint8_t image_sha[GW_SHA256_DIGEST_SIZE];
    uint8_t image[TEST_IMAGE_SIZE];
    boot_ota_decision_t decision;

    fake_wipe();
    arm_boot_ota();
    prepare_installable(image, backup, image_sha, backup_sha, 0x91u);

    /* 新镜像已经装好并处于第 1 次试运行。 */
    install_app_direct(image, sizeof(image));
    write_metadata(OTA_STATE_TRIAL_BOOT, TEST_IMAGE_SIZE, image_sha, 1u,
                   TEST_IMAGE_SIZE, backup_sha);

    /* 连续两次复位都未确认：计数 1 -> 2 -> 3，仍然允许继续试运行。 */
    for (uint32_t attempt = 2u; attempt <= OTA_MAX_TRIAL_ATTEMPTS; ++attempt) {
        expect_status_internal("trial decide", boot_ota_decide(&s_ota, &decision), GW_OK);
        expect_u32("trial action", (uint32_t)decision.action, (uint32_t)BOOT_OTA_ACT_TRIAL);
        expect_status_internal("trial note", boot_ota_note_trial(&s_ota), GW_OK);
        expect_u32("trial attempts", (uint32_t)s_ota.metadata.trial_attempts, attempt);
    }

    /* 达到上限：必须转为回滚。 */
    expect_status_internal("over-limit decide", boot_ota_decide(&s_ota, &decision), GW_OK);
    expect_u32("over-limit action", (uint32_t)decision.action, (uint32_t)BOOT_OTA_ACT_ROLLBACK);
}

static void test_rollback_happy_path(void)
{
    uint8_t image[TEST_IMAGE_SIZE];
    uint8_t backup[TEST_IMAGE_SIZE];
    uint8_t image_sha[GW_SHA256_DIGEST_SIZE];
    uint8_t backup_sha[GW_SHA256_DIGEST_SIZE];
    boot_ota_decision_t decision;

    fake_wipe();
    arm_boot_ota();
    prepare_installable(image, backup, image_sha, backup_sha, 0xA1u);

    install_app_direct(image, sizeof(image));
    write_metadata(OTA_STATE_TRIAL_BOOT, TEST_IMAGE_SIZE, image_sha, OTA_MAX_TRIAL_ATTEMPTS,
                   TEST_IMAGE_SIZE, backup_sha);

    expect_status_internal("rollback decide", boot_ota_decide(&s_ota, &decision), GW_OK);
    expect_u32("rollback action", (uint32_t)decision.action, (uint32_t)BOOT_OTA_ACT_ROLLBACK);

    expect_status_internal("rollback", boot_ota_rollback(&s_ota), GW_OK);
    expect_u32("rollback app restored", (uint32_t)memcmp(s_app, backup, TEST_IMAGE_SIZE), 0);
    expect_u32("rollback state", (uint32_t)s_ota.metadata.state, (uint32_t)OTA_STATE_CONFIRMED);
    expect_u32("rollback trial cleared", (uint32_t)s_ota.metadata.trial_attempts, 0u);
    /* 元数据里的"当前镜像身份"必须换成 backup 的身份，否则后续上报自相矛盾。 */
    expect_u32("rollback image_size follows backup", s_ota.metadata.image_size, TEST_IMAGE_SIZE);
    expect_u32("rollback image_sha follows backup",
               (uint32_t)memcmp(s_ota.metadata.image_sha256, backup_sha,
                                GW_SHA256_DIGEST_SIZE),
               0u);
}

static void test_rollback_refuses_corrupt_backup(void)
{
    uint8_t image[TEST_IMAGE_SIZE];
    uint8_t backup[TEST_IMAGE_SIZE];
    uint8_t image_sha[GW_SHA256_DIGEST_SIZE];
    uint8_t backup_sha[GW_SHA256_DIGEST_SIZE];
    uint8_t current[TEST_IMAGE_SIZE];
    boot_ota_decision_t decision;

    fake_wipe();
    arm_boot_ota();
    prepare_installable(image, backup, image_sha, backup_sha, 0xB1u);

    /* backup 被破坏：绝不能因此把可能还有救的 App 擦掉。 */
    s_nor[OTA_BACKUP_BASE + 128u] ^= 0xFFu;
    install_app_direct(current, sizeof(current));
    write_metadata(OTA_STATE_TRIAL_BOOT, TEST_IMAGE_SIZE, image_sha, OTA_MAX_TRIAL_ATTEMPTS,
                   TEST_IMAGE_SIZE, backup_sha);

    expect_status_internal("corrupt backup decide", boot_ota_decide(&s_ota, &decision), GW_OK);
    expect_u32("corrupt backup action", (uint32_t)decision.action,
               (uint32_t)BOOT_OTA_ACT_ROLLBACK);

    expect_status_internal("corrupt backup rollback", boot_ota_rollback(&s_ota), GW_ERR_CRC);
    expect_u32("corrupt backup erase count", s_app_erase_calls, 0u);
    expect_u32("corrupt backup app untouched",
               (uint32_t)memcmp(s_app, current, TEST_IMAGE_SIZE), 0);
    expect_u32("corrupt backup state", (uint32_t)s_ota.metadata.state,
               (uint32_t)OTA_STATE_RECOVERY);

    /* 状态为 RECOVERY 时必须停在救援模式，不再假装能启动。 */
    expect_status_internal("recovery decide", boot_ota_decide(&s_ota, &decision), GW_OK);
    expect_u32("recovery action", (uint32_t)decision.action, (uint32_t)BOOT_OTA_ACT_RESCUE);
}

/* ==================== 5. 下载完成但未请求安装 ==================== */

static void test_download_ready_boots_current_app(void)
{
    uint8_t image[TEST_IMAGE_SIZE];
    uint8_t backup[TEST_IMAGE_SIZE];
    uint8_t image_sha[GW_SHA256_DIGEST_SIZE];
    uint8_t backup_sha[GW_SHA256_DIGEST_SIZE];
    uint8_t current[TEST_IMAGE_SIZE];
    boot_ota_decision_t decision;

    fake_wipe();
    arm_boot_ota();
    prepare_installable(image, backup, image_sha, backup_sha, 0xC1u);

    build_image(current, sizeof(current), 0x77u);
    install_app_direct(current, sizeof(current));
    write_metadata(OTA_STATE_DOWNLOAD_READY, TEST_IMAGE_SIZE, image_sha, 0u,
                   TEST_IMAGE_SIZE, backup_sha);

    /* 只下载完不等于要安装：必须继续跑当前 App，绝不能擅自擦写。 */
    expect_status_internal("ready decide", boot_ota_decide(&s_ota, &decision), GW_OK);
    expect_u32("ready action", (uint32_t)decision.action, (uint32_t)BOOT_OTA_ACT_BOOT_APP);
    expect_u32("ready erase count", s_app_erase_calls, 0u);
    expect_u32("ready app untouched", (uint32_t)memcmp(s_app, current, TEST_IMAGE_SIZE), 0);
}

/* ==================== 6. 参数校验 ==================== */

static void test_init_validation(void)
{
    boot_ota_ext_ops_t ext;
    boot_ota_iflash_ops_t iflash;

    ext.context = NULL;
    ext.read_staging = ext_read_staging;
    ext.read_backup = ext_read_backup;
    iflash.context = NULL;
    iflash.erase_app = app_erase;
    iflash.program = app_program;
    iflash.read_app = app_read;

    expect_status_internal("init null ota",
                           boot_ota_init(NULL, &s_journal, &ext, &iflash), GW_ERR_INVALID_ARG);
    expect_status_internal("init null journal",
                           boot_ota_init(&s_ota, NULL, &ext, &iflash), GW_ERR_INVALID_ARG);

    {
        boot_ota_ext_ops_t bad_ext = ext;

        bad_ext.read_backup = NULL;
        expect_status_internal("init missing backup read",
                               boot_ota_init(&s_ota, &s_journal, &bad_ext, &iflash),
                               GW_ERR_INVALID_ARG);
    }
    {
        boot_ota_iflash_ops_t bad_iflash = iflash;

        bad_iflash.erase_app = NULL;
        expect_status_internal("init missing erase",
                               boot_ota_init(&s_ota, &s_journal, &ext, &bad_iflash),
                               GW_ERR_INVALID_ARG);
    }

    /* backup 可用性判定：0 长度或全 0 摘要都视为"没有可回退镜像"。 */
    {
        ota_metadata_view_t metadata;

        (void)memset(&metadata, 0, sizeof(metadata));
        expect_u32("backup unusable zero size", (uint32_t)boot_ota_backup_is_usable(&metadata), 0u);
        metadata.backup_size = 1024u;
        expect_u32("backup unusable zero sha", (uint32_t)boot_ota_backup_is_usable(&metadata), 0u);
        metadata.backup_sha256[0] = 1u;
        expect_u32("backup usable", (uint32_t)boot_ota_backup_is_usable(&metadata), 1u);
        metadata.backup_size = OTA_APP_MAX_SIZE + 1u;
        expect_u32("backup unusable oversize", (uint32_t)boot_ota_backup_is_usable(&metadata), 0u);
    }

    expect_u32("chunk count", boot_ota_chunk_count(2050u), 3u);
    expect_u32("chunk count zero", boot_ota_chunk_count(0u), 0u);
}

int main(void)
{
    test_cold_start();
    test_install_blocked_without_backup();
    test_install_refuses_tampered_staging();
    test_install_happy_path();
    test_install_erase_failure_requests_rollback();
    test_install_resumes_after_power_cut();
    test_install_resume_with_broken_staging_rolls_back();
    test_trial_counting_then_rollback();
    test_rollback_happy_path();
    test_rollback_refuses_corrupt_backup();
    test_download_ready_boots_current_app();
    test_init_validation();

    if (s_failures != 0) {
        (void)fprintf(stderr, "boot_ota failures: %d\n", s_failures);
        return 1;
    }
    (void)puts("Bootloader OTA install/rollback decision tree: PASS");
    return 0;
}
