/**
 ******************************************************************************
 * @file    task.h
 * @brief   任务 API 主机测试替身接口
 * @details 声明类型、参数及调用接口。声明任务身份、通知和调度接口，由测试夹具提供可控行为。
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
#ifndef HOST_FREERTOS_RX_WAIT_TASK_H
#define HOST_FREERTOS_RX_WAIT_TASK_H

#include "FreeRTOS.h"

BaseType_t xTaskGetSchedulerState(void);
TaskHandle_t xTaskGetCurrentTaskHandle(void);
uint32_t ulTaskNotifyTake(BaseType_t clear, TickType_t ticks);
void vTaskNotifyGiveFromISR(TaskHandle_t task, BaseType_t *woken);

#endif
