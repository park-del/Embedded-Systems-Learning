/**
 ******************************************************************************
 * @file    gw_sha256.h
 * @brief   镜像 SHA-256 摘要计算接口
 * @details 声明类型、参数及调用接口。维护摘要上下文，支持分块更新、结束填充和完整数据计算。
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
#ifndef GW_SHA256_H
#define GW_SHA256_H

/* FIPS 180-4 SHA-256 流式摘要，供 App 和 Bootloader 校验 OTA 镜像。
 * 纯 C 实现，不依赖 HAL 或 FreeRTOS；上下文由调用方持有。
 */

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define GW_SHA256_DIGEST_SIZE 32u
#define GW_SHA256_BLOCK_SIZE  64u

typedef struct
{
    uint32_t state[8];
    uint64_t total_bytes;
    uint8_t buffer[GW_SHA256_BLOCK_SIZE];
    size_t buffer_length;
} gw_sha256_ctx_t;

/** 复位上下文，开始一次新的摘要计算。 */
void gw_sha256_init(gw_sha256_ctx_t *ctx);

/**
 * @brief 追加一段数据。
 * @param data 输入字节；仅当 length 为 0 时允许为 NULL。
 * @param length 待处理字节数。
 */
void gw_sha256_update(gw_sha256_ctx_t *ctx, const void *data, size_t length);

/**
 * @brief 输出 32 字节摘要；再次计算前需调用 gw_sha256_init()。
 * @param digest 至少 GW_SHA256_DIGEST_SIZE 字节的调用方缓冲。
 */
void gw_sha256_finalize(gw_sha256_ctx_t *ctx, uint8_t digest[GW_SHA256_DIGEST_SIZE]);

/** 一次性计算一段连续缓冲区的 SHA-256。 */
void gw_sha256(const void *data, size_t length, uint8_t digest[GW_SHA256_DIGEST_SIZE]);

#ifdef __cplusplus
}
#endif

#endif
