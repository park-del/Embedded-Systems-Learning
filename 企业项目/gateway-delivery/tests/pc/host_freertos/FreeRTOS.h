/**
 ******************************************************************************
 * @file    FreeRTOS.h
 * @brief   任务通知主机测试替身接口
 * @details 声明类型、参数及调用接口。声明调度状态、tick 类型与临界区替身，供接收等待单元测试编译。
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
#ifndef HOST_FREERTOS_RX_WAIT_H
#define HOST_FREERTOS_RX_WAIT_H

#include <stdint.h>

typedef int BaseType_t;
typedef uint32_t TickType_t;
typedef void *TaskHandle_t;

#define pdTRUE 1
#define pdFALSE 0
#define pdMS_TO_TICKS(ms) ((TickType_t)(ms))
#define taskSCHEDULER_NOT_STARTED 0
#define taskSCHEDULER_RUNNING 1
#define taskSCHEDULER_SUSPENDED 2

void rx_test_enter_critical(void);
void rx_test_exit_critical(void);
void rx_test_yield(BaseType_t woken);
#define taskENTER_CRITICAL() rx_test_enter_critical()
#define taskEXIT_CRITICAL() rx_test_exit_critical()
#define portYIELD_FROM_ISR(woken) rx_test_yield(woken)

#endif
