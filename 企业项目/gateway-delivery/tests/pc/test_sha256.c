/**
 ******************************************************************************
 * @file    test_sha256.c
 * @brief   SHA-256 摘要主机回归
 * @details 检查已知摘要、流式输入、分块边界与长输入。
 *          使用约束与原有说明：
 *          SHA-256 标准测试向量与流式分块一致性测试。
 *          向量来自 FIPS 180-4 示例与 NIST 公开用例；分块测试验证任意切分不影响摘要结果。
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

#include <stdio.h>
#include <string.h>



static int s_failures;

static void to_hex(const uint8_t *digest, char out[GW_SHA256_DIGEST_SIZE * 2u + 1u])
{
    static const char hex[] = "0123456789abcdef";

    for (size_t i = 0u; i < GW_SHA256_DIGEST_SIZE; ++i) {
        out[i * 2u] = hex[(digest[i] >> 4u) & 0x0Fu];
        out[i * 2u + 1u] = hex[digest[i] & 0x0Fu];
    }
    out[GW_SHA256_DIGEST_SIZE * 2u] = '\0';
}

static void expect_digest(const char *label, const void *data, size_t length, const char *expected)
{
    uint8_t digest[GW_SHA256_DIGEST_SIZE];
    char hex[GW_SHA256_DIGEST_SIZE * 2u + 1u];

    gw_sha256(data, length, digest);
    to_hex(digest, hex);
    if (strcmp(hex, expected) != 0) {
        (void)fprintf(stderr, "sha256 %s\n  expected %s\n  actual   %s\n", label, expected, hex);
        s_failures++;
    }
}

static void expect_stream_matches_oneshot(void)
{
    static uint8_t payload[4096];
    uint8_t oneshot[GW_SHA256_DIGEST_SIZE];
    uint8_t streamed[GW_SHA256_DIGEST_SIZE];
    gw_sha256_ctx_t ctx;

    for (size_t i = 0u; i < sizeof(payload); ++i) {
        payload[i] = (uint8_t)((i * 31u + 7u) & 0xFFu);
    }

    gw_sha256(payload, sizeof(payload), oneshot);

    /* 用 1、63、64、65 字节等不对齐切分，覆盖跨块与非跨块缓冲路径。 */
    static const size_t splits[] = { 1u, 63u, 64u, 65u, 127u, 128u, 3u };
    gw_sha256_init(&ctx);
    size_t offset = 0u;
    size_t split_index = 0u;
    while (offset < sizeof(payload)) {
        size_t take = splits[split_index % (sizeof(splits) / sizeof(splits[0]))];

        if (take > (sizeof(payload) - offset)) {
            take = sizeof(payload) - offset;
        }
        gw_sha256_update(&ctx, &payload[offset], take);
        offset += take;
        split_index++;
    }
    gw_sha256_finalize(&ctx, streamed);

    if (memcmp(oneshot, streamed, GW_SHA256_DIGEST_SIZE) != 0) {
        (void)fprintf(stderr, "sha256 streamed digest differs from one-shot\n");
        s_failures++;
    }
}

static void expect_block_boundaries(void)
{
    /* 覆盖 64 字节块填充分支的边界长度；期望值由 Python hashlib 对同一确定性序列生成。 */
    static const struct
    {
        size_t length;
        const char *expected;
    } cases[] = {
        { 63u, "81c80242132f230c3bd41b3e63bbcff16107339549214a99614ff26664625055" },
        { 64u, "39e3d7b6b5d075d37d053ad89b24b41bef4f3c29760c84447cab3f3be1882241" },
        { 65u, "aacca6ff74fdbb296d165a45cecfa04e5127bc008770fbbdd48006f2d2fae95e" },
        { 119u, "9ce7368e4daf32341631b492e80359dc9f594b48453cd0dd5bf0b19279cc177e" },
        { 120u, "7836b787757e95e58b3ca5aec90b1b004e8deba1e50e9675af9cabf1a13a04b5" }
    };
    uint8_t payload[120];

    for (size_t i = 0u; i < sizeof(payload); ++i) {
        payload[i] = (uint8_t)((i * 7u + 3u) & 0xFFu);
    }

    for (size_t i = 0u; i < (sizeof(cases) / sizeof(cases[0])); ++i) {
        char label[32];

        (void)snprintf(label, sizeof(label), "%lu-byte boundary", (unsigned long)cases[i].length);
        expect_digest(label, payload, cases[i].length, cases[i].expected);
    }
}

static void expect_million_a(void)
{
    gw_sha256_ctx_t ctx;
    uint8_t digest[GW_SHA256_DIGEST_SIZE];
    char hex[GW_SHA256_DIGEST_SIZE * 2u + 1u];
    uint8_t block[1000];

    memset(block, 'a', sizeof(block));
    gw_sha256_init(&ctx);
    for (unsigned i = 0u; i < 1000u; ++i) {
        gw_sha256_update(&ctx, block, sizeof(block));
    }
    gw_sha256_finalize(&ctx, digest);
    to_hex(digest, hex);

    if (strcmp(hex, "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0") != 0) {
        (void)fprintf(stderr, "sha256 1e6 a\n  actual %s\n", hex);
        s_failures++;
    }
}

int main(void)
{
    expect_digest("empty", "", 0u,
                  "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    expect_digest("abc", "abc", 3u,
                  "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    expect_digest("56-byte",
                  "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq", 56u,
                  "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");
    /* 55/56 字节跨越填充分支边界（55 字节为公开向量；56 字节为 NIST 示例）。 */
    expect_digest("55-byte",
                  "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnop", 55u,
                  "aa353e009edbaebfc6e494c8d847696896cb8b398e0173a4b5c1b636292d87c7");
    expect_million_a();
    expect_stream_matches_oneshot();
    expect_block_boundaries();

    if (s_failures != 0) {
        return 1;
    }
    (void)puts("SHA-256 known vectors and streaming: PASS");
    return 0;
}
