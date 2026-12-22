/**
 ******************************************************************************
 * @file    gw_watchdog.h
 * @brief   独立看门狗与复位原因记录接口
 * @details 声明类型、参数及调用接口。保存复位标志，配置和刷新 IWDG，并提供试运行保护与诊断查询。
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
#ifndef GW_WATCHDOG_H
#define GW_WATCHDOG_H

/* STM32F407 IWDG 由 LSI 驱动，启动后只能通过系统复位停止。
 * 通过 CMSIS 寄存器配置，不依赖 HAL_IWDG 模块。
 */

#include "gw_error.h"
#include "stm32f4xx.h"

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum
{
    GW_WATCHDOG_RESET_NONE = 0u,
    GW_WATCHDOG_RESET_IWDG = 1u,
    GW_WATCHDOG_RESET_WWDG = 2u,
    GW_WATCHDOG_RESET_SOFTWARE = 4u,
    GW_WATCHDOG_RESET_PIN = 8u,
    GW_WATCHDOG_RESET_POWER = 16u,
    GW_WATCHDOG_RESET_LOW_POWER = 32u
} gw_watchdog_reset_reason_t;

/**
 * @brief 捕获并清除 RCC 复位原因标志。
 *
 * 启动早期调用一次；清除 RCC 标志后，诊断读取缓存值。
 */
void gw_watchdog_capture_reset_flags(void);

/** @brief 启动 IWDG；启动后只能通过 DBGMCU 冻结或系统复位停止。
 * @param timeout_ms 期望超时，约 1~32760 ms。
 * @return GW_OK；参数非法或寄存器更新超时返回错误。
 */
gw_status_t gw_watchdog_start(uint32_t timeout_ms);

/**
 * @brief 刷新独立看门狗计数器。
 *
 * 只应在系统关键任务确认仍健康时调用，避免无条件喂狗掩盖死锁。
 */
void gw_watchdog_kick(void);

/* 查询独立看门狗是否已由当前模块启动。 */
uint8_t gw_watchdog_is_started(void);
/* 时钟和 RTOS 初始化前缓存试运行保护状态；不能等待普通启动宽限期。 */
uint8_t gw_watchdog_boot_trial_guard_active(void);
/* 返回看门狗记录的超时值，单位 ms。 */
uint32_t gw_watchdog_get_timeout_ms(void);
/* 返回当前启动周期的累计喂狗次数。 */
uint32_t gw_watchdog_get_kick_count(void);
/* 返回最近一次喂狗的系统时刻，单位 ms。 */
uint32_t gw_watchdog_get_last_kick_ms(void);
/* 返回启动时保存的复位原因位图。 */
uint32_t gw_watchdog_get_reset_reason(void);

#ifdef __cplusplus
}
#endif

#endif
