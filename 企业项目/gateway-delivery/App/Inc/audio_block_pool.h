/**
 ******************************************************************************
 * @file    audio_block_pool.h
 * @brief   固定音频块池接口
 * @details 声明类型、参数及调用接口。管理 PCM 块的申请、所有者移交和归还，统计占用峰值及失败。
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
#ifndef AUDIO_BLOCK_POOL_H
#define AUDIO_BLOCK_POOL_H

#include "gw_error.h"

#include <stdint.h>

#define AUDIO_BLOCK_COUNT 16u
#define AUDIO_BLOCK_SAMPLES 256u

/* 固定块池在任务上下文使用；释放时必须传入当前所有者。 */

typedef enum {
    AUDIO_BLOCK_OWNER_FREE = 0,
    AUDIO_BLOCK_OWNER_CAPTURE,
    AUDIO_BLOCK_OWNER_DSP
} audio_block_owner_t;

typedef struct {
    int16_t pcm[AUDIO_BLOCK_SAMPLES];
    uint32_t sequence;
    uint32_t timestamp_ms;
    uint16_t valid_samples;
    uint16_t generation;
    uint8_t block_id;
    uint8_t owner;
} audio_block_t;

typedef struct {
    uint32_t used;
    uint32_t peak_used;
    uint32_t alloc_failures;
    uint32_t invalid_releases;
} audio_block_pool_stats_t;

/* 用调用方缓冲区初始化固定 PCM 块和所有者状态。 */
void audio_block_pool_init(void);
/* 从固定池取空闲块，池耗尽时立即返回。 */
audio_block_t *audio_block_pool_try_alloc(void);
/* 核对当前所有者后移交块所有权。 */
gw_status_t audio_block_pool_set_owner(audio_block_t *block,
                                       audio_block_owner_t expected,
                                       audio_block_owner_t next);
/* 核对块归属后归还，避免错误路径重复释放。 */
gw_status_t audio_block_pool_release(audio_block_t *block,
                                     audio_block_owner_t expected);
/* 读取块池峰值和失败统计。 */
void audio_block_pool_get_stats(audio_block_pool_stats_t *stats);

#endif
