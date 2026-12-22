/**
 ******************************************************************************
 * @file    boot_it.c
 * @brief   Bootloader 异常与节拍入口
 * @details 提供 HAL tick 中断入口及故障停留路径，不运行应用任务调度。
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
#include "stm32f4xx_hal.h"

/* Bootloader 不运行 FreeRTOS；SysTick 供 HAL_Delay 和超时计数。
 * boot_app_jump() 在跳转前关闭 SysTick 并清除 NVIC 中断。
 */

void SysTick_Handler(void)
{
    HAL_IncTick();
}

/* Bootloader 硬故障入口，保留故障现场。 */
void HardFault_Handler(void)
{
    for (;;) {
    }
}

/* 接收引导阶段 HAL 的断言信息。 */
void assert_failed(uint8_t *file, uint32_t line)
{
    (void)file;
    (void)line;
    for (;;) {
    }
}
