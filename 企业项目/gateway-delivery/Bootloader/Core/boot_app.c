/**
 ******************************************************************************
 * @file    boot_app.c
 * @brief   Application 校验与跳转
 * @details 检查入口向量，关闭启动阶段资源并切换到 Application 的执行上下文。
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

#include "ota_layout.h"
#include "stm32f4xx_hal.h"

/* App 向量校验及 Bootloader 跳转。
 * boot_vector.c 校验 MSP 在 SRAM/CCMRAM、Reset_Handler 在 App Flash 且 Thumb 位为 1。
 * 跳转前清除 SysTick/NVIC 状态，再切换 VTOR、MSP。
 */

boot_status_t boot_app_validate_vector(uint32_t app_base, uint32_t app_size)
{
    uint32_t initial_sp = *(volatile const uint32_t *)app_base;
    uint32_t reset_vector = *(volatile const uint32_t *)(app_base + 4u);

    return boot_vector_check(app_base, app_size, initial_sp, reset_vector);
}

/* 检查 App 入口后切换向量表和栈指针，将控制权交给 App。 */
void boot_app_jump(uint32_t app_base)
{
    typedef void (*boot_entry_t)(void);
    uint32_t app_sp = *(volatile const uint32_t *)app_base;
    uint32_t app_reset = *(volatile const uint32_t *)(app_base + 4u);
    boot_entry_t entry = (boot_entry_t)app_reset;

    __disable_irq();
    SysTick->CTRL = 0u;
    SysTick->LOAD = 0u;
    SysTick->VAL = 0u;

    for (uint32_t i = 0u; i < 8u; ++i) {
        NVIC->ICER[i] = 0xFFFFFFFFUL;
        NVIC->ICPR[i] = 0xFFFFFFFFUL;
    }

    HAL_RCC_DeInit();
    HAL_DeInit();

    /*
     * SysTick/PendSV 属于 Cortex-M 系统异常，不在 NVIC 的 ICER/ICPR 位图中。
     * 必须放在全部 HAL 反初始化之后清理；HAL 的时钟收尾仍可能推进 SysTick，
     * 过早清除会在跳转前再次挂起系统异常。
     */
    SysTick->CTRL = 0u;
    SysTick->LOAD = 0u;
    SysTick->VAL = 0u;
    SCB->ICSR = SCB_ICSR_PENDSTCLR_Msk | SCB_ICSR_PENDSVCLR_Msk;
    __DSB();
    __ISB();

    SCB->VTOR = app_base;
    __set_MSP(app_sp);
    __DSB();
    __ISB();

    /*
     * Bootloader 为清理现场会全局关中断。PRIMASK 状态会跨 App 跳转保留；
     * 进入 App Reset_Handler 前须恢复中断，否则 FreeRTOS 的
     * SVC/PendSV/SysTick 无法调度。
     */
    __enable_irq();
    entry();

    for (;;) {
    }
}
