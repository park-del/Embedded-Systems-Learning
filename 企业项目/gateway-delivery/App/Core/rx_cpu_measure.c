/**
 ******************************************************************************
 * @file    rx_cpu_measure.c
 * @brief   接收等待 CPU 实验测量
 * @details 按任务切换累计 DWT 周期，低频输出总量、Idle 和 Network 快照。
 *          使用约束与原有说明：
 *          Experimental DWT accounting. Task cycles include interrupt time attributed to that task.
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

#include "FreeRTOS.h"
#include "task.h"
#include "stm32f4xx_hal.h"
#include "gw_config.h"
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#define RX_CPU_SLOTS 12u
typedef struct { void *task; uint64_t cycles; uint8_t role; } rx_slot_t;
static rx_slot_t slots[RX_CPU_SLOTS];
static int current = -1;
static uint8_t enabled;
static uint32_t last_cycle, entries, overflow, last_report;
/* 记录任务切出时的 RX CPU 测量数据。 */
void gw_rx_cpu_out(void)
{
    uint32_t now;
    if (enabled == 0u) return;
    now = DWT->CYCCNT;
    if (current >= 0) slots[current].cycles += (uint32_t)(now - last_cycle);
    current = -1;
}
/* 记录任务切入时的 RX CPU 测量数据。 */
void gw_rx_cpu_in(void *task, const char *name)
{
    uint32_t i;
    if (enabled == 0u) return;
    for (i=0u; i<RX_CPU_SLOTS; ++i) {
        if (slots[i].task == task || slots[i].task == NULL) break;
    }
    ++entries;
    if (i == RX_CPU_SLOTS) { ++overflow; current=-1; return; }
    if (slots[i].task == NULL) {
        slots[i].task=task;
        slots[i].role=(uint8_t)(strcmp(name,"IDLE")==0 ? 1u : (strcmp(name,"Network")==0 ? 2u : 0u));
    }
    current=(int)i;
    last_cycle=DWT->CYCCNT;
}
/* 汇总输出 RX CPU 对照测量数据。 */
void gw_rx_cpu_report(void (*write_line)(const char *))
{
    uint32_t now=HAL_GetTick(), i, count=0u, n, ovf;
    uint64_t total=0u,idle=0u,network=0u;
    char line[160];
    if (enabled == 0u) {
        if (now < 10000u) return;
        taskENTER_CRITICAL();
        enabled=1u;
        gw_rx_cpu_in(xTaskGetCurrentTaskHandle(),pcTaskGetName(NULL));
        last_report=now;
        taskEXIT_CRITICAL();
        (void)snprintf(line,sizeof(line),"RX WAIT mode=%u W=%u baud=%lu version=%s",
            (unsigned)GW_ESP_RX_BLOCKING_WAIT,(unsigned)GW_AUDIO_UPLOAD_WINDOW,
            (unsigned long)GW_ESP_TARGET_BAUD,APP_FW_VERSION);
        write_line(line);
        return;
    }
    if ((uint32_t)(now-last_report)<10000u) return;
    taskENTER_CRITICAL();
    now=HAL_GetTick();
    if (current>=0) {
        uint32_t cy=DWT->CYCCNT;
        slots[current].cycles+=(uint32_t)(cy-last_cycle);
        last_cycle=cy;
    }
    for (i=0u; i<RX_CPU_SLOTS; ++i) {
        if (slots[i].task == NULL) continue;
        ++count;total+=slots[i].cycles;
        if (slots[i].role==1u) idle+=slots[i].cycles;
        if (slots[i].role==2u) network+=slots[i].cycles;
    }
    n=entries;ovf=overflow;
    taskEXIT_CRITICAL();
    last_report=now;
    (void)snprintf(line,sizeof(line),"RX CPU ms=%lu total=%llu idle=%llu net=%llu switches=%lu slots=%lu ovf=%lu",
        (unsigned long)now,(unsigned long long)total,(unsigned long long)idle,
        (unsigned long long)network,(unsigned long)n,(unsigned long)count,(unsigned long)ovf);
    write_line(line);
}
