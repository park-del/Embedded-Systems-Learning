/**
 ******************************************************************************
 * @file    gw_spi_nor.c
 * @brief   SPI NOR Flash 驱动
 * @details 识别 JEDEC 型号，执行读取、页编程和扇区擦除并检查忙状态及范围。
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
#include "gw_spi_nor.h"

#include "ota_layout.h"
#include <string.h>

/* 25Q128 兼容 SPI NOR 驱动；StorageTask 独占 SPI Flash。
 * 接口不在 ISR 调用，驱动内不持有 FreeRTOS 互斥锁。
 * gw_spi_nor_write_erased() 仅编程已擦成 0xFF 的区域。
 * 擦除、编程及 BUSY 轮询均有超时；外部地址和长度需落在芯片容量内。
 */

#define NOR_CMD_WRITE_ENABLE 0x06u
#define NOR_CMD_READ_STATUS1 0x05u
#define NOR_CMD_READ_DATA 0x03u
#define NOR_CMD_PAGE_PROGRAM 0x02u
#define NOR_CMD_SECTOR_ERASE_4K 0x20u
#define NOR_CMD_JEDEC_ID 0x9Fu
#define NOR_STATUS1_BUSY 0x01u

#define NOR_SPI_TIMEOUT_MS 1000u
/*
 * 页编程和扇区擦除的典型时间远小于这些门限，但器件、电压、温度及连续
 * 擦写会扩大长尾延迟。门限用于判死锁而不是性能预算，不能按典型值设置得过紧。
 */
#define NOR_BUSY_TIMEOUT_PAGE_MS 100u
#define NOR_BUSY_TIMEOUT_ERASE_MS 3000u

/* 将 SPI HAL 传输结果转换成网关错误码。 */
static gw_status_t nor_hal_status(HAL_StatusTypeDef status)
{
    if (status == HAL_OK) {
        return GW_OK;
    }
    return (status == HAL_TIMEOUT) ? GW_ERR_TIMEOUT : GW_ERR_IO;
}

/* 设置 SPI NOR 片选电平。 */
static void nor_cs_write(gw_spi_nor_t *dev, GPIO_PinState state)
{
    HAL_GPIO_WritePin(dev->cs_port, dev->cs_pin, state);
}

/* 发送一段 NOR 命令或写入数据。 */
static gw_status_t nor_tx(gw_spi_nor_t *dev, const uint8_t *data, uint16_t length)
{
    if ((dev == 0) || (dev->spi == 0) || (data == 0) || (length == 0u)) {
        return GW_ERR_INVALID_ARG;
    }
    return nor_hal_status(HAL_SPI_Transmit(dev->spi, (uint8_t *)data, length,
                                          NOR_SPI_TIMEOUT_MS));
}

/* 接收指定长度的 SPI NOR 数据。 */
static gw_status_t nor_rx(gw_spi_nor_t *dev, uint8_t *data, uint16_t length)
{
    if ((dev == 0) || (dev->spi == 0) || (data == 0) || (length == 0u)) {
        return GW_ERR_INVALID_ARG;
    }
    return nor_hal_status(HAL_SPI_Receive(dev->spi, data, length,
                                         NOR_SPI_TIMEOUT_MS));
}

/* 读取 NOR 状态寄存器 1，供忙状态和写使能检查。 */
static gw_status_t nor_read_status1(gw_spi_nor_t *dev, uint8_t *status1)
{
    uint8_t command = NOR_CMD_READ_STATUS1;
    gw_status_t status = GW_ERR_IO;

    if (status1 == 0) {
        return GW_ERR_INVALID_ARG;
    }

    for (uint8_t attempt = 0u; attempt < 3u; ++attempt) {
        nor_cs_write(dev, GPIO_PIN_RESET);
        status = nor_tx(dev, &command, 1u);
        if (status == GW_OK) {
            status = nor_rx(dev, status1, 1u);
        }
        nor_cs_write(dev, GPIO_PIN_SET);
        if (status == GW_OK) {
            return GW_OK;
        }

        /*
         * 高优先级 I2S 任务可能打断低优先级存储任务。SPI 出错时释放片选、
         * 恢复 HAL 状态后有限重试，避免 NOR 一直停在半条命令中。
         */
        (void)HAL_SPI_Abort(dev->spi);
        HAL_Delay(1u);
    }
    return status;
}

/* 轮询 NOR 忙状态直至空闲或达到超时。 */
static gw_status_t nor_wait_ready(gw_spi_nor_t *dev, uint32_t timeout_ms)
{
    uint32_t start = HAL_GetTick();

    for (;;) {
        uint8_t status1 = 0xFFu;
        gw_status_t status = nor_read_status1(dev, &status1);
        if (status != GW_OK) {
            return status;
        }
        if ((status1 & NOR_STATUS1_BUSY) == 0u) {
            return GW_OK;
        }
        if ((uint32_t)(HAL_GetTick() - start) >= timeout_ms) {
            return GW_ERR_TIMEOUT;
        }
        /* StorageTask 优先级低于音频任务，轮询间隔让出 CPU。 */
        HAL_Delay(1u);
    }
}

/* 发送 WREN 并检查写使能状态。 */
static gw_status_t nor_write_enable(gw_spi_nor_t *dev)
{
    uint8_t command = NOR_CMD_WRITE_ENABLE;
    gw_status_t status;

    nor_cs_write(dev, GPIO_PIN_RESET);
    status = nor_tx(dev, &command, 1u);
    nor_cs_write(dev, GPIO_PIN_SET);
    return status;
}

/* 输出命令及 24 位 NOR 地址。 */
static gw_status_t nor_send_address(gw_spi_nor_t *dev, uint8_t command, uint32_t address)
{
    uint8_t tx[4];

    tx[0] = command;
    tx[1] = (uint8_t)((address >> 16u) & 0xFFu);
    tx[2] = (uint8_t)((address >> 8u) & 0xFFu);
    tx[3] = (uint8_t)(address & 0xFFu);
    return nor_tx(dev, tx, sizeof(tx));
}

/* 校验请求是否落在 NOR 地址空间内。 */
static gw_status_t nor_check_range(uint32_t address, uint32_t length)
{
    if (length == 0u) {
        return GW_ERR_INVALID_ARG;
    }
    if (address >= OTA_EXT_FLASH_SIZE) {
        return GW_ERR_OVERFLOW;
    }
    if (length > (OTA_EXT_FLASH_SIZE - address)) {
        return GW_ERR_OVERFLOW;
    }
    return GW_OK;
}

/* 绑定 SPI、片选及 NOR 工作参数。 */
gw_status_t gw_spi_nor_init(gw_spi_nor_t *dev,
                            SPI_HandleTypeDef *spi,
                            GPIO_TypeDef *cs_port,
                            uint16_t cs_pin)
{
    GPIO_InitTypeDef gpio_init;
    gw_status_t status;
    uint32_t jedec_id = 0u;

    if ((dev == 0) || (spi == 0) || (cs_port == 0) || (cs_pin == 0u)) {
        return GW_ERR_INVALID_ARG;
    }

    memset(dev, 0, sizeof(*dev));
    dev->spi = spi;
    dev->cs_port = cs_port;
    dev->cs_pin = cs_pin;

    __HAL_RCC_GPIOB_CLK_ENABLE();
    gpio_init.Pin = cs_pin;
    gpio_init.Mode = GPIO_MODE_OUTPUT_PP;
    gpio_init.Pull = GPIO_PULLUP;
    gpio_init.Speed = GPIO_SPEED_FREQ_HIGH;
    HAL_GPIO_Init(cs_port, &gpio_init);
    nor_cs_write(dev, GPIO_PIN_SET);

    status = gw_spi_nor_read_jedec_id(dev, &jedec_id);
    dev->jedec_id = jedec_id;
    if (status != GW_OK) {
        return status;
    }
    if (gw_spi_nor_is_supported_128mbit(jedec_id) == 0u) {
        return GW_ERR_UNSUPPORTED;
    }

    dev->capacity_bytes = OTA_EXT_FLASH_SIZE;
    dev->initialized = 1u;
    return GW_OK;
}

/* 读取制造商、类型及容量组成的 JEDEC ID。 */
gw_status_t gw_spi_nor_read_jedec_id(gw_spi_nor_t *dev, uint32_t *jedec_id)
{
    uint8_t command = NOR_CMD_JEDEC_ID;
    uint8_t rx[3] = {0u, 0u, 0u};
    gw_status_t status;

    if ((dev == 0) || (jedec_id == 0)) {
        return GW_ERR_INVALID_ARG;
    }

    nor_cs_write(dev, GPIO_PIN_RESET);
    status = nor_tx(dev, &command, 1u);
    if (status == GW_OK) {
        status = nor_rx(dev, rx, sizeof(rx));
    }
    nor_cs_write(dev, GPIO_PIN_SET);

    *jedec_id = ((uint32_t)rx[0] << 16u) | ((uint32_t)rx[1] << 8u) | (uint32_t)rx[2];
    return status;
}

/* 从给定 NOR 地址连续读取数据。 */
gw_status_t gw_spi_nor_read(gw_spi_nor_t *dev, uint32_t address, uint8_t *buffer, uint32_t length)
{
    gw_status_t status;

    if ((dev == 0) || (buffer == 0)) {
        return GW_ERR_INVALID_ARG;
    }
    status = nor_check_range(address, length);
    if (status != GW_OK) {
        return status;
    }
    if (length > 65535u) {
        return GW_ERR_OVERFLOW;
    }

    nor_cs_write(dev, GPIO_PIN_RESET);
    status = nor_send_address(dev, NOR_CMD_READ_DATA, address);
    if (status == GW_OK) {
        status = nor_rx(dev, buffer, (uint16_t)length);
    }
    nor_cs_write(dev, GPIO_PIN_SET);
    return status;
}

/* 擦除扇区并等待完成，调用方必须传入扇区对齐地址。 */
gw_status_t gw_spi_nor_erase_sector(gw_spi_nor_t *dev, uint32_t sector_address)
{
    gw_status_t status;

    if (dev == 0) {
        return GW_ERR_INVALID_ARG;
    }
    if ((sector_address % OTA_EXT_FLASH_SECTOR_SIZE) != 0u) {
        return GW_ERR_INVALID_ARG;
    }
    status = nor_check_range(sector_address, OTA_EXT_FLASH_SECTOR_SIZE);
    if (status != GW_OK) {
        return status;
    }

    status = nor_wait_ready(dev, NOR_BUSY_TIMEOUT_ERASE_MS);
    if (status != GW_OK) {
        return status;
    }
    status = nor_write_enable(dev);
    if (status != GW_OK) {
        return status;
    }

    nor_cs_write(dev, GPIO_PIN_RESET);
    status = nor_send_address(dev, NOR_CMD_SECTOR_ERASE_4K, sector_address);
    nor_cs_write(dev, GPIO_PIN_SET);
    if (status != GW_OK) {
        return status;
    }
    return nor_wait_ready(dev, NOR_BUSY_TIMEOUT_ERASE_MS);
}

/* 对已擦除区域按 NOR 页边界拆分编程。 */
gw_status_t gw_spi_nor_write_erased(gw_spi_nor_t *dev, uint32_t address, const uint8_t *buffer, uint32_t length)
{
    gw_status_t status;
    uint32_t written = 0u;

    if ((dev == 0) || (buffer == 0)) {
        return GW_ERR_INVALID_ARG;
    }
    status = nor_check_range(address, length);
    if (status != GW_OK) {
        return status;
    }

    while (written < length) {
        uint32_t page_offset = (address + written) % OTA_EXT_FLASH_PAGE_SIZE;
        uint32_t page_space = OTA_EXT_FLASH_PAGE_SIZE - page_offset;
        uint32_t chunk = length - written;

        if (chunk > page_space) {
            chunk = page_space;
        }
        if (chunk > OTA_EXT_FLASH_PAGE_SIZE) {
            chunk = OTA_EXT_FLASH_PAGE_SIZE;
        }

        status = nor_wait_ready(dev, NOR_BUSY_TIMEOUT_PAGE_MS);
        if (status != GW_OK) {
            return status;
        }
        status = nor_write_enable(dev);
        if (status != GW_OK) {
            return status;
        }

        nor_cs_write(dev, GPIO_PIN_RESET);
        status = nor_send_address(dev, NOR_CMD_PAGE_PROGRAM, address + written);
        if (status == GW_OK) {
            status = nor_tx(dev, &buffer[written], (uint16_t)chunk);
        }
        nor_cs_write(dev, GPIO_PIN_SET);
        if (status != GW_OK) {
            return status;
        }
        status = nor_wait_ready(dev, NOR_BUSY_TIMEOUT_PAGE_MS);
        if (status != GW_OK) {
            return status;
        }

        written += chunk;
    }

    return GW_OK;
}

/* 检查 JEDEC 标识是否在支持的 128 Mbit 器件范围内。 */
uint8_t gw_spi_nor_is_supported_128mbit(uint32_t jedec_id)
{
    switch (jedec_id) {
    case GW_SPI_NOR_JEDEC_WINBOND_W25Q128:
    case GW_SPI_NOR_JEDEC_BY25Q128:
    case GW_SPI_NOR_JEDEC_NM25Q128:
    case GW_SPI_NOR_JEDEC_XMC25Q128:
        return 1u;
    default:
        return 0u;
    }
}

/* 根据 JEDEC 标识返回诊断用型号说明。 */
const char *gw_spi_nor_describe(uint32_t jedec_id)
{
    switch (jedec_id) {
    case GW_SPI_NOR_JEDEC_WINBOND_W25Q128:
        return "W25Q128";
    case GW_SPI_NOR_JEDEC_BY25Q128:
        return "BY25Q128";
    case GW_SPI_NOR_JEDEC_NM25Q128:
        return "NM25Q128";
    case GW_SPI_NOR_JEDEC_XMC25Q128:
        return "XM25Q128";
    default:
        return "UNKNOWN";
    }
}
