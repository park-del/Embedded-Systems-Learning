/**
 ******************************************************************************
 * @file    gw_sha256.c
 * @brief   镜像 SHA-256 摘要计算
 * @details 维护摘要上下文，支持分块更新、结束填充和完整数据计算。
 *          使用约束与原有说明：
 *          FIPS 180-4 SHA-256 实现。
 *          输入字按大端序解释；保留 64 B 分块缓冲，不申请堆内存。
 *          total_bytes 使用 64-bit 累加器，长度超过 4 GiB 时不发生 32-bit 回绕。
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
#include "gw_sha256.h"



static const uint32_t s_k[64] = {
    0x428A2F98u, 0x71374491u, 0xB5C0FBCFu, 0xE9B5DBA5u,
    0x3956C25Bu, 0x59F111F1u, 0x923F82A4u, 0xAB1C5ED5u,
    0xD807AA98u, 0x12835B01u, 0x243185BEu, 0x550C7DC3u,
    0x72BE5D74u, 0x80DEB1FEu, 0x9BDC06A7u, 0xC19BF174u,
    0xE49B69C1u, 0xEFBE4786u, 0x0FC19DC6u, 0x240CA1CCu,
    0x2DE92C6Fu, 0x4A7484AAu, 0x5CB0A9DCu, 0x76F988DAu,
    0x983E5152u, 0xA831C66Du, 0xB00327C8u, 0xBF597FC7u,
    0xC6E00BF3u, 0xD5A79147u, 0x06CA6351u, 0x14292967u,
    0x27B70A85u, 0x2E1B2138u, 0x4D2C6DFCu, 0x53380D13u,
    0x650A7354u, 0x766A0ABBu, 0x81C2C92Eu, 0x92722C85u,
    0xA2BFE8A1u, 0xA81A664Bu, 0xC24B8B70u, 0xC76C51A3u,
    0xD192E819u, 0xD6990624u, 0xF40E3585u, 0x106AA070u,
    0x19A4C116u, 0x1E376C08u, 0x2748774Cu, 0x34B0BCB5u,
    0x391C0CB3u, 0x4ED8AA4Au, 0x5B9CCA4Fu, 0x682E6FF3u,
    0x748F82EEu, 0x78A5636Fu, 0x84C87814u, 0x8CC70208u,
    0x90BEFFFAu, 0xA4506CEBu, 0xBEF9A3F7u, 0xC67178F2u
};

/* 执行 SHA-256 轮函数所需的 32 位循环右移。 */
static uint32_t rotr32(uint32_t value, unsigned bits)
{
    return (uint32_t)((value >> bits) | (value << (32u - bits)));
}

/* 从 SHA-256 消息块按大端取 32 位字。 */
static uint32_t load_be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24u) | ((uint32_t)p[1] << 16u) |
           ((uint32_t)p[2] << 8u) | (uint32_t)p[3];
}

/* 按大端输出摘要或消息长度字段。 */
static void store_be32(uint8_t *p, uint32_t value)
{
    p[0] = (uint8_t)(value >> 24u);
    p[1] = (uint8_t)(value >> 16u);
    p[2] = (uint8_t)(value >> 8u);
    p[3] = (uint8_t)value;
}

/* 扩展一块消息的调度字，执行 64 轮压缩并回加到链式状态。 */
static void sha256_transform(gw_sha256_ctx_t *ctx, const uint8_t block[GW_SHA256_BLOCK_SIZE])
{
    uint32_t w[64];
    uint32_t a;
    uint32_t b;
    uint32_t c;
    uint32_t d;
    uint32_t e;
    uint32_t f;
    uint32_t g;
    uint32_t h;
    unsigned i;

    for (i = 0u; i < 16u; ++i) {
        w[i] = load_be32(&block[i * 4u]);
    }
    for (i = 16u; i < 64u; ++i) {
        uint32_t s0 = rotr32(w[i - 15u], 7u) ^ rotr32(w[i - 15u], 18u) ^ (w[i - 15u] >> 3u);
        uint32_t s1 = rotr32(w[i - 2u], 17u) ^ rotr32(w[i - 2u], 19u) ^ (w[i - 2u] >> 10u);

        w[i] = w[i - 16u] + s0 + w[i - 7u] + s1;
    }

    a = ctx->state[0];
    b = ctx->state[1];
    c = ctx->state[2];
    d = ctx->state[3];
    e = ctx->state[4];
    f = ctx->state[5];
    g = ctx->state[6];
    h = ctx->state[7];

    for (i = 0u; i < 64u; ++i) {
        uint32_t s1 = rotr32(e, 6u) ^ rotr32(e, 11u) ^ rotr32(e, 25u);
        uint32_t ch = (e & f) ^ ((~e) & g);
        uint32_t temp1 = h + s1 + ch + s_k[i] + w[i];
        uint32_t s0 = rotr32(a, 2u) ^ rotr32(a, 13u) ^ rotr32(a, 22u);
        uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
        uint32_t temp2 = s0 + maj;

        h = g;
        g = f;
        f = e;
        e = d + temp1;
        d = c;
        c = b;
        b = a;
        a = temp1 + temp2;
    }

    ctx->state[0] += a;
    ctx->state[1] += b;
    ctx->state[2] += c;
    ctx->state[3] += d;
    ctx->state[4] += e;
    ctx->state[5] += f;
    ctx->state[6] += g;
    ctx->state[7] += h;
}

/* 把 SHA-256 上下文恢复到初始摘要状态。 */
void gw_sha256_init(gw_sha256_ctx_t *ctx)
{
    if (ctx == 0) {
        return;
    }

    ctx->state[0] = 0x6A09E667u;
    ctx->state[1] = 0xBB67AE85u;
    ctx->state[2] = 0x3C6EF372u;
    ctx->state[3] = 0xA54FF53Au;
    ctx->state[4] = 0x510E527Fu;
    ctx->state[5] = 0x9B05688Cu;
    ctx->state[6] = 0x1F83D9ABu;
    ctx->state[7] = 0x5BE0CD19u;
    ctx->total_bytes = 0u;
    ctx->buffer_length = 0u;
}

/* 按块接收消息字节，尾部不足一块时留在上下文。 */
void gw_sha256_update(gw_sha256_ctx_t *ctx, const void *data, size_t length)
{
    const uint8_t *bytes = (const uint8_t *)data;
    size_t offset = 0u;

    if ((ctx == 0) || ((bytes == 0) && (length != 0u))) {
        return;
    }

    ctx->total_bytes += (uint64_t)length;

    if (ctx->buffer_length != 0u) {
        size_t need = GW_SHA256_BLOCK_SIZE - ctx->buffer_length;

        if (need > length) {
            need = length;
        }
        for (size_t i = 0u; i < need; ++i) {
            ctx->buffer[ctx->buffer_length + i] = bytes[i];
        }
        ctx->buffer_length += need;
        offset = need;

        if (ctx->buffer_length == GW_SHA256_BLOCK_SIZE) {
            sha256_transform(ctx, ctx->buffer);
            ctx->buffer_length = 0u;
        }
    }

    while ((length - offset) >= GW_SHA256_BLOCK_SIZE) {
        sha256_transform(ctx, &bytes[offset]);
        offset += GW_SHA256_BLOCK_SIZE;
    }

    while (offset < length) {
        ctx->buffer[ctx->buffer_length] = bytes[offset];
        ctx->buffer_length++;
        offset++;
    }
}

/* 补齐终止位和原始位长，输出最终 32 B 摘要。 */
void gw_sha256_finalize(gw_sha256_ctx_t *ctx, uint8_t digest[GW_SHA256_DIGEST_SIZE])
{
    uint64_t bit_length;
    size_t index;

    if ((ctx == 0) || (digest == 0)) {
        return;
    }

    bit_length = ctx->total_bytes * 8u;
    index = ctx->buffer_length;

    ctx->buffer[index] = 0x80u;
    index++;

    if (index > (GW_SHA256_BLOCK_SIZE - 8u)) {
        while (index < GW_SHA256_BLOCK_SIZE) {
            ctx->buffer[index] = 0u;
            index++;
        }
        sha256_transform(ctx, ctx->buffer);
        index = 0u;
    }

    while (index < (GW_SHA256_BLOCK_SIZE - 8u)) {
        ctx->buffer[index] = 0u;
        index++;
    }

    for (unsigned i = 0u; i < 8u; ++i) {
        ctx->buffer[GW_SHA256_BLOCK_SIZE - 1u - i] = (uint8_t)(bit_length >> (8u * i));
    }
    sha256_transform(ctx, ctx->buffer);

    for (unsigned i = 0u; i < 8u; ++i) {
        store_be32(&digest[i * 4u], ctx->state[i]);
    }

    ctx->buffer_length = 0u;
}

/* 对一段连续数据计算 SHA-256 摘要。 */
void gw_sha256(const void *data, size_t length, uint8_t digest[GW_SHA256_DIGEST_SIZE])
{
    gw_sha256_ctx_t ctx;

    gw_sha256_init(&ctx);
    gw_sha256_update(&ctx, data, length);
    gw_sha256_finalize(&ctx, digest);
}
