/**
 ******************************************************************************
 * @file    gw_runtime_stats.h
 * @brief   DWT 运行时间与 CPU 显示统计接口
 * @details 声明类型、参数及调用接口。提供周期计数基准，读取 FreeRTOS 任务快照并按 Idle 份额计算显示值。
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
#ifndef GW_RUNTIME_STATS_H
#define GW_RUNTIME_STATS_H

/* FreeRTOS run time stats 使用 Cortex-M4 DWT 周期计数器。
 * CPU 占用率由空闲任务运行时间估算，供现场观察。
 */

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 初始化 FreeRTOS 运行时间统计使用的计数源。 */
void gw_runtime_stats_timer_init(void);
/* 返回调度统计使用的运行计数。 */
uint32_t gw_runtime_stats_get_counter(void);
/* 读取根据运行统计计算的 CPU 占用率。 */
uint8_t gw_runtime_stats_get_cpu_load_percent(void);

#ifdef __cplusplus
}
#endif

#endif
