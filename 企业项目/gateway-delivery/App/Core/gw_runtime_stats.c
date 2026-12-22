/**
 ******************************************************************************
 * @file    gw_runtime_stats.c
 * @brief   DWT 运行时间与 CPU 显示统计
 * @details 提供周期计数基准，读取 FreeRTOS 任务快照并按 Idle 份额计算显示值。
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
#include "gw_runtime_stats.h"

#include "FreeRTOS.h"
#include "task.h"
#include "stm32f4xx_hal.h"

#define GW_RUNTIME_STATS_MAX_TASKS 12u

/* 初始化 FreeRTOS 运行时间统计使用的计数源。 */
void gw_runtime_stats_timer_init(void)
{
    /* FreeRTOS 运行时间统计以 DWT 周期计数器为时间基准。 */
    if ((CoreDebug->DEMCR & CoreDebug_DEMCR_TRCENA_Msk) == 0u) {
        CoreDebug->DEMCR |= CoreDebug_DEMCR_TRCENA_Msk;
    }
    DWT->CYCCNT = 0u;
    DWT->CTRL |= DWT_CTRL_CYCCNTENA_Msk;
}

/* 返回调度统计使用的运行计数。 */
uint32_t gw_runtime_stats_get_counter(void)
{
    uint32_t divisor = SystemCoreClock / 10000u;

    if (divisor == 0u) {
        divisor = 1u;
    }

    return DWT->CYCCNT / divisor;
}

/* 读取根据运行统计计算的 CPU 占用率。 */
uint8_t gw_runtime_stats_get_cpu_load_percent(void)
{
    TaskStatus_t tasks[GW_RUNTIME_STATS_MAX_TASKS];
    UBaseType_t task_count;
    uint32_t total_runtime = 0u;
    uint32_t idle_runtime = 0u;

    task_count = uxTaskGetSystemState(tasks, GW_RUNTIME_STATS_MAX_TASKS, &total_runtime);
    if ((task_count == 0u) || (total_runtime == 0u)) {
        return 0u;
    }

    /* CPU 占用率由 IDLE 任务份额推算，任务快照超出数组时不报告伪值。 */
    for (UBaseType_t i = 0u; i < task_count; ++i) {
        if ((tasks[i].pcTaskName != 0) && (tasks[i].pcTaskName[0] == 'I') &&
            (tasks[i].pcTaskName[1] == 'D') && (tasks[i].pcTaskName[2] == 'L') &&
            (tasks[i].pcTaskName[3] == 'E')) {
            idle_runtime = tasks[i].ulRunTimeCounter;
            break;
        }
    }

    if (idle_runtime >= total_runtime) {
        return 0u;
    }

    return (uint8_t)(100u - ((idle_runtime * 100u) / total_runtime));
}
