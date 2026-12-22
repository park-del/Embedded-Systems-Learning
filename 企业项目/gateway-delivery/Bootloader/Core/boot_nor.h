/**
 ******************************************************************************
 * @file    boot_nor.h
 * @brief   Bootloader NOR 接口绑定接口
 * @details 声明类型、参数及调用接口。配置引导阶段 SPI，提供暂存、备份和元数据区域的读写回调。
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
#ifndef BOOT_NOR_H
#define BOOT_NOR_H

/* Bootloader 的 SPI1/NOR 绑定，复用 App 的 gw_spi_nor 驱动。
 * SPI1 时钟、引脚及参数在此初始化，不依赖 FreeRTOS 或 CubeMX MSP。
 * staging/backup 只读；元数据日志经 boot_nor_flash_ops() 写入。
 * 分区读取接口校验边界。
 */

#include "gw_error.h"
#include "gw_ota_storage.h"
#include "gw_spi_nor.h"

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 初始化 SPI1 与 NOR 器件。
 *
 * @return GW_OK 表示 JEDEC ID 被识别为受支持的 16 MiB 器件。
 *         失败时主流程不执行安装；旧 App 向量有效则继续启动，否则进入救援模式。
 */
gw_status_t boot_nor_init(void);

/** 底层器件句柄，供日志绑定使用；未初始化时为 NULL。 */
gw_spi_nor_t *boot_nor_device(void);

/** 供 `gw_ota_journal_bind` 使用的 NOR 访问回调集合。 */
const gw_ota_flash_ops_t *boot_nor_flash_ops(void);

/** 读取新固件暂存区（相对 OTA_STAGING_BASE 的偏移），越界返回 GW_ERR_OVERFLOW。 */
gw_status_t boot_nor_read_staging(void *context, uint32_t offset, uint8_t *buffer, uint32_t length);

/** 读取旧固件备份区（相对 OTA_BACKUP_BASE 的偏移）。 */
gw_status_t boot_nor_read_backup(void *context, uint32_t offset, uint8_t *buffer, uint32_t length);

#ifdef __cplusplus
}
#endif

#endif
