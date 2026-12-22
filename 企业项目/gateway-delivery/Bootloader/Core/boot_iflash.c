/**
 ******************************************************************************
 * @file    boot_iflash.c
 * @brief   Bootloader 片内 Flash 访问
 * @details 检查 App 地址范围，执行擦除、编程和读回操作。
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
#include "boot_iflash.h"

#include "ota_layout.h"
#include "stm32f4xx_hal.h"

/* STM32F407 App 分区擦写：Sector 4~11；Sector 0~3 属于 Bootloader。
 * 32 位粒度编程，尾部不足 4 B 以 0xFF 补齐。
 */

boot_status_t boot_iflash_erase_app(void)
{
    FLASH_EraseInitTypeDef erase;
    uint32_t sector_error = 0u;
    HAL_StatusTypeDef hal_status;

    HAL_FLASH_Unlock();
    erase.TypeErase = FLASH_TYPEERASE_SECTORS;
    erase.VoltageRange = FLASH_VOLTAGE_RANGE_3;
    erase.Sector = FLASH_SECTOR_4;
    erase.NbSectors = 8u;
    hal_status = HAL_FLASHEx_Erase(&erase, &sector_error);
    HAL_FLASH_Lock();

    return (hal_status == HAL_OK) ? BOOT_OK : BOOT_ERR_BAD_ARG;
}

/* 在 App 地址范围内编程片内 Flash。 */
boot_status_t boot_iflash_program(uint32_t address, const uint8_t *data, uint32_t length)
{
    uint32_t offset = 0u;

    if ((data == 0) || (length == 0u)) {
        return BOOT_ERR_BAD_ARG;
    }
    if ((address < OTA_APP_BASE) || (length > OTA_APP_MAX_SIZE) || (address > (OTA_APP_BASE + OTA_APP_MAX_SIZE - length))) {
        return BOOT_ERR_BAD_ARG;
    }

    HAL_FLASH_Unlock();
    while (offset < length) {
        uint32_t word = 0xFFFFFFFFUL;
        uint32_t remaining = length - offset;
        uint8_t *word_bytes = (uint8_t *)&word;

        for (uint32_t i = 0u; (i < 4u) && (i < remaining); ++i) {
            word_bytes[i] = data[offset + i];
        }

        if (HAL_FLASH_Program(FLASH_TYPEPROGRAM_WORD, address + offset, word) != HAL_OK) {
            HAL_FLASH_Lock();
            return BOOT_ERR_BAD_ARG;
        }
        offset += 4u;
    }
    HAL_FLASH_Lock();
    return BOOT_OK;
}

/* 从 App 地址范围读取镜像数据。 */
boot_status_t boot_iflash_read(uint32_t address, uint8_t *buffer, uint32_t length)
{
    if ((buffer == 0) || (length == 0u)) {
        return BOOT_ERR_BAD_ARG;
    }
    /* 读回范围只覆盖 App 分区，不能跨入 Bootloader。 */
    if ((address < OTA_APP_BASE) || (length > OTA_APP_MAX_SIZE) ||
        (address > (OTA_APP_BASE + OTA_APP_MAX_SIZE - length))) {
        return BOOT_ERR_BAD_ARG;
    }

    for (uint32_t i = 0u; i < length; ++i) {
        buffer[i] = *(volatile const uint8_t *)(address + i);
    }
    return BOOT_OK;
}
