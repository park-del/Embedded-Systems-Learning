/**
 ******************************************************************************
 * @file    test_audio_ring.c
 * @brief   音频历史环主机回归
 * @details 检查顺序读写、环形覆盖及样本范围错误。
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
#include "audio_ring.h"

#include <stdio.h>

static int failed;

static void expect_status(const char *name, gw_status_t expected, gw_status_t actual)
{
    if (expected != actual) {
        fprintf(stderr, "%s expected %d got %d\n", name, expected, actual);
        failed++;
    }
}

int main(void)
{
    volatile uint8_t storage[16] = {0};
    int16_t first[6] = {0, 1, 2, 3, 4, 5};
    int16_t second[6] = {6, 7, 8, 9, 10, 11};
    int16_t output[8] = {0};
    audio_ring_t ring;
    audio_ring_stats_t stats;

    expect_status("init", GW_OK, audio_ring_init(&ring, storage, 8u));
    expect_status("append first", GW_OK, audio_ring_append(&ring, first, 6u));
    expect_status("read first", GW_OK, audio_ring_read_by_seq(&ring, 0u, output, 6u));
    for (int i = 0; i < 6; ++i) {
        if (output[i] != i) failed++;
    }
    expect_status("append wrap", GW_OK, audio_ring_append(&ring, second, 6u));
    expect_status("old overwritten", GW_ERR_DATA_LOST,
                  audio_ring_read_by_seq(&ring, 0u, output, 1u));
    expect_status("cross-tail read", GW_OK,
                  audio_ring_read_by_seq(&ring, 4u, output, 8u));
    for (int i = 0; i < 8; ++i) {
        if (output[i] != (i + 4)) failed++;
    }
    expect_status("future read", GW_ERR_NOT_READY,
                  audio_ring_read_by_seq(&ring, 12u, output, 1u));
    audio_ring_get_stats(&ring, &stats);
    if ((stats.write_sample_seq != 12u) || (stats.overwrite_samples != 4u)) {
        failed++;
    }
    if (failed != 0) return 1;
    puts("audio ring wrap/overwrite contract: PASS");
    return 0;
}
