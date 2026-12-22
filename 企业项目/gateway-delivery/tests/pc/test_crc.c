/**
 ******************************************************************************
 * @file    test_crc.c
 * @brief   CRC 校验主机回归
 * @details 使用已知向量和增量输入检查 CRC16 与 CRC32。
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
#include "gw_crc.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

static int expect_u16(const char *name, uint16_t actual, uint16_t expected)
{
    if (actual != expected) {
        printf("FAIL %s: actual=0x%04X expected=0x%04X\n", name, actual, expected);
        return 1;
    }
    return 0;
}

static int expect_u32(const char *name, uint32_t actual, uint32_t expected)
{
    if (actual != expected) {
        printf("FAIL %s: actual=0x%08lX expected=0x%08lX\n",
               name,
               (unsigned long)actual,
               (unsigned long)expected);
        return 1;
    }
    return 0;
}

int main(void)
{
    int failures = 0;
    const char vector[] = "123456789";
    const uint8_t modbus_read_holding[] = {0x01u, 0x03u, 0x00u, 0x00u, 0x00u, 0x0Au};

    failures += expect_u16("crc16 empty",
                           gw_crc16_modbus("", 0u),
                           0xFFFFu);
    failures += expect_u16("crc16 123456789",
                           gw_crc16_modbus(vector, strlen(vector)),
                           0x4B37u);
    failures += expect_u16("crc16 modbus read holding",
                           gw_crc16_modbus(modbus_read_holding, sizeof(modbus_read_holding)),
                           0xCDC5u);
    failures += expect_u16("crc16 ccitt-false 123456789",
                           gw_crc16_ccitt_false(vector, strlen(vector)),
                           0x29B1u);

    uint16_t c16 = GW_CRC16_MODBUS_INIT;
    c16 = gw_crc16_modbus_update(c16, vector, 4u);
    c16 = gw_crc16_modbus_update(c16, &vector[4], strlen(vector) - 4u);
    failures += expect_u16("crc16 streaming", c16, 0x4B37u);

    failures += expect_u32("crc32 empty",
                           gw_crc32("", 0u),
                           0x00000000u);
    failures += expect_u32("crc32 123456789",
                           gw_crc32(vector, strlen(vector)),
                           0xCBF43926u);

    uint32_t c32 = GW_CRC32_INIT;
    c32 = gw_crc32_update(c32, vector, 3u);
    c32 = gw_crc32_update(c32, &vector[3], strlen(vector) - 3u);
    failures += expect_u32("crc32 streaming", gw_crc32_finalize(c32), 0xCBF43926u);

    if (failures == 0) {
        puts("PASS pc crc tests");
        return 0;
    }

    printf("FAIL %d crc test(s)\n", failures);
    return 1;
}

