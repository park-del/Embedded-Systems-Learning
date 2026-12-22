/**
 ******************************************************************************
 * @file    boot_main.c
 * @brief   Bootloader 启动入口
 * @details 绑定 NOR 与片内 Flash 接口，根据元数据执行启动、安装、试运行或回滚。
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
#include "boot_app.h"
#include "boot_console.h"
#include "boot_iflash.h"
#include "boot_nor.h"
#include "boot_ota.h"
#include "ota_layout.h"
#include "stm32f4xx_hal.h"

/* Bootloader 绑定 SPI1 NOR、内部 Flash 与元数据日志。
 * boot_ota_decide() 决定安装、回滚或救援；有限步数循环允许同次启动回滚。
 * 步数耗尽进入救援模式。
 */

void SystemClock_Config(void);

#define BOOT_DECISION_STEPS 4u

static gw_ota_journal_t s_journal;
static boot_ota_t s_ota;

/* 在跳转试运行 App 前启动看门狗保护。 */
static gw_status_t boot_arm_trial_guard(void)
{
    uint32_t started;

    __HAL_DBGMCU_FREEZE_IWDG();
    IWDG->KR = 0xCCCCu;
    IWDG->KR = 0x5555u;
    IWDG->PR = OTA_TRIAL_IWDG_PRESCALER;
    IWDG->RLR = OTA_TRIAL_IWDG_RELOAD;
    started = HAL_GetTick();
    while ((IWDG->SR & (IWDG_SR_PVU | IWDG_SR_RVU)) != 0u) {
        if ((uint32_t)(HAL_GetTick() - started) >= 100u) {
            return GW_ERR_TIMEOUT;
        }
    }
    IWDG->KR = 0xAAAAu;
    return GW_OK;
}

/* OTA 硬件回调。 */

static gw_status_t hal_erase_app(void *context)
{
    (void)context;
    return (boot_iflash_erase_app() == BOOT_OK) ? GW_OK : GW_ERR_IO;
}

/* 把 OTA 安装写入请求适配到片内 Flash 驱动。 */
static gw_status_t hal_program(void *context, uint32_t address, const uint8_t *data, uint32_t length)
{
    (void)context;
    return (boot_iflash_program(address, data, length) == BOOT_OK) ? GW_OK : GW_ERR_IO;
}

/* 把 OTA 片内镜像读取请求适配到 App 地址空间。 */
static gw_status_t hal_read_app(void *context, uint32_t address, uint8_t *buffer, uint32_t length)
{
    (void)context;
    return (boot_iflash_read(address, buffer, length) == BOOT_OK) ? GW_OK : GW_ERR_IO;
}

/* 启动终止路径。 */

static void boot_rescue(const char *reason)
{
    boot_console_write("BOOT RESCUE: ");
    boot_console_write(reason);
    boot_console_write("\r\n");
    for (;;) {
        HAL_Delay(500u);
    }
}

/** 向量校验失败时留在救援模式。 */
static void boot_jump_or_rescue(void)
{
    if (boot_app_validate_vector(OTA_APP_BASE, OTA_APP_MAX_SIZE) == BOOT_OK) {
        if (s_ota.metadata.state == OTA_STATE_TRIAL_BOOT) {
            /* 试运行 App 失活后由 IWDG 复位，消耗一次试运行机会。 */
            if (boot_arm_trial_guard() != GW_OK) {
                boot_rescue("trial watchdog failed");
            }
            boot_console_write("BOOT TRIAL GUARD ARMED\r\n");
        }
        boot_console_write("BOOT JUMP APP\r\n");
        boot_app_jump(OTA_APP_BASE);
    }
    boot_rescue("app invalid");
}

/* 经启动串口记录本次 Bootloader 决策。 */
static void boot_report_decision(const boot_ota_decision_t *decision)
{
    static const char *const actions[] = {
        "NONE", "BOOT_APP", "INSTALL", "INSTALL_BLOCKED", "ROLLBACK", "TRIAL", "RESCUE"
    };
    uint32_t index = (uint32_t)decision->action;

    if (decision->has_metadata != 0u) {
        boot_console_write_dec("BOOT META STATE=", (uint32_t)decision->metadata.state);
        boot_console_write_dec("BOOT META TRIAL=", (uint32_t)decision->metadata.trial_attempts);
        boot_console_write_hex32("BOOT META IMGCRC=", decision->metadata.image_crc32);
    } else {
        boot_console_write("BOOT META=none\r\n");
    }

    if (index < (sizeof(actions) / sizeof(actions[0]))) {
        boot_console_write("BOOT ACT=");
        boot_console_write(actions[index]);
        boot_console_write("\r\n");
    }
}

/* 初始化引导资源，根据 OTA 决策安装、回滚或跳转 App。 */
/* Bootloader 启动入口
 * 读取 OTA 元数据并校验 App，按状态选择直接启动、安装或回滚。
 * 跳转完成后由 App 复位入口初始化，业务启动入口位于 CubeMX/Core/Src/main.c。
 */
int main(void)
{
    boot_ota_decision_t decision;
    boot_ota_ext_ops_t ext;
    boot_ota_iflash_ops_t iflash;
    gw_status_t status;
    uint8_t step;

    HAL_Init();
    SystemClock_Config();
    boot_console_init();
    boot_console_write("BOOT START\r\n");
    boot_console_write_hex32("BOOT APP SP=", *(volatile const uint32_t *)OTA_APP_BASE);

    /*
     * NOR 不可用时跳过 OTA 决策；有效 App 仍可启动。
     */
    if (boot_nor_init() != GW_OK) {
        boot_console_write("BOOT NOR ERR\r\n");
        boot_jump_or_rescue();
    }
    {
        const gw_spi_nor_t *nor = boot_nor_device();

        if (nor == NULL) {
            boot_rescue("nor handle missing");
        }
        boot_console_write_hex32("BOOT NOR ID=", nor->jedec_id);
    }

    if (gw_ota_journal_bind(&s_journal, boot_nor_flash_ops()) != GW_OK) {
        boot_console_write("BOOT META BIND ERR\r\n");
        boot_jump_or_rescue();
    }

    ext.context = NULL;
    ext.read_staging = boot_nor_read_staging;
    ext.read_backup = boot_nor_read_backup;

    iflash.context = NULL;
    iflash.erase_app = hal_erase_app;
    iflash.program = hal_program;
    iflash.read_app = hal_read_app;

    if (boot_ota_init(&s_ota, &s_journal, &ext, &iflash) != GW_OK) {
        boot_console_write("BOOT OTA INIT ERR\r\n");
        boot_jump_or_rescue();
    }

    for (step = 0u; step < BOOT_DECISION_STEPS; ++step) {
        status = boot_ota_decide(&s_ota, &decision);
        if (status != GW_OK) {
            boot_rescue("decide failed");
        }
        boot_report_decision(&decision);

        switch (decision.action) {
        case BOOT_OTA_ACT_BOOT_APP:
            boot_jump_or_rescue();
            break;

        case BOOT_OTA_ACT_TRIAL:
            if (boot_ota_note_trial(&s_ota) != GW_OK) {
                boot_rescue("trial commit failed");
            }
            boot_console_write_dec("BOOT TRIAL ATTEMPT=", (uint32_t)s_ota.metadata.trial_attempts);
            boot_jump_or_rescue();
            break;

        case BOOT_OTA_ACT_INSTALL:
            boot_console_write_dec("BOOT INSTALL SIZE=", decision.metadata.image_size);
            if (boot_ota_install(&s_ota) != GW_OK) {
                /*
                 * boot_ota 已落盘失败状态。下一轮决策据此回滚或救援。
                 */
                boot_console_write_dec("BOOT INSTALL FAILED ERR=", (uint32_t)s_ota.last_error);
                break;
            }
            boot_console_write("BOOT INSTALL OK\r\n");
            boot_jump_or_rescue();
            break;

        case BOOT_OTA_ACT_INSTALL_BLOCKED:
            (void)boot_ota_mark_install_blocked(&s_ota, OTA_ERR_NO_RECOVERY);
            boot_console_write("BOOT INSTALL BLOCKED: no recovery image\r\n");
            boot_jump_or_rescue();
            break;

        case BOOT_OTA_ACT_ROLLBACK:
            boot_console_write_dec("BOOT ROLLBACK SIZE=", decision.metadata.backup_size);
            if (boot_ota_rollback(&s_ota) != GW_OK) {
                boot_console_write_dec("BOOT ROLLBACK FAILED ERR=", (uint32_t)s_ota.last_error);
                boot_rescue("rollback failed");
            }
            boot_console_write("BOOT ROLLBACK OK\r\n");
            boot_jump_or_rescue();
            break;

        case BOOT_OTA_ACT_RESCUE:
        default:
            boot_rescue("no bootable image");
            break;
        }
    }

    boot_rescue("decision loop exhausted");
}
