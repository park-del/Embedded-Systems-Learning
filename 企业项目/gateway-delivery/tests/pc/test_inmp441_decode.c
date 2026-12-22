/**
 ******************************************************************************
 * @file    test_inmp441_decode.c
 * @brief   INMP441 解码主机回归
 * @details 构造声道槽位样本，检查 PCM 转换和非法参数。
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
#include "gw_inmp441_decode.h"

#include <stdio.h>

static int expect_pcm(const char *name, int16_t expected, int16_t actual)
{
    if (expected != actual) {
        fprintf(stderr, "%s: expected %d, got %d\n", name, expected, actual);
        return 1;
    }
    return 0;
}

int main(void)
{
    const uint16_t positive_full[2] = {0x7FFFu, 0xFF00u};
    const uint16_t negative_full[2] = {0x8000u, 0x0000u};
    const uint16_t negative_one[2] = {0xFFFFu, 0xFF00u};
    const uint16_t swapped_positive[2] = {0x0000u, 0x1234u};
    const uint16_t stereo_frames[8] = {
        0x1234u, 0x5600u, 0x0000u, 0x0000u,
        0xEDCBu, 0xAA00u, 0x0000u, 0x0000u
    };
    int16_t pcm[2] = {0};
    size_t pcm_count = 0u;
    int failed = 0;

    failed += expect_pcm("positive full scale", 32767,
                         gw_inmp441_decode_slot_pcm16(positive_full,
                                                      GW_INMP441_DECODE_NORMAL));
    failed += expect_pcm("negative full scale", -32768,
                         gw_inmp441_decode_slot_pcm16(negative_full,
                                                      GW_INMP441_DECODE_NORMAL));
    failed += expect_pcm("negative sign extension", -1,
                         gw_inmp441_decode_slot_pcm16(negative_one,
                                                      GW_INMP441_DECODE_NORMAL));
    failed += expect_pcm("swapped halfwords", 0x1234,
                         gw_inmp441_decode_slot_pcm16(swapped_positive,
                                                      GW_INMP441_DECODE_SWAPPED));

    if (gw_inmp441_decode_interleaved_pcm16(stereo_frames,
                                             8u,
                                             0u,
                                             GW_INMP441_DECODE_NORMAL,
                                             pcm,
                                             2u,
                                             &pcm_count) != GW_OK) {
        fprintf(stderr, "left channel decode returned error\n");
        failed++;
    }
    failed += expect_pcm("left frame 0", 0x1234, pcm[0]);
    failed += expect_pcm("left frame 1", -4661, pcm[1]);
    if (pcm_count != 2u) {
        fprintf(stderr, "left channel count: expected 2, got %u\n", (unsigned)pcm_count);
        failed++;
    }

    if (gw_inmp441_decode_interleaved_pcm16(stereo_frames,
                                             8u,
                                             1u,
                                             GW_INMP441_DECODE_NORMAL,
                                             pcm,
                                             2u,
                                             &pcm_count) != GW_OK) {
        fprintf(stderr, "right channel decode returned error\n");
        failed++;
    }
    failed += expect_pcm("right frame 0", 0, pcm[0]);
    failed += expect_pcm("right frame 1", 0, pcm[1]);

    if (gw_inmp441_decode_interleaved_pcm16(stereo_frames,
                                             6u,
                                             0u,
                                             GW_INMP441_DECODE_NORMAL,
                                             pcm,
                                             2u,
                                             &pcm_count) != GW_ERR_INVALID_ARG) {
        fprintf(stderr, "malformed frame length was not rejected\n");
        failed++;
    }
    if (gw_inmp441_decode_interleaved_pcm16(stereo_frames,
                                             8u,
                                             0u,
                                             GW_INMP441_DECODE_NORMAL,
                                             pcm,
                                             1u,
                                             &pcm_count) != GW_ERR_OVERFLOW) {
        fprintf(stderr, "small output buffer was not rejected\n");
        failed++;
    }

    if (failed != 0) {
        return 1;
    }
    puts("INMP441 PCM24 to PCM16 decode: PASS");
    return 0;
}
