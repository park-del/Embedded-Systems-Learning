/**
 ******************************************************************************
 * @file    audio_ring.c
 * @brief   音频历史环形缓冲区
 * @details 维护样本序号与写入位置，按序号读取历史数据并检测覆盖和竞争。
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

#include <stddef.h>

#ifdef GW_HOST_TEST
#define AUDIO_RING_WRITE_BARRIER() ((void)0)
#else
#include "stm32f4xx.h"
#define AUDIO_RING_WRITE_BARRIER() __DSB()
#endif

/* 绑定历史环缓冲区，并初始化写入位置和连续样本序号。 */
gw_status_t audio_ring_init(audio_ring_t *ring,
                            volatile uint8_t *storage,
                            uint32_t capacity_samples)
{
    if ((ring == NULL) || (storage == NULL) || (capacity_samples == 0u) ||
        ((((uintptr_t)storage) & 1u) != 0u)) {
        return GW_ERR_INVALID_ARG;
    }

    ring->storage = storage;
    ring->capacity_samples = capacity_samples;
    ring->version = 0u;
    ring->write_sample_seq = 0u;
    ring->overwrite_samples = 0u;
    ring->write_failures = 0u;
    ring->initialized = 1u;
    return GW_OK;
}

/* 将 PCM 写入历史环，处理物理回绕并累计覆盖量。 */
gw_status_t audio_ring_append(audio_ring_t *ring,
                              const int16_t *pcm,
                              uint32_t sample_count)
{
    uint64_t old_seq;
    uint64_t new_seq;
    uint64_t old_overwritten;
    uint64_t new_overwritten;
    uint32_t index;

    if ((ring == NULL) || (pcm == NULL) || (sample_count == 0u) ||
        (ring->initialized == 0u)) {
        return GW_ERR_INVALID_ARG;
    }
    if (sample_count > ring->capacity_samples) {
        ring->write_failures++;
        return GW_ERR_OVERFLOW;
    }

    old_seq = ring->write_sample_seq;
    new_seq = old_seq + sample_count;
    old_overwritten = (old_seq > ring->capacity_samples)
                          ? (old_seq - ring->capacity_samples) : 0u;
    new_overwritten = (new_seq > ring->capacity_samples)
                          ? (new_seq - ring->capacity_samples) : 0u;

    /* 奇数版本表示写入中；读者复制后复核版本，避免返回被并发覆盖的数据。 */
    ring->version++;
    for (index = 0u; index < sample_count; ++index) {
        uint32_t physical = (uint32_t)((old_seq + index) % ring->capacity_samples);
        uint16_t value = (uint16_t)pcm[index];
        uint8_t low = (uint8_t)(value & 0xFFu);
        uint8_t high = (uint8_t)(value >> 8u);

        ring->storage[physical * 2u] = low;
        AUDIO_RING_WRITE_BARRIER();
        if (ring->storage[physical * 2u] != low) {
            ring->write_failures++;
            ring->version++;
            return GW_ERR_IO;
        }
        ring->storage[physical * 2u + 1u] = high;
        AUDIO_RING_WRITE_BARRIER();
        if (ring->storage[physical * 2u + 1u] != high) {
            ring->write_failures++;
            ring->version++;
            return GW_ERR_IO;
        }
    }
    ring->write_sample_seq = new_seq;
    ring->overwrite_samples += new_overwritten - old_overwritten;
    ring->version++;
    return GW_OK;
}

/* 按绝对样本序号读取，检测已覆盖区间和读写竞争。 */
/* 历史 PCM 读取
 * 绝对样本序号描述采集顺序，环形下标描述 SRAM 中的存放位置。
 * 物理写指针回绕后，仍通过样本序号判断请求区间是否已被覆盖。
 */
gw_status_t audio_ring_read_by_seq(const audio_ring_t *ring,
                                   uint64_t first_seq,
                                   int16_t *destination,
                                   uint32_t sample_count)
{
    uint32_t attempt;

    if ((ring == NULL) || (destination == NULL) || (sample_count == 0u) ||
        (ring->initialized == 0u)) {
        return GW_ERR_INVALID_ARG;
    }
    if (sample_count > ring->capacity_samples) {
        return GW_ERR_OVERFLOW;
    }

    /* 复制前后核对写端状态，读到并发更新时仅有限次重试。 */
    for (attempt = 0u; attempt < 3u; ++attempt) {
        uint32_t version_before = ring->version;
        uint64_t write_seq = ring->write_sample_seq;
        uint64_t oldest_seq = (write_seq > ring->capacity_samples)
                                  ? (write_seq - ring->capacity_samples) : 0u;
        uint32_t index;

        if ((version_before & 1u) != 0u) {
            continue;
        }
        if (first_seq < oldest_seq) {
            return GW_ERR_DATA_LOST;
        }
        if ((first_seq > write_seq) ||
            ((uint64_t)sample_count > (write_seq - first_seq))) {
            return GW_ERR_NOT_READY;
        }
        for (index = 0u; index < sample_count; ++index) {
            uint32_t physical = (uint32_t)((first_seq + index) %
                                            ring->capacity_samples);
            uint16_t value = (uint16_t)ring->storage[physical * 2u] |
                             ((uint16_t)ring->storage[physical * 2u + 1u] << 8u);
            destination[index] = (int16_t)value;
        }
        if ((version_before == ring->version) && ((ring->version & 1u) == 0u)) {
            return GW_OK;
        }
    }
    return GW_ERR_BUSY;
}

/* 读取历史环的写入、覆盖和错误统计。 */
void audio_ring_get_stats(const audio_ring_t *ring, audio_ring_stats_t *stats)
{
    if ((ring == NULL) || (stats == NULL)) {
        return;
    }
    stats->write_sample_seq = ring->write_sample_seq;
    stats->capacity_samples = ring->capacity_samples;
    stats->overwrite_samples = ring->overwrite_samples;
    stats->write_failures = ring->write_failures;
}
