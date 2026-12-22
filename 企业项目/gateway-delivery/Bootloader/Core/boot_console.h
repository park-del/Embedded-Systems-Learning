/**
 ******************************************************************************
 * @file    boot_console.h
 * @brief   Bootloader 调试串口接口
 * @details 声明类型、参数及调用接口。初始化启动日志端口，输出文本和十六进制、十进制数值。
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
#ifndef BOOT_CONSOLE_H
#define BOOT_CONSOLE_H

/* Bootloader 独占 USART1 PB6/PB7，阻塞输出短日志。
 * 不使用中断或 DMA；跳转 App 前无待发送数据。
 */

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 配置引导阶段日志使用的串口。 */
void boot_console_init(void);
/* 通过引导串口输出字符串。 */
void boot_console_write(const char *text);
/* 以十六进制输出一个 32 位引导诊断值。 */
void boot_console_write_hex32(const char *prefix, uint32_t value);
/** 以十进制输出状态码或 B 数。 */
void boot_console_write_dec(const char *prefix, uint32_t value);

#ifdef __cplusplus
}
#endif

#endif
