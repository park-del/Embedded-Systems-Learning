/**
 ******************************************************************************
 * @file    bsp_ext_sram.h
 * @brief   FSMC 外部 SRAM 访问接口
 * @details 声明类型、参数及调用接口。检查映射范围，提供读写、自检、地址容量检查和访问计时接口。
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
#ifndef BSP_EXT_SRAM_H
#define BSP_EXT_SRAM_H

#include <stddef.h>
#include <stdint.h>

#include "gw_error.h"

#ifdef __cplusplus
extern "C" {
#endif

/** FSMC Bank1 NE3 的固定映射基址。 */
#define BSP_EXT_SRAM_BASE_ADDRESS       0x68000000UL
/** 探索者板载 SRAM：512K x 16-bit，共 1 MiB。 */
#define BSP_EXT_SRAM_SIZE_BYTES         (1024UL * 1024UL)
/** 末尾 4 KiB 保留给上电自检，业务模块不得使用。 */
#define BSP_EXT_SRAM_TEST_REGION_OFFSET (BSP_EXT_SRAM_SIZE_BYTES - 4096UL)
#define BSP_EXT_SRAM_TEST_REGION_BYTES  4096UL
/** 设计书规定的事件快照区起点：历史环形区 640000 B 之后。 */
#define BSP_EXT_SRAM_AUDIO_SNAPSHOT_OFFSET 640000UL
/** 事件快照区容量 320000 B，可容纳 10 s/16 kHz/PCM16 单声道。 */
#define BSP_EXT_SRAM_AUDIO_SNAPSHOT_BYTES  320000UL
/** 音频快照区之后的振动原始波形区，不与末尾 4 KiB 自检区重叠。 */
#define BSP_EXT_SRAM_VIBRATION_OFFSET       960000UL
/** 64 KiB 可容纳 60 s x 100 Hz x XYZ int16（36000 B），并留有扩展余量。 */
#define BSP_EXT_SRAM_VIBRATION_BYTES        65536UL

#if ((BSP_EXT_SRAM_VIBRATION_OFFSET + BSP_EXT_SRAM_VIBRATION_BYTES) > BSP_EXT_SRAM_TEST_REGION_OFFSET)
#error "External SRAM vibration region overlaps destructive self-test region"
#endif

typedef struct
{
    gw_status_t status;
    uint32_t tested_words;
    uint32_t sampled_points;
    uint32_t failed_offset;
    uint16_t expected;
    uint16_t actual;
} bsp_ext_sram_test_report_t;

typedef struct
{
    gw_status_t status;
    uint32_t bytes;
    uint32_t write_cycles;
    uint32_t read_cycles;
} bsp_ext_sram_benchmark_report_t;

typedef struct
{
    gw_status_t status;
    uint32_t tested_points;
    uint32_t detected_kib;
    uint32_t failed_offset;
    uint8_t expected;
    uint8_t actual;
} bsp_ext_sram_capacity_report_t;

/**
 * @brief 检查一个 16-bit SRAM 字节区间是否合法。
 *
 * offset 和 length 必须均为偶数，length 必须非零；实现采用减法式上界
 * 检查，避免 offset + length 在恶意或损坏输入下发生整数回绕。
 */
int bsp_ext_sram_range_is_valid(uint32_t offset, size_t length);

/**
 * @brief 返回一个经过边界及 16-bit 对齐校验的 SRAM 映射指针。
 *
 * 该接口只校验地址，不管理跨任务所有权。指定区域在
 * 生命周期内只有约定的写者，且不能映射末尾破坏性自检区作为业务缓存。
 */
gw_status_t bsp_ext_sram_map16(uint32_t offset,
                               size_t word_count,
                               volatile uint16_t **region);
/** 返回按字节访问的映射，和探索者官方 SRAM 驱动的总线访问方式一致。 */
gw_status_t bsp_ext_sram_map8(uint32_t offset,
                             size_t byte_count,
                             volatile uint8_t **region);

/* 以 16 位访问写入 FSMC SRAM。 */
gw_status_t bsp_ext_sram_write16(uint32_t offset,
                                 const uint16_t *source,
                                 size_t word_count);
/* 以 16 位访问读出 FSMC SRAM。 */
gw_status_t bsp_ext_sram_read16(uint32_t offset,
                                uint16_t *destination,
                                size_t word_count);

/** 按官方例程的 uint8_t 地址语义写入外部 SRAM。 */
gw_status_t bsp_ext_sram_write8(uint32_t offset,
                                const uint8_t *source,
                                size_t byte_count);
/** 按官方例程的 uint8_t 地址语义读取外部 SRAM。 */
gw_status_t bsp_ext_sram_read8(uint32_t offset,
                               uint8_t *destination,
                               size_t byte_count);

/**
 * @brief 复现官方例程的 4 KiB 间隔容量测试，并增加逐点期望值校验。
 *
 * 该测试仅说明 1 MiB 范围内的稀疏地址可区分，不能替代连续 PCM 区域测试。
 */
gw_status_t bsp_ext_sram_capacity_test(bsp_ext_sram_capacity_report_t *report);

/**
 * @brief 在专用末尾 4 KiB 区域执行非并发、破坏性数据总线/地址测试。
 *
 * 仅允许 StorageTask 在启动阶段调用。该函数不会测试或改写其余外部 SRAM，
 * 因而不能替代全容量硬件验证，但能发现未连接、数据位卡死和常见地址线错误。
 */
gw_status_t bsp_ext_sram_self_test(bsp_ext_sram_test_report_t *report);

/**
 * @brief 使用 DWT 周期计数器测量片内 SRAM 与外部 SRAM 间的双向复制。
 *
 * 基准固定访问上电自检保留区，不触碰 PCM 历史区。cycles 是 CPU 周期数，
 * 由调用方结合 SystemCoreClock 换算时间；本接口不声称等同于 DMA 性能。
 */
gw_status_t bsp_ext_sram_benchmark(bsp_ext_sram_benchmark_report_t *report);

#ifdef __cplusplus
}
#endif

#endif
