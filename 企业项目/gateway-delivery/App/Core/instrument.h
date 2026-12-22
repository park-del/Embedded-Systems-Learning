/**
 ******************************************************************************
 * @file    instrument.h
 * @brief   任务创建与运行周期实验记录接口
 * @details 声明类型、参数及调用接口。记录任务创建信息，按实验开关累计切换周期并经指定输出函数报告。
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
#ifndef GW_TASK_ALLOC_INSTRUMENT_H
#define GW_TASK_ALLOC_INSTRUMENT_H
#include <stdint.h>
#ifndef GW_ALLOC_DYNAMIC
#define GW_ALLOC_DYNAMIC 0
#endif
#ifndef GW_ALLOC_STATS
#define GW_ALLOC_STATS 0
#endif
/* 记录任务切入时的测量状态。 */
void ab_switch_in(void *task, const char *name);
/* 记录任务切出时的运行周期统计。 */
void ab_switch_out(void);
/* 标记任务创建测量开始。 */
void ab_create_begin(const char *name, uint32_t words, uint32_t priority);
/* 记录任务创建测量结束。 */
void ab_create_end(void *handle, int result);
/* 标记业务任务就绪时刻。 */
void ab_ready(void);
/* 输出静态与动态任务创建对照所需的测量值。 */
void ab_report(void (*write_line)(const char *), void **handles);
#endif
