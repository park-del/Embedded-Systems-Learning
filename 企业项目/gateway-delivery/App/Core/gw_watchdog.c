/**
 ******************************************************************************
 * @file    gw_watchdog.c
 * @brief   独立看门狗与复位原因记录
 * @details 保存复位标志，配置和刷新 IWDG，并提供试运行保护与诊断查询。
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
#include "gw_watchdog.h"
#include "ota_layout.h"

#include "stm32f4xx_hal.h"

/* STM32F407 IWDG 密钥寄存器命令值。 */
#define GW_IWDG_KEY_RELOAD 0xAAAAu
#define GW_IWDG_KEY_ENABLE 0xCCCCu
#define GW_IWDG_KEY_WRITE_ACCESS 0x5555u

#define GW_IWDG_LSI_HZ 32000u
#define GW_IWDG_PRESCALER_DIV 64u
#define GW_IWDG_PR_VALUE 4u
#define GW_IWDG_MAX_RELOAD 4095u
#define GW_IWDG_MIN_TIMEOUT_MS 1u
#define GW_IWDG_MAX_TIMEOUT_MS ((GW_IWDG_MAX_RELOAD * GW_IWDG_PRESCALER_DIV * 1000u) / GW_IWDG_LSI_HZ)
#define GW_IWDG_REGISTER_UPDATE_TIMEOUT_MS 100u

static volatile uint8_t s_watchdog_started;
static volatile uint32_t s_watchdog_timeout_ms;
static volatile uint32_t s_watchdog_kick_count;
static volatile uint32_t s_watchdog_last_kick_ms;
static volatile uint32_t s_watchdog_reset_reason;
static uint8_t s_boot_trial_guard_active;

/* 采集 RCC 复位标志后清除硬件标志，保留本次启动原因。 */
void gw_watchdog_capture_reset_flags(void)
{
    uint32_t reason = GW_WATCHDOG_RESET_NONE;

    /* Bootloader 在试运行跳转前配置此组 IWDG 参数；App 启动时据此识别试运行保护。 */
    s_boot_trial_guard_active =
        ((IWDG->PR == OTA_TRIAL_IWDG_PRESCALER) &&
         (IWDG->RLR == OTA_TRIAL_IWDG_RELOAD)) ? 1u : 0u;

    if (__HAL_RCC_GET_FLAG(RCC_FLAG_IWDGRST) != RESET) {
        reason |= GW_WATCHDOG_RESET_IWDG;
    }
    if (__HAL_RCC_GET_FLAG(RCC_FLAG_WWDGRST) != RESET) {
        reason |= GW_WATCHDOG_RESET_WWDG;
    }
    if (__HAL_RCC_GET_FLAG(RCC_FLAG_SFTRST) != RESET) {
        reason |= GW_WATCHDOG_RESET_SOFTWARE;
    }
    if (__HAL_RCC_GET_FLAG(RCC_FLAG_PINRST) != RESET) {
        reason |= GW_WATCHDOG_RESET_PIN;
    }
    if (__HAL_RCC_GET_FLAG(RCC_FLAG_PORRST) != RESET) {
        reason |= GW_WATCHDOG_RESET_POWER;
    }
    if (__HAL_RCC_GET_FLAG(RCC_FLAG_LPWRRST) != RESET) {
        reason |= GW_WATCHDOG_RESET_LOW_POWER;
    }

    s_watchdog_reset_reason = reason;
    __HAL_RCC_CLEAR_RESET_FLAGS();
}

/* 按配置启动独立看门狗并记录超时信息。 */
gw_status_t gw_watchdog_start(uint32_t timeout_ms)
{
    uint32_t reload;
    uint32_t start_tick;

    if ((timeout_ms < GW_IWDG_MIN_TIMEOUT_MS) || (timeout_ms > GW_IWDG_MAX_TIMEOUT_MS)) {
        return GW_ERR_INVALID_ARG;
    }

    if (s_watchdog_started != 0u) {
        gw_watchdog_kick();
        return GW_OK;
    }

    /*
     * Keil/J-Link/ST-Link 单步调试时 CPU 会暂停；冻结 IWDG 可避免调试暂停被误判为
     * 系统卡死。该设置只影响调试 halt 状态，正常脱机运行时 IWDG 仍持续计数。
     */
    __HAL_DBGMCU_FREEZE_IWDG();

    /*
     * IWDG timeout = reload * prescaler / LSI.
     * LSI 典型值为 32 kHz，实际芯片有容差；IWDG 用于运行期失控保护，
     * 不用于精确定时。
     */
    reload = ((timeout_ms * GW_IWDG_LSI_HZ) + (GW_IWDG_PRESCALER_DIV * 1000u - 1u)) /
             (GW_IWDG_PRESCALER_DIV * 1000u);
    if (reload == 0u) {
        reload = 1u;
    }
    if (reload > GW_IWDG_MAX_RELOAD) {
        reload = GW_IWDG_MAX_RELOAD;
    }

    /*
     * RM0090 要求先启动 IWDG/LSI，再等待 PVU、RVU 更新完成。
     * 若先等待状态位，LSI 可能尚未运行，现场会反复报 GW_ERR_TIMEOUT (-2)。
     */
    IWDG->KR = GW_IWDG_KEY_ENABLE;
    IWDG->KR = GW_IWDG_KEY_WRITE_ACCESS;
    IWDG->PR = GW_IWDG_PR_VALUE;
    IWDG->RLR = reload;

    start_tick = HAL_GetTick();
    while ((IWDG->SR & (IWDG_SR_PVU | IWDG_SR_RVU)) != 0u) {
        if ((uint32_t)(HAL_GetTick() - start_tick) > GW_IWDG_REGISTER_UPDATE_TIMEOUT_MS) {
            return GW_ERR_TIMEOUT;
        }
    }

    IWDG->KR = GW_IWDG_KEY_RELOAD;

    s_watchdog_timeout_ms = timeout_ms;
    s_watchdog_started = 1u;
    gw_watchdog_kick();

    return GW_OK;
}

/* 刷新看门狗并累计喂狗诊断数据。 */
void gw_watchdog_kick(void)
{
    if (s_watchdog_started != 0u) {
        IWDG->KR = GW_IWDG_KEY_RELOAD;
        ++s_watchdog_kick_count;
        s_watchdog_last_kick_ms = HAL_GetTick();
    }
}

/* 查询独立看门狗是否已由当前模块启动。 */
uint8_t gw_watchdog_is_started(void)
{
    return s_watchdog_started;
}

/* 查询 Bootloader 试运行保护是否已接管看门狗。 */
uint8_t gw_watchdog_boot_trial_guard_active(void)
{
    return s_boot_trial_guard_active;
}

/* 返回看门狗记录的超时值，单位 ms。 */
uint32_t gw_watchdog_get_timeout_ms(void)
{
    return s_watchdog_timeout_ms;
}

/* 返回当前启动周期的累计喂狗次数。 */
uint32_t gw_watchdog_get_kick_count(void)
{
    return s_watchdog_kick_count;
}

/* 返回最近一次喂狗的系统时刻，单位 ms。 */
uint32_t gw_watchdog_get_last_kick_ms(void)
{
    return s_watchdog_last_kick_ms;
}

/* 返回启动时保存的复位原因位图。 */
uint32_t gw_watchdog_get_reset_reason(void)
{
    return s_watchdog_reset_reason;
}
