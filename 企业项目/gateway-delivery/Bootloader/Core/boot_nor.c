/**
 ******************************************************************************
 * @file    boot_nor.c
 * @brief   Bootloader NOR 接口绑定
 * @details 配置引导阶段 SPI，提供暂存、备份和元数据区域的读写回调。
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
#include "boot_nor.h"

#include "ota_layout.h"
#include "stm32f4xx_hal.h"

/* Bootloader 独立初始化 SPI1/NOR，不依赖 App 的 HAL MSP。
 * SPI1 与 MX_SPI1_Init 一致：Mode3、8 bit、MSB first、分频 32。
 */

/** 探索者 V3 板载 NOR 片选：PB14（与 App 的 NOR_FLASH_CS_Pin 相同）。 */
#define BOOT_NOR_CS_PIN   GPIO_PIN_14
#define BOOT_NOR_CS_PORT  GPIOB

/** 单次 SPI 收发上限；驱动内部要求不超过 65535。 */
#define BOOT_NOR_MAX_XFER 4096u

static SPI_HandleTypeDef s_spi1;
static gw_spi_nor_t s_nor;
static gw_ota_flash_ops_t s_flash_ops;
static uint8_t s_nor_ready;

/**
 * @brief SPI1 的 MSP 初始化。
 *
 * App 的 stm32f4xx_hal_msp.c 不参与 Bootloader 链接。
 * 此强符号覆盖 HAL 的 __weak 实现；不得同时链接 App 的 MSP 定义。
 */
void HAL_SPI_MspInit(SPI_HandleTypeDef *hspi)
{
    GPIO_InitTypeDef gpio = {0};

    if ((hspi == NULL) || (hspi->Instance != SPI1)) {
        return;
    }

    __HAL_RCC_SPI1_CLK_ENABLE();
    __HAL_RCC_GPIOB_CLK_ENABLE();

    gpio.Pin = GPIO_PIN_3 | GPIO_PIN_4 | GPIO_PIN_5;
    gpio.Mode = GPIO_MODE_AF_PP;
    gpio.Pull = GPIO_NOPULL;
    gpio.Speed = GPIO_SPEED_FREQ_VERY_HIGH;
    gpio.Alternate = GPIO_AF5_SPI1;
    HAL_GPIO_Init(GPIOB, &gpio);
}

/* 释放 Bootloader SPI 使用的板级资源。 */
void HAL_SPI_MspDeInit(SPI_HandleTypeDef *hspi)
{
    if ((hspi == NULL) || (hspi->Instance != SPI1)) {
        return;
    }
    HAL_GPIO_DeInit(GPIOB, GPIO_PIN_3 | GPIO_PIN_4 | GPIO_PIN_5);
}

/* 配置 Bootloader 访问外部 NOR 的 SPI。 */
static gw_status_t nor_spi_init(void)
{
    s_spi1.Instance = SPI1;
    s_spi1.Init.Mode = SPI_MODE_MASTER;
    s_spi1.Init.Direction = SPI_DIRECTION_2LINES;
    s_spi1.Init.DataSize = SPI_DATASIZE_8BIT;
    s_spi1.Init.CLKPolarity = SPI_POLARITY_HIGH;
    s_spi1.Init.CLKPhase = SPI_PHASE_2EDGE;
    s_spi1.Init.NSS = SPI_NSS_SOFT;
    s_spi1.Init.BaudRatePrescaler = SPI_BAUDRATEPRESCALER_32;
    s_spi1.Init.FirstBit = SPI_FIRSTBIT_MSB;
    s_spi1.Init.TIMode = SPI_TIMODE_DISABLE;
    s_spi1.Init.CRCCalculation = SPI_CRCCALCULATION_DISABLE;
    s_spi1.Init.CRCPolynomial = 10;

    return (HAL_SPI_Init(&s_spi1) == HAL_OK) ? GW_OK : GW_ERR_IO;
}

/* 初始化 Bootloader 的 NOR 器件上下文。 */
gw_status_t boot_nor_init(void)
{
    gw_status_t status;

    status = nor_spi_init();
    if (status != GW_OK) {
        return status;
    }

    status = gw_spi_nor_init(&s_nor, &s_spi1, BOOT_NOR_CS_PORT, BOOT_NOR_CS_PIN);
    if (status != GW_OK) {
        return status;
    }

    s_nor_ready = 1u;
    return GW_OK;
}

/* 返回 Bootloader 绑定的 NOR 驱动实例。 */
gw_spi_nor_t *boot_nor_device(void)
{
    return (s_nor_ready != 0u) ? &s_nor : NULL;
}

/* 元数据日志的 NOR 回调。 */

static gw_status_t nor_ops_read(void *context, uint32_t address, uint8_t *buffer, uint32_t length)
{
    return gw_spi_nor_read((gw_spi_nor_t *)context, address, buffer, length);
}

/* 把元数据或升级区擦除请求转交 NOR 驱动。 */
static gw_status_t nor_ops_erase(void *context, uint32_t address)
{
    return gw_spi_nor_erase_sector((gw_spi_nor_t *)context, address);
}

/* 把升级区或元数据写入请求转交 NOR 驱动。 */
static gw_status_t nor_ops_write(void *context, uint32_t address, const uint8_t *buffer, uint32_t length)
{
    return gw_spi_nor_write_erased((gw_spi_nor_t *)context, address, buffer, length);
}

/* 提供 Bootloader 使用的 NOR 访问回调表。 */
const gw_ota_flash_ops_t *boot_nor_flash_ops(void)
{
    if (s_nor_ready == 0u) {
        return NULL;
    }

    s_flash_ops.context = &s_nor;
    s_flash_ops.read = nor_ops_read;
    s_flash_ops.erase_sector = nor_ops_erase;
    s_flash_ops.write = nor_ops_write;
    return &s_flash_ops;
}

/* 分区内分片读取。 */

static gw_status_t read_region(uint32_t base,
                              uint32_t region_size,
                              uint32_t offset,
                              uint8_t *buffer,
                              uint32_t length)
{
    uint32_t done = 0u;

    if ((buffer == NULL) || (length == 0u)) {
        return GW_ERR_INVALID_ARG;
    }
    if (s_nor.initialized == 0u) {
        return GW_ERR_NOT_READY;
    }
    if (ota_range_is_inside(base, region_size, offset, length) == 0u) {
        return GW_ERR_OVERFLOW;
    }

    /* 驱动单次上限 65535 B；分片限制单次 SPI 事务时长。 */
    while (done < length) {
        uint32_t chunk = length - done;
        gw_status_t status;

        if (chunk > BOOT_NOR_MAX_XFER) {
            chunk = BOOT_NOR_MAX_XFER;
        }
        status = gw_spi_nor_read(&s_nor, base + offset + done, &buffer[done], chunk);
        if (status != GW_OK) {
            return status;
        }
        done += chunk;
    }
    return GW_OK;
}

/* 从升级暂存分区读取指定偏移的数据。 */
gw_status_t boot_nor_read_staging(void *context, uint32_t offset, uint8_t *buffer, uint32_t length)
{
    (void)context;
    return read_region(OTA_STAGING_BASE, OTA_STAGING_SIZE, offset, buffer, length);
}

/* 从旧 App 备份分区读取指定偏移的数据。 */
gw_status_t boot_nor_read_backup(void *context, uint32_t offset, uint8_t *buffer, uint32_t length)
{
    (void)context;
    return read_region(OTA_BACKUP_BASE, OTA_BACKUP_SIZE, offset, buffer, length);
}
