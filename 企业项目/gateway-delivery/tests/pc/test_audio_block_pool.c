/**
 ******************************************************************************
 * @file    test_audio_block_pool.c
 * @brief   音频块池主机回归
 * @details 检查块申请、所有权移交、归还和占用统计。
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
#include "audio_block_pool.h"

#include <stdio.h>

int main(void)
{
    audio_block_t *blocks[AUDIO_BLOCK_COUNT];
    audio_block_pool_stats_t stats;

    audio_block_pool_init();
    for (uint32_t i = 0u; i < AUDIO_BLOCK_COUNT; ++i) {
        blocks[i] = audio_block_pool_try_alloc();
        if ((blocks[i] == NULL) || (blocks[i]->owner != AUDIO_BLOCK_OWNER_CAPTURE)) return 1;
    }
    if (audio_block_pool_try_alloc() != NULL) return 1;
    for (uint32_t i = 0u; i < AUDIO_BLOCK_COUNT; ++i) {
        if (audio_block_pool_set_owner(blocks[i], AUDIO_BLOCK_OWNER_CAPTURE,
                                       AUDIO_BLOCK_OWNER_DSP) != GW_OK) return 1;
        if (audio_block_pool_release(blocks[i], AUDIO_BLOCK_OWNER_DSP) != GW_OK) return 1;
    }
    if (audio_block_pool_release(blocks[0], AUDIO_BLOCK_OWNER_DSP) == GW_OK) return 1;
    audio_block_pool_get_stats(&stats);
    if ((stats.used != 0u) || (stats.peak_used != AUDIO_BLOCK_COUNT) ||
        (stats.alloc_failures != 1u) || (stats.invalid_releases != 1u)) return 1;
    puts("audio fixed block pool ownership contract: PASS");
    return 0;
}
