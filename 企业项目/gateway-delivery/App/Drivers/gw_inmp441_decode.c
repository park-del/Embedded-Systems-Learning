/**
 ******************************************************************************
 * @file    gw_inmp441_decode.c
 * @brief   I2S 音频槽位解码
 * @details 从半字和交错声道数据提取 PCM16，检查输入长度及解码参数。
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

/* 从一个 I²S 槽位提取有符号 PCM16。 */
int16_t gw_inmp441_decode_slot_pcm16(const uint16_t slot_words[2],
                                     uint8_t decode_variant)
{
    uint32_t raw32;
    int32_t sample24;

    if (slot_words == NULL) {
        return 0;
    }

    if (decode_variant == GW_INMP441_DECODE_NORMAL) {
        raw32 = ((uint32_t)slot_words[0] << 16u) | (uint32_t)slot_words[1];
    } else if (decode_variant == GW_INMP441_DECODE_SWAPPED) {
        raw32 = ((uint32_t)slot_words[1] << 16u) | (uint32_t)slot_words[0];
    } else {
        return 0;
    }

    /* I2S 槽内有效样本为左对齐的 24 位有符号值，再收窄为 PCM16。 */
    sample24 = (int32_t)(raw32 >> 8u);
    if ((sample24 & 0x00800000L) != 0) {
        sample24 |= (int32_t)0xFF000000L;
    }
    return (int16_t)(sample24 >> 8u);
}

/* 从交错声道数据中选取配置槽位并输出 PCM16。 */
gw_status_t gw_inmp441_decode_interleaved_pcm16(const uint16_t *halfwords,
                                                size_t halfword_count,
                                                uint8_t active_slot,
                                                uint8_t decode_variant,
                                                int16_t *pcm,
                                                size_t pcm_capacity,
                                                size_t *pcm_count)
{
    size_t frame_count;
    size_t frame;

    if ((halfwords == NULL) || (pcm == NULL) || (pcm_count == NULL) ||
        (halfword_count == 0u) || ((halfword_count % 4u) != 0u) ||
        (active_slot > 1u) || (decode_variant > GW_INMP441_DECODE_SWAPPED)) {
        return GW_ERR_INVALID_ARG;
    }

    frame_count = halfword_count / 4u;
    if (pcm_capacity < frame_count) {
        return GW_ERR_OVERFLOW;
    }

    for (frame = 0u; frame < frame_count; ++frame) {
        const uint16_t *slot_words = &halfwords[(frame * 4u) +
                                                ((size_t)active_slot * 2u)];
        pcm[frame] = gw_inmp441_decode_slot_pcm16(slot_words, decode_variant);
    }
    *pcm_count = frame_count;
    return GW_OK;
}
