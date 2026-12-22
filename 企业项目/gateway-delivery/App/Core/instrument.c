/**
 ******************************************************************************
 * @file    instrument.c
 * @brief   任务创建与运行周期实验记录
 * @details 记录任务创建信息，按实验开关累计切换周期并经指定输出函数报告。
 *          使用约束与原有说明：
 *          独立实验计数；任务周期含抢占它的 ISR，输出由 UiMonitor 排队。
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

#include "instrument.h"
#include "FreeRTOS.h"
#include "task.h"
#include "stm32f4xx_hal.h"
#include "gw_config.h"
#include "gw_inmp441.h"
#include <stdio.h>
#include <string.h>
#define SLOTS 12u
typedef struct {
    void *handle;
    const char *name;
    uint32_t enter, exit, words, priority, free_bytes, low_bytes;
    int result;
} create_t;
static create_t creates[8];
static uint32_t create_count, ready_ms, ready_cycle;
static char line[158];
/* 标记任务创建测量开始。 */
void ab_create_begin(const char *name, uint32_t words, uint32_t priority)
{
    create_t *s = &creates[create_count];
    s->name = name; s->words = words; s->priority = priority;
    s->enter = DWT->CYCCNT;
}
/* 记录任务创建测量结束。 */
void ab_create_end(void *handle, int result)
{
    uint32_t end = DWT->CYCCNT;
    create_t *s = &creates[create_count++];
    s->exit = end; s->handle = handle; s->result = result;
    s->free_bytes = xPortGetFreeHeapSize();
    s->low_bytes = xPortGetMinimumEverFreeHeapSize();
}
/* 标记业务任务就绪时刻。 */
void ab_ready(void) { ready_ms = HAL_GetTick(); ready_cycle = DWT->CYCCNT; }

#if GW_ALLOC_STATS
typedef struct {
    void *task;
    char name[16];
    uint64_t cycles;
    uint32_t entries, maximum;
} slot_t;
typedef struct {
    slot_t slots[SLOTS];
    uint64_t hook_cycles;
    uint32_t hook_calls, hook_max, entries, overflow, epoch_ms;
} snapshot_t;
static snapshot_t live, snapshot;
static int current = -1;
static uint8_t enabled;
static uint32_t last, slice;
/* 结算调度钩子的周期采样。 */
static void hook_end(uint32_t begin)
{
    uint32_t n = DWT->CYCCNT - begin;
    live.hook_cycles += n; live.hook_calls++;
    if (n > live.hook_max) live.hook_max = n;
}
/* 记录任务切出时的运行周期统计。 */
void ab_switch_out(void)
{
    uint32_t now = DWT->CYCCNT, n;
    if (!enabled) return;
    if (current >= 0) {
        live.slots[current].cycles += (uint32_t)(now - last);
        n = now - slice;
        if (n > live.slots[current].maximum) live.slots[current].maximum = n;
    }
    current = -1;
    hook_end(now);
}
/* 记录任务切入时的测量状态。 */
void ab_switch_in(void *task, const char *name)
{
    uint32_t now = DWT->CYCCNT, i, j;
    if (!enabled) return;
    for (i = 0; i < SLOTS; ++i)
        if (live.slots[i].task == task || !live.slots[i].task) break;
    live.entries++;
    if (i == SLOTS) { live.overflow++; hook_end(now); return; }
    if (!live.slots[i].task) {
        live.slots[i].task = task;
        for (j = 0; j < 15u && name[j]; ++j) live.slots[i].name[j] = name[j];
        live.slots[i].name[j] = 0;
    }
    current = (int)i; live.slots[i].entries++; last = slice = now;
    hook_end(now);
}
/* 提取一份任务运行统计快照，供格式化输出。 */
static void take_snapshot(void)
{
    uint32_t now, i;
    taskENTER_CRITICAL();
    now = DWT->CYCCNT;
    if (current >= 0) {
        uint32_t n = now - slice;
        live.slots[current].cycles += (uint32_t)(now - last);
        last = now;
        if (n > live.slots[current].maximum) live.slots[current].maximum = n;
    }
    snapshot = live;
    for (i = 0; i < SLOTS; ++i) live.slots[i].maximum = 0u;
    taskEXIT_CRITICAL();
}
#else
/* 记录任务切入时的测量状态。 */
void ab_switch_in(void *task, const char *name) { (void)task; (void)name; }
/* 记录任务切出时的运行周期统计。 */
void ab_switch_out(void) {}
#endif

/* 输出静态与动态任务创建对照所需的测量值。 */
void ab_report(void (*write_line)(const char *), void **handles)
{
    static uint32_t boot_line, creation_line, last_ms, part = 100u, stamp;
    static const uint16_t sizes[8] = {1024,512,1024,768,1024,1024,768,1024};
    static const char *const names[8] = {"Audio","Supervisor","Sensor","EventRecorder","Process","Network","Storage","UiMonitor"};
    uint32_t now = HAL_GetTick();
    if (!boot_line) {
        (void)snprintf(line, sizeof(line), "AB CONFIG variant=%s stats=%u ver=%s hclk=%lu tick=%u W=%u packets=400 heap=%u",
            GW_ALLOC_DYNAMIC ? "DYNAMIC8" : "STATIC8", GW_ALLOC_STATS, GW_FIRMWARE_VERSION,
            (unsigned long)SystemCoreClock, (unsigned)configTICK_RATE_HZ,
            GW_AUDIO_UPLOAD_WINDOW, (unsigned)configTOTAL_HEAP_SIZE);
        write_line(line); boot_line = 1u; return;
    }
    if (boot_line == 1u) {
        (void)snprintf(line, sizeof(line), "AB READY ms=%lu cycle=%lu count=%lu stackB=%u tcbB=%u baud=%lu pcmB=320000",
            (unsigned long)ready_ms, (unsigned long)ready_cycle, (unsigned long)create_count,
            (unsigned)sizeof(StackType_t), (unsigned)sizeof(StaticTask_t), (unsigned long)GW_ESP_TARGET_BAUD);
        write_line(line); boot_line = 2u; return;
    }
    if (creation_line < create_count) {
        create_t *s = &creates[creation_line];
        (void)snprintf(line, sizeof(line), "AB CREATE i=%lu task=%s words=%lu prio=%lu enter=%lu exit=%lu rc=%d free=%lu low=%lu",
            (unsigned long)creation_line++, s->name, (unsigned long)s->words,
            (unsigned long)s->priority, (unsigned long)s->enter, (unsigned long)s->exit,
            s->result, (unsigned long)s->free_bytes, (unsigned long)s->low_bytes);
        write_line(line); return;
    }
#if GW_ALLOC_STATS
    /* DHT11 首次初始化会清零 DWT；稳态计数从 10 s 后独立开始。 */
    if (!enabled && now >= 10000u) {
        taskENTER_CRITICAL();
        memset(&live, 0, sizeof(live)); current = -1;
        live.epoch_ms = now; enabled = 1u;
        taskEXIT_CRITICAL();
        write_line("AB TRACE epoch=enabled_after_10s includes_ISR=1");
    }
#endif
    if ((uint32_t)(now - last_ms) >= 10000u) {
        last_ms = stamp = now; part = 0u;
        boot_line = creation_line = 0u;
#if GW_ALLOC_STATS
        take_snapshot();
#endif
        return;
    }
    if (part < 8u) {
        uint32_t i = part++, w = uxTaskGetStackHighWaterMark((TaskHandle_t)handles[i]);
        (void)snprintf(line, sizeof(line), "AB STACK ms=%lu task=%s words=%lu bytes=%lu size=%u",
            (unsigned long)stamp, names[i], (unsigned long)w, (unsigned long)(w * sizeof(StackType_t)), sizes[i]);
        write_line(line); return;
    }
    if (part == 8u) {
        static TaskStatus_t native[12];
        uint32_t native_total = 0u, native_idle = 0u, i;
        UBaseType_t native_count;
        GatewayHeapDiagnostics_t d;
        vPortGetGatewayHeapDiagnostics(&d);
        (void)snprintf(line, sizeof(line), "AB HEAP ms=%lu free=%lu low=%lu alloc=%lu frees=%lu fail=%lu runtime=%lu",
            (unsigned long)stamp, (unsigned long)d.xFreeBytes, (unsigned long)d.xMinimumFreeBytes,
            (unsigned long)d.xAllocations, (unsigned long)d.xFrees,
            (unsigned long)d.xFailures, (unsigned long)d.xRuntimeAttempts);
        write_line(line);
        native_count = uxTaskGetSystemState(native, 12u, &native_total);
        for (i = 0u; i < native_count; ++i)
            if (strcmp(native[i].pcTaskName, "IDLE") == 0) native_idle = native[i].ulRunTimeCounter;
        (void)snprintf(line, sizeof(line), "AB NATIVE ms=%lu total=%lu idle=%lu tasks=%u",
            (unsigned long)stamp, (unsigned long)native_total, (unsigned long)native_idle, (unsigned)native_count);
        write_line(line); part++; return;
    }
#if GW_ALLOC_STATS
    if (part == 9u) {
        (void)snprintf(line, sizeof(line), "AB HOOK ms=%lu epoch=%lu entries=%lu calls=%lu cycles=%llu max=%lu overflow=%lu",
            (unsigned long)stamp, (unsigned long)snapshot.epoch_ms, (unsigned long)snapshot.entries,
            (unsigned long)snapshot.hook_calls, (unsigned long long)snapshot.hook_cycles,
            (unsigned long)snapshot.hook_max, (unsigned long)snapshot.overflow);
        write_line(line); part++; return;
    }
    if (part >= 10u && part < 10u + SLOTS) {
        slot_t *s = &snapshot.slots[part++ - 10u];
        if (s->task) {
            (void)snprintf(line, sizeof(line), "AB TASK ms=%lu task=%s cyc=%llu in=%lu max=%lu",
                (unsigned long)stamp, s->name, (unsigned long long)s->cycles,
                (unsigned long)s->entries, (unsigned long)s->maximum);
            write_line(line);
        }
        return;
    }
#if GW_HEAP_AUDIO_TRACE
    if (part == 10u + SLOTS) {
        static gw_inmp441_rt_trace_t t;
        gw_inmp441_get_rt_trace(&t);
        (void)snprintf(line, sizeof(line), "AB AUDIO ms=%lu n=%lu gaps=%lu miss=%lu wake=%lu proc=%lu turn=%lu irqmax=%lu",
            (unsigned long)stamp, (unsigned long)t.matched, (unsigned long)t.sequence_gaps,
            (unsigned long)t.deadline_misses, (unsigned long)t.wake_max_cycles,
            (unsigned long)t.process_max_cycles, (unsigned long)t.turnaround_max_cycles,
            (unsigned long)t.inter_callback_max_cycles);
        write_line(line);
        (void)snprintf(line, sizeof(line), "AB ASUM ms=%lu wake=%llu proc=%llu turn=%llu",
            (unsigned long)stamp, (unsigned long long)t.wake_sum_cycles,
            (unsigned long long)t.process_sum_cycles, (unsigned long long)t.turnaround_sum_cycles);
        write_line(line); part++; return;
    }
    if (part > 10u + SLOTS && part <= 13u + SLOTS) {
        static gw_inmp441_rt_trace_t t;
        uint32_t i = part++ - (11u + SLOTS), j, used;
        gw_inmp441_get_rt_trace(&t);
        used = (uint32_t)snprintf(line, sizeof(line), "AB HIST ms=%lu kind=%lu", (unsigned long)stamp, (unsigned long)i);
        for (j = 0; j < 16u && used < sizeof(line) - 12u; ++j)
            used += (uint32_t)snprintf(line + used, sizeof(line) - used, ",%lu", (unsigned long)(i == 0u ? t.wake_histogram[j] : i == 1u ? t.process_histogram[j] : t.turnaround_histogram[j]));
        write_line(line); return;
    }
#endif
#endif
    (void)handles;
}
