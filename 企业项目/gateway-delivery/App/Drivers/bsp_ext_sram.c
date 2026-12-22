/**
 ******************************************************************************
 * @file    bsp_ext_sram.c
 * @brief   FSMC 外部 SRAM 访问
 * @details 检查映射范围，提供读写、自检、地址容量检查和访问计时接口。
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

#include <limits.h>
#include <string.h>

#ifndef GW_HOST_TEST
#include "main.h"
#define BSP_EXT_SRAM_BARRIER() __DSB()
#else
#define BSP_EXT_SRAM_BARRIER() ((void)0)
#endif

/* 将字节偏移换算为 FSMC 的 16 位访问指针，调用方负责对齐。 */
static volatile uint16_t *bsp_ext_sram_word_ptr(uint32_t offset)
{
    return (volatile uint16_t *)(uintptr_t)(BSP_EXT_SRAM_BASE_ADDRESS + offset);
}

/* 检查访问偏移和长度是否超出外部 SRAM。 */
int bsp_ext_sram_range_is_valid(uint32_t offset, size_t length)
{
    if ((length == 0u) || ((offset & 1u) != 0u) || ((length & 1u) != 0u)) {
        return 0;
    }
    if (length > (size_t)BSP_EXT_SRAM_SIZE_BYTES) {
        return 0;
    }
    if (offset > (BSP_EXT_SRAM_SIZE_BYTES - (uint32_t)length)) {
        return 0;
    }
    return 1;
}

/* 以字节偏移和 halfword 数量检查范围，返回 16 位映射地址。 */
gw_status_t bsp_ext_sram_map16(uint32_t offset,
                               size_t word_count,
                               volatile uint16_t **region)
{
    size_t byte_count;

    if ((region == NULL) || (word_count == 0u) ||
        (word_count > (SIZE_MAX / sizeof(uint16_t)))) {
        return GW_ERR_INVALID_ARG;
    }
    byte_count = word_count * sizeof(uint16_t);
    if (bsp_ext_sram_range_is_valid(offset, byte_count) == 0) {
        *region = NULL;
        return GW_ERR_OVERFLOW;
    }

    *region = bsp_ext_sram_word_ptr(offset);
    return GW_OK;
}

/* 将有效的字节偏移转换成映射地址。 */
gw_status_t bsp_ext_sram_map8(uint32_t offset,
                              size_t byte_count,
                              volatile uint8_t **region)
{
    if ((region == NULL) || (byte_count == 0u)) {
        return GW_ERR_INVALID_ARG;
    }
    if ((byte_count > BSP_EXT_SRAM_SIZE_BYTES) ||
        (offset > (BSP_EXT_SRAM_SIZE_BYTES - (uint32_t)byte_count))) {
        *region = NULL;
        return GW_ERR_OVERFLOW;
    }
    *region = (volatile uint8_t *)(uintptr_t)(BSP_EXT_SRAM_BASE_ADDRESS + offset);
    return GW_OK;
}

/* 以 16 位访问写入 FSMC SRAM。 */
gw_status_t bsp_ext_sram_write16(uint32_t offset,
                                 const uint16_t *source,
                                 size_t word_count)
{
    volatile uint16_t *destination;
    size_t byte_count;
    size_t index;

    if ((source == NULL) || (word_count == 0u) ||
        (word_count > (SIZE_MAX / sizeof(uint16_t)))) {
        return GW_ERR_INVALID_ARG;
    }
    byte_count = word_count * sizeof(uint16_t);
    if (bsp_ext_sram_range_is_valid(offset, byte_count) == 0) {
        return GW_ERR_OVERFLOW;
    }

    destination = bsp_ext_sram_word_ptr(offset);
    for (index = 0u; index < word_count; ++index) {
        destination[index] = source[index];
        BSP_EXT_SRAM_BARRIER();
    }
    return GW_OK;
}

/* 以 16 位访问读出 FSMC SRAM。 */
gw_status_t bsp_ext_sram_read16(uint32_t offset,
                                uint16_t *destination,
                                size_t word_count)
{
    volatile const uint16_t *source;
    size_t byte_count;
    size_t index;

    if ((destination == NULL) || (word_count == 0u) ||
        (word_count > (SIZE_MAX / sizeof(uint16_t)))) {
        return GW_ERR_INVALID_ARG;
    }
    byte_count = word_count * sizeof(uint16_t);
    if (bsp_ext_sram_range_is_valid(offset, byte_count) == 0) {
        return GW_ERR_OVERFLOW;
    }

    source = bsp_ext_sram_word_ptr(offset);
    for (index = 0u; index < word_count; ++index) {
        destination[index] = source[index];
    }
    return GW_OK;
}

/* 按字节偏移写入 FSMC SRAM。 */
gw_status_t bsp_ext_sram_write8(uint32_t offset,
                                const uint8_t *source,
                                size_t byte_count)
{
    volatile uint8_t *destination;
    size_t index;

    if ((source == NULL) || (byte_count == 0u)) {
        return GW_ERR_INVALID_ARG;
    }
    if ((byte_count > BSP_EXT_SRAM_SIZE_BYTES) ||
        (offset > (BSP_EXT_SRAM_SIZE_BYTES - (uint32_t)byte_count))) {
        return GW_ERR_OVERFLOW;
    }

    destination = (volatile uint8_t *)(uintptr_t)(BSP_EXT_SRAM_BASE_ADDRESS + offset);
    for (index = 0u; index < byte_count; ++index) {
        destination[index] = source[index];
        BSP_EXT_SRAM_BARRIER();
        /* 外部异步总线写后立即读回，既串行化事务，也拒绝静默写失败。 */
        if (destination[index] != source[index]) {
            return GW_ERR_IO;
        }
    }
    return GW_OK;
}

/* 按字节偏移读出 FSMC SRAM。 */
gw_status_t bsp_ext_sram_read8(uint32_t offset,
                               uint8_t *destination,
                               size_t byte_count)
{
    volatile const uint8_t *source;
    size_t index;

    if ((destination == NULL) || (byte_count == 0u)) {
        return GW_ERR_INVALID_ARG;
    }
    if ((byte_count > BSP_EXT_SRAM_SIZE_BYTES) ||
        (offset > (BSP_EXT_SRAM_SIZE_BYTES - (uint32_t)byte_count))) {
        return GW_ERR_OVERFLOW;
    }

    source = (volatile const uint8_t *)(uintptr_t)(BSP_EXT_SRAM_BASE_ADDRESS + offset);
    for (index = 0u; index < byte_count; ++index) {
        destination[index] = source[index];
    }
    return GW_OK;
}

/* 通过不同地址的写读结果检查容量和地址线混叠。 */
gw_status_t bsp_ext_sram_capacity_test(bsp_ext_sram_capacity_report_t *report)
{
    if (report == NULL) {
        return GW_ERR_INVALID_ARG;
    }
    (void)memset(report, 0, sizeof(*report));
    report->status = GW_ERR_NOT_READY;
    report->failed_offset = UINT32_MAX;

#ifdef GW_HOST_TEST
    return GW_ERR_UNSUPPORTED;
#else
    const uint32_t stride = 4096u;
    uint32_t offset;
    uint8_t value = 0u;

    /* 例程：每隔 4 KiB 写入一个递增字节，共覆盖 1 MiB。 */
    for (offset = 0u; offset < BSP_EXT_SRAM_SIZE_BYTES; offset += stride) {
        if (bsp_ext_sram_write8(offset, &value, 1u) != GW_OK) {
            report->status = GW_ERR_IO;
            report->failed_offset = offset;
            return report->status;
        }
        value++;
    }

    value = 0u;
    for (offset = 0u; offset < BSP_EXT_SRAM_SIZE_BYTES; offset += stride) {
        uint8_t actual = 0u;

        if (bsp_ext_sram_read8(offset, &actual, 1u) != GW_OK) {
            report->status = GW_ERR_IO;
            report->failed_offset = offset;
            return report->status;
        }
        report->tested_points++;
        if (actual != value) {
            report->status = GW_ERR_IO;
            report->failed_offset = offset;
            report->expected = value;
            report->actual = actual;
            report->detected_kib = (offset / 1024u);
            return report->status;
        }
        value++;
    }

    report->detected_kib = BSP_EXT_SRAM_SIZE_BYTES / 1024u;
    report->status = GW_OK;
    return GW_OK;
#endif
}

/* 使用固定测试图样检查映射区读写。 */
static gw_status_t bsp_ext_sram_verify_pattern(uint16_t pattern,
                                               bsp_ext_sram_test_report_t *report)
{
    /* 仅写末尾保留区；AudioTask 使用历史环前必须等自检结束。 */
    volatile uint16_t *region = bsp_ext_sram_word_ptr(BSP_EXT_SRAM_TEST_REGION_OFFSET);
    const uint32_t word_count = BSP_EXT_SRAM_TEST_REGION_BYTES / sizeof(uint16_t);
    uint32_t index;

    for (index = 0u; index < word_count; ++index) {
        region[index] = pattern;
        BSP_EXT_SRAM_BARRIER();
    }
    for (index = 0u; index < word_count; ++index) {
        uint16_t actual = region[index];

        report->tested_words++;
        if (actual != pattern) {
            report->status = GW_ERR_IO;
            report->failed_offset = BSP_EXT_SRAM_TEST_REGION_OFFSET +
                                    (index * sizeof(uint16_t));
            report->expected = pattern;
            report->actual = actual;
            return GW_ERR_IO;
        }
    }
    return GW_OK;
}

/* 使用可重现的伪随机序列验证地址区间。 */
static gw_status_t bsp_ext_sram_verify_pseudorandom(bsp_ext_sram_test_report_t *report)
{
    volatile uint8_t *region = (volatile uint8_t *)(uintptr_t)
                               (BSP_EXT_SRAM_BASE_ADDRESS + BSP_EXT_SRAM_TEST_REGION_OFFSET);
    uint8_t lfsr = 0xA5u;
    uint32_t index;

    /*
     * 驱动按 B 地址访问 16 位 FSMC SRAM。自检沿用该地址语义，
     * 固定种子的 8-bit LFSR 同时覆盖高低字节通道以及相邻地址不同值。
     */
    for (index = 0u; index < BSP_EXT_SRAM_TEST_REGION_BYTES; ++index) {
        uint8_t actual;

        region[index] = lfsr;
        BSP_EXT_SRAM_BARRIER();
        actual = region[index];
        if (actual != lfsr) {
            report->status = GW_ERR_IO;
            report->failed_offset = BSP_EXT_SRAM_TEST_REGION_OFFSET + index;
            report->expected = lfsr;
            report->actual = actual;
            return GW_ERR_IO;
        }
        lfsr = (uint8_t)((lfsr >> 1u) ^ ((0u - (lfsr & 1u)) & 0xB8u));
    }

    lfsr = 0xA5u;
    for (index = 0u; index < BSP_EXT_SRAM_TEST_REGION_BYTES; ++index) {
        uint8_t actual = region[index];

        report->tested_words++;
        if (actual != lfsr) {
            report->status = GW_ERR_IO;
            report->failed_offset = BSP_EXT_SRAM_TEST_REGION_OFFSET +
                                    index;
            report->expected = lfsr;
            report->actual = actual;
            return GW_ERR_IO;
        }
        lfsr = (uint8_t)((lfsr >> 1u) ^ ((0u - (lfsr & 1u)) & 0xB8u));
    }
    return GW_OK;
}

/* 对指定地址做单个 halfword 的写读探测。 */
static gw_status_t bsp_ext_sram_probe_word(uint32_t offset,
                                           uint16_t pattern,
                                           bsp_ext_sram_test_report_t *report)
{
    volatile uint16_t *word = bsp_ext_sram_word_ptr(offset);
    uint16_t saved = *word;
    uint16_t actual;

    *word = pattern;
    BSP_EXT_SRAM_BARRIER();
    actual = *word;
    *word = saved;
    BSP_EXT_SRAM_BARRIER();

    report->tested_words++;
    report->sampled_points++;
    if (actual != pattern) {
        report->status = GW_ERR_IO;
        report->failed_offset = offset;
        report->expected = pattern;
        report->actual = actual;
        return GW_ERR_IO;
    }
    return GW_OK;
}

/* 对指定地址线做别名探测。 */
static gw_status_t bsp_ext_sram_probe_address_line(uint32_t target_offset,
                                                   bsp_ext_sram_test_report_t *report)
{
    volatile uint16_t *base = bsp_ext_sram_word_ptr(0u);
    volatile uint16_t *target = bsp_ext_sram_word_ptr(target_offset);
    uint16_t base_saved = *base;
    uint16_t target_saved = *target;
    uint16_t base_actual;
    uint16_t target_actual;

    /* 两个不同哨兵可检测目标地址与基址因地址线故障发生别名。 */
    *base = 0x55AAu;
    *target = 0xAA55u;
    BSP_EXT_SRAM_BARRIER();
    base_actual = *base;
    target_actual = *target;
    *target = target_saved;
    *base = base_saved;
    BSP_EXT_SRAM_BARRIER();

    report->tested_words += 2u;
    report->sampled_points++;
    if ((base_actual != 0x55AAu) || (target_actual != 0xAA55u)) {
        report->status = GW_ERR_IO;
        report->failed_offset = target_offset;
        report->expected = 0xAA55u;
        report->actual = target_actual;
        return GW_ERR_IO;
    }
    return GW_OK;
}

/* 执行外部 SRAM 功能自检并记录失败位置。 */
gw_status_t bsp_ext_sram_self_test(bsp_ext_sram_test_report_t *report)
{
    static const uint16_t patterns[] = {
        0x0000u, 0xFFFFu, 0xAAAAu, 0x5555u, 0xA5A5u, 0x5A5Au
    };
    uint32_t pattern_index;
    uint32_t index;

    if (report == NULL) {
        return GW_ERR_INVALID_ARG;
    }
    report->status = GW_ERR_NOT_READY;
    report->tested_words = 0u;
    report->sampled_points = 0u;
    report->failed_offset = UINT32_MAX;
    report->expected = 0u;
    report->actual = 0u;

    for (pattern_index = 0u;
         pattern_index < (uint32_t)(sizeof(patterns) / sizeof(patterns[0]));
         ++pattern_index) {
        if (bsp_ext_sram_verify_pattern(patterns[pattern_index], report) != GW_OK) {
            return report->status;
        }
    }

    /* 数据线 walking-one：逐位验证 D0..D15，不依赖某个固定常量模式。 */
    for (pattern_index = 0u; pattern_index < 16u; ++pattern_index) {
        uint16_t pattern = (uint16_t)(1u << pattern_index);

        if (bsp_ext_sram_verify_pattern(pattern, report) != GW_OK) {
            return report->status;
        }
    }

    if (bsp_ext_sram_verify_pseudorandom(report) != GW_OK) {
        return report->status;
    }

    /* 地址相关模式用于发现相邻地址线短路或高地址位未接通。 */
    {
        volatile uint8_t *byte_region = (volatile uint8_t *)(uintptr_t)
                                        (BSP_EXT_SRAM_BASE_ADDRESS +
                                         BSP_EXT_SRAM_TEST_REGION_OFFSET);
        for (index = 0u; index < BSP_EXT_SRAM_TEST_REGION_BYTES; ++index) {
            uint8_t expected = (uint8_t)(0x3Bu ^ index);
            uint8_t actual;

            byte_region[index] = expected;
            BSP_EXT_SRAM_BARRIER();
            actual = byte_region[index];
            if (actual != expected) {
                report->status = GW_ERR_IO;
                report->failed_offset = BSP_EXT_SRAM_TEST_REGION_OFFSET + index;
                report->expected = expected;
                report->actual = actual;
                return GW_ERR_IO;
            }
        }
        for (index = 0u; index < BSP_EXT_SRAM_TEST_REGION_BYTES; ++index) {
            uint8_t expected = (uint8_t)(0x3Bu ^ index);
            uint8_t actual = byte_region[index];

            report->tested_words++;
            if (actual != expected) {
                report->status = GW_ERR_IO;
                report->failed_offset = BSP_EXT_SRAM_TEST_REGION_OFFSET + index;
                report->expected = expected;
                report->actual = actual;
                return GW_ERR_IO;
            }
        }
    }


    /* 首尾地址和每条可见地址线均做非破坏性抽样。 */
    if (bsp_ext_sram_probe_word(0u, 0x1357u, report) != GW_OK) {
        return report->status;
    }
    if (bsp_ext_sram_probe_word(BSP_EXT_SRAM_SIZE_BYTES - sizeof(uint16_t),
                                0x2468u,
                                report) != GW_OK) {
        return report->status;
    }
    for (index = sizeof(uint16_t);
         index < BSP_EXT_SRAM_SIZE_BYTES;
         index <<= 1u) {
        if (bsp_ext_sram_probe_address_line(index, report) != GW_OK) {
            return report->status;
        }
    }

    /* 抽查每个 64 KiB 边界前后，覆盖页段切换及高地址译码。 */
    for (index = 0x10000u; index < BSP_EXT_SRAM_SIZE_BYTES; index += 0x10000u) {
        if ((bsp_ext_sram_probe_word(index - sizeof(uint16_t),
                                     (uint16_t)(0x3100u ^ index),
                                     report) != GW_OK) ||
            (bsp_ext_sram_probe_word(index,
                                     (uint16_t)(0x6200u ^ index),
                                     report) != GW_OK) ||
            (bsp_ext_sram_probe_word(index + sizeof(uint16_t),
                                     (uint16_t)(0x9300u ^ index),
                                     report) != GW_OK)) {
            return report->status;
        }
    }

    report->status = GW_OK;
    return GW_OK;
}

/* 按测试缓冲区长度记录外部 SRAM 写读周期。 */
gw_status_t bsp_ext_sram_benchmark(bsp_ext_sram_benchmark_report_t *report)
{
    enum { BENCHMARK_BYTES = 2048u };

    if (report == NULL) {
        return GW_ERR_INVALID_ARG;
    }
    report->status = GW_ERR_NOT_READY;
    report->bytes = BENCHMARK_BYTES;
    report->write_cycles = 0u;
    report->read_cycles = 0u;

#ifdef GW_HOST_TEST
    return GW_ERR_UNSUPPORTED;
#else
    static uint16_t source[BENCHMARK_BYTES / sizeof(uint16_t)];
    static uint16_t destination[BENCHMARK_BYTES / sizeof(uint16_t)];
    uint32_t index;

    for (index = 0u; index < (BENCHMARK_BYTES / sizeof(uint16_t)); ++index) {
        source[index] = (uint16_t)(0x5A3Cu ^ index);
        destination[index] = 0u;
    }

    if ((DWT->CTRL & DWT_CTRL_CYCCNTENA_Msk) == 0u) {
        CoreDebug->DEMCR |= CoreDebug_DEMCR_TRCENA_Msk;
        DWT->CYCCNT = 0u;
        DWT->CTRL |= DWT_CTRL_CYCCNTENA_Msk;
    }

    index = DWT->CYCCNT;
    memcpy((void *)(uintptr_t)(BSP_EXT_SRAM_BASE_ADDRESS +
                               BSP_EXT_SRAM_TEST_REGION_OFFSET),
           source,
           BENCHMARK_BYTES);
    BSP_EXT_SRAM_BARRIER();
    report->write_cycles = (uint32_t)(DWT->CYCCNT - index);

    index = DWT->CYCCNT;
    memcpy(destination,
           (const void *)(uintptr_t)(BSP_EXT_SRAM_BASE_ADDRESS +
                                     BSP_EXT_SRAM_TEST_REGION_OFFSET),
           BENCHMARK_BYTES);
    BSP_EXT_SRAM_BARRIER();
    report->read_cycles = (uint32_t)(DWT->CYCCNT - index);

    if (memcmp(source, destination, BENCHMARK_BYTES) != 0) {
        report->status = GW_ERR_IO;
        return GW_ERR_IO;
    }
    report->status = GW_OK;
    return GW_OK;
#endif
}
