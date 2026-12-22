/**
 ******************************************************************************
 * @file    test_ext_sram_contract.c
 * @brief   外部 SRAM 地址契约主机回归
 * @details 检查映射容量、偏移和越界判定。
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
#include "bsp_ext_sram.h"

#include <stdio.h>

static int s_failures;

static void expect_valid(uint32_t offset, size_t length, int expected)
{
    int actual = bsp_ext_sram_range_is_valid(offset, length);

    if (actual != expected) {
        (void)fprintf(stderr,
                      "range offset=0x%08lX length=%lu expected=%d actual=%d\n",
                      (unsigned long)offset,
                      (unsigned long)length,
                      expected,
                      actual);
        s_failures++;
    }
}

int main(void)
{
    volatile uint16_t *region = NULL;

    expect_valid(0u, 2u, 1);
    expect_valid(0u, BSP_EXT_SRAM_SIZE_BYTES, 1);
    expect_valid(BSP_EXT_SRAM_SIZE_BYTES - 2u, 2u, 1);
    expect_valid(BSP_EXT_SRAM_TEST_REGION_OFFSET,
                 BSP_EXT_SRAM_TEST_REGION_BYTES,
                 1);

    expect_valid(0u, 0u, 0);
    expect_valid(1u, 2u, 0);
    expect_valid(0u, 1u, 0);
    expect_valid(BSP_EXT_SRAM_SIZE_BYTES, 2u, 0);
    expect_valid(BSP_EXT_SRAM_SIZE_BYTES - 2u, 4u, 0);
    expect_valid(0xFFFFFFFEu, 4u, 0);
    expect_valid(0u, (size_t)BSP_EXT_SRAM_SIZE_BYTES + 2u, 0);

    if ((bsp_ext_sram_map16(BSP_EXT_SRAM_AUDIO_SNAPSHOT_OFFSET,
                            BSP_EXT_SRAM_AUDIO_SNAPSHOT_BYTES / sizeof(uint16_t),
                            &region) != GW_OK) ||
        ((uintptr_t)region != (BSP_EXT_SRAM_BASE_ADDRESS +
                              BSP_EXT_SRAM_AUDIO_SNAPSHOT_OFFSET))) {
        (void)fprintf(stderr, "audio snapshot mapping failed\n");
        s_failures++;
    }
    if (bsp_ext_sram_map16(BSP_EXT_SRAM_SIZE_BYTES - 2u, 2u, &region) !=
        GW_ERR_OVERFLOW) {
        (void)fprintf(stderr, "out-of-range mapping was not rejected\n");
        s_failures++;
    }

    if (s_failures != 0) {
        return 1;
    }
    (void)puts("external SRAM range contract: PASS");
    return 0;
}
