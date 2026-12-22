/**
 ******************************************************************************
 * @file    audio_block_pool.c
 * @brief   固定音频块池
 * @details 管理 PCM 块的申请、所有者移交和归还，统计占用峰值及失败。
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

#include <stddef.h>

#ifndef GW_HOST_TEST
#include "FreeRTOS.h"
#include "task.h"
#define AUDIO_POOL_LOCK() taskENTER_CRITICAL()
#define AUDIO_POOL_UNLOCK() taskEXIT_CRITICAL()
#else
#define AUDIO_POOL_LOCK() ((void)0)
#define AUDIO_POOL_UNLOCK() ((void)0)
#endif

/* 所有权与空闲栈在任务临界区内一并更新，调用者不得从 ISR 访问。 */

static audio_block_t s_blocks[AUDIO_BLOCK_COUNT];
static uint8_t s_free_ids[AUDIO_BLOCK_COUNT];
static uint8_t s_free_count;
static audio_block_pool_stats_t s_stats;

/* 将池内块指针换成索引，供检查所有者和空闲链使用。 */
static int32_t audio_block_index(const audio_block_t *block)
{
    uintptr_t first = (uintptr_t)&s_blocks[0];
    uintptr_t end = (uintptr_t)&s_blocks[AUDIO_BLOCK_COUNT];
    uintptr_t address = (uintptr_t)block;

    if ((block == NULL) || (address < first) || (address >= end) ||
        (((address - first) % sizeof(audio_block_t)) != 0u)) {
        return -1;
    }
    return (int32_t)((address - first) / sizeof(audio_block_t));
}

/* 用调用方缓冲区初始化固定 PCM 块和所有者状态。 */
void audio_block_pool_init(void)
{
    uint32_t index;

    AUDIO_POOL_LOCK();
    s_stats.used = 0u;
    s_stats.peak_used = 0u;
    s_stats.alloc_failures = 0u;
    s_stats.invalid_releases = 0u;
    s_free_count = AUDIO_BLOCK_COUNT;
    for (index = 0u; index < AUDIO_BLOCK_COUNT; ++index) {
        s_blocks[index].block_id = (uint8_t)index;
        s_blocks[index].owner = AUDIO_BLOCK_OWNER_FREE;
        s_blocks[index].generation = 0u;
        s_blocks[index].valid_samples = 0u;
        s_free_ids[index] = (uint8_t)(AUDIO_BLOCK_COUNT - 1u - index);
    }
    AUDIO_POOL_UNLOCK();
}

/* 从固定池取空闲块，池耗尽时立即返回。 */
audio_block_t *audio_block_pool_try_alloc(void)
{
    audio_block_t *block;
    uint8_t id;

    AUDIO_POOL_LOCK();
    if (s_free_count == 0u) {
        s_stats.alloc_failures++;
        AUDIO_POOL_UNLOCK();
        return NULL;
    }
    id = s_free_ids[--s_free_count];
    block = &s_blocks[id];
    block->owner = AUDIO_BLOCK_OWNER_CAPTURE;
    /* 同一块再次分配时递增代数；当前调用方尚未用它校验旧引用。 */
    block->generation++;
    block->valid_samples = 0u;
    s_stats.used++;
    if (s_stats.used > s_stats.peak_used) {
        s_stats.peak_used = s_stats.used;
    }
    AUDIO_POOL_UNLOCK();
    return block;
}

/* 核对当前所有者后移交块所有权。 */
gw_status_t audio_block_pool_set_owner(audio_block_t *block,
                                       audio_block_owner_t expected,
                                       audio_block_owner_t next)
{
    int32_t index = audio_block_index(block);

    if ((index < 0) || (expected == AUDIO_BLOCK_OWNER_FREE) ||
        (next == AUDIO_BLOCK_OWNER_FREE)) {
        return GW_ERR_INVALID_ARG;
    }
    AUDIO_POOL_LOCK();
    if (block->owner != (uint8_t)expected) {
        AUDIO_POOL_UNLOCK();
        return GW_ERR_BUSY;
    }
    block->owner = (uint8_t)next;
    AUDIO_POOL_UNLOCK();
    return GW_OK;
}

/* 核对块归属后归还，避免错误路径重复释放。 */
gw_status_t audio_block_pool_release(audio_block_t *block,
                                     audio_block_owner_t expected)
{
    int32_t index = audio_block_index(block);

    AUDIO_POOL_LOCK();
    if ((index < 0) || (expected == AUDIO_BLOCK_OWNER_FREE) ||
        (index >= (int32_t)AUDIO_BLOCK_COUNT) ||
        (block->owner != (uint8_t)expected) ||
        (s_free_count >= AUDIO_BLOCK_COUNT)) {
        s_stats.invalid_releases++;
        AUDIO_POOL_UNLOCK();
        return GW_ERR_INVALID_ARG;
    }
    block->owner = AUDIO_BLOCK_OWNER_FREE;
    block->valid_samples = 0u;
    s_free_ids[s_free_count++] = (uint8_t)index;
    s_stats.used--;
    AUDIO_POOL_UNLOCK();
    return GW_OK;
}

/* 读取块池峰值和失败统计。 */
void audio_block_pool_get_stats(audio_block_pool_stats_t *stats)
{
    if (stats == NULL) {
        return;
    }
    AUDIO_POOL_LOCK();
    *stats = s_stats;
    AUDIO_POOL_UNLOCK();
}
