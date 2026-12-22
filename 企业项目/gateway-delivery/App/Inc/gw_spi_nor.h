/**
 ******************************************************************************
 * @file    gw_spi_nor.h
 * @brief   SPI NOR Flash 驱动接口
 * @details 声明类型、参数及调用接口。识别 JEDEC 型号，执行读取、页编程和扇区擦除并检查忙状态及范围。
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
#ifndef GW_SPI_NOR_H
#define GW_SPI_NOR_H

/* 25Q128 兼容 SPI NOR 接口；SPI1 PB3/PB4/PB5，PB14 片选。
 * 依据 JEDEC ID 识别 W25Q128/BY25Q128/NM25Q128 等 16 MiB 器件。
 */

#include "gw_error.h"
#include "stm32f4xx_hal.h"
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define GW_SPI_NOR_JEDEC_WINBOND_W25Q128 0xEF4018UL
#define GW_SPI_NOR_JEDEC_BY25Q128        0x684018UL
#define GW_SPI_NOR_JEDEC_NM25Q128        0x524018UL
#define GW_SPI_NOR_JEDEC_XMC25Q128       0x204018UL

typedef struct
{
    SPI_HandleTypeDef *spi;
    GPIO_TypeDef *cs_port;
    uint16_t cs_pin;
    uint32_t jedec_id;
    uint32_t capacity_bytes;
    uint8_t initialized;
} gw_spi_nor_t;

/* 绑定 SPI、片选及 NOR 工作参数。 */
gw_status_t gw_spi_nor_init(gw_spi_nor_t *dev,
                            SPI_HandleTypeDef *spi,
                            GPIO_TypeDef *cs_port,
                            uint16_t cs_pin);
/* 读取制造商、类型及容量组成的 JEDEC ID。 */
gw_status_t gw_spi_nor_read_jedec_id(gw_spi_nor_t *dev, uint32_t *jedec_id);
/* 读写长度和地址均受分区容量约束；调用方负责串行化 SPI1 访问。 */
gw_status_t gw_spi_nor_read(gw_spi_nor_t *dev, uint32_t address, uint8_t *buffer, uint32_t length);
/* 地址必须按 OTA_EXT_FLASH_SECTOR_SIZE 对齐，擦除完成后才返回。 */
gw_status_t gw_spi_nor_erase_sector(gw_spi_nor_t *dev, uint32_t sector_address);
/* 只对已擦除区域编程；函数自行按页边界分块，不执行自动擦除。 */
gw_status_t gw_spi_nor_write_erased(gw_spi_nor_t *dev, uint32_t address, const uint8_t *buffer, uint32_t length);
/* 检查 JEDEC 标识是否在支持的 128 Mbit 器件范围内。 */
uint8_t gw_spi_nor_is_supported_128mbit(uint32_t jedec_id);
/* 根据 JEDEC 标识返回诊断用型号说明。 */
const char *gw_spi_nor_describe(uint32_t jedec_id);

#ifdef __cplusplus
}
#endif

#endif
