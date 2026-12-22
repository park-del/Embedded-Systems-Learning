/**
 ******************************************************************************
 * @file    gw_stack_monitor.h
 * @brief   任务栈余量分级接口
 * @details 声明类型、参数及调用接口。按剩余栈 word 数确定告警级别，供运行监督记录低栈状态。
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
#ifndef GW_STACK_MONITOR_H
#define GW_STACK_MONITOR_H

#include <stdint.h>

#define GW_STACK_WARNING_WORDS 128u
#define GW_STACK_CRITICAL_WORDS 64u

/* 栈高水位在一次启动内只会下降；仅在严重程度上升时报告。 */
static inline uint8_t gw_stack_severity(uint32_t remaining_words)
{
    if (remaining_words <= GW_STACK_CRITICAL_WORDS) return 3u;
    if (remaining_words <= GW_STACK_WARNING_WORDS) return 2u;
    return 0u;
}

#endif
