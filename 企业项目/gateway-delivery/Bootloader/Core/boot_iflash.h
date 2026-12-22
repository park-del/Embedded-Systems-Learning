/**
 ******************************************************************************
 * @file    boot_iflash.h
 * @brief   Bootloader 片内 Flash 访问接口
 * @details 声明类型、参数及调用接口。检查 App 地址范围，执行擦除、编程和读回操作。
 *          使用约束与原有说明：
 *          Bootloader 内部 Flash 擦写接口。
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
#ifndef BOOT_IFLASH_H
#define BOOT_IFLASH_H



#include "boot_app.h"
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 擦除覆盖目标 App 镜像的片内 Flash 扇区。 */
boot_status_t boot_iflash_erase_app(void);
/* 在 App 地址范围内编程片内 Flash。 */
boot_status_t boot_iflash_program(uint32_t address, const uint8_t *data, uint32_t length);

/**
 * @brief 从 App 区读回内容。
 *
 * 内存映射读回仅接受 App 分区内的地址和长度。
 * 安装及回滚后须对读回内容计算 SHA-256，编程返回值不代表镜像校验通过。
 */
boot_status_t boot_iflash_read(uint32_t address, uint8_t *buffer, uint32_t length);

#ifdef __cplusplus
}
#endif

#endif
