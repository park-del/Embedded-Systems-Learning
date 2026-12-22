/**
 ******************************************************************************
 * @file    boot_app.h
 * @brief   Application 校验与跳转接口
 * @details 声明类型、参数及调用接口。检查入口向量，关闭启动阶段资源并切换到 Application 的执行上下文。
 *          使用约束与原有说明：
 *          Bootloader 侧 App 向量表校验与跳转接口。
 *          判定规则位于 `boot_vector.c`；硬件相关的向量读取与跳转由本模块处理。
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
#ifndef BOOT_APP_H
#define BOOT_APP_H



#include "boot_vector.h"

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** 从 App 区读取初始 MSP 和复位向量，按 boot_vector_check 的规则校验。 */
boot_status_t boot_app_validate_vector(uint32_t app_base, uint32_t app_size);
/* 检查 App 入口后切换向量表和栈指针，将控制权交给 App。 */
void boot_app_jump(uint32_t app_base);

#ifdef __cplusplus
}
#endif

#endif
