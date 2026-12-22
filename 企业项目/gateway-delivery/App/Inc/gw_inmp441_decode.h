/**
 ******************************************************************************
 * @file    gw_inmp441_decode.h
 * @brief   I2S 音频槽位解码接口
 * @details 声明类型、参数及调用接口。从半字和交错声道数据提取 PCM16，检查输入长度及解码参数。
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
#ifndef GW_INMP441_DECODE_H
#define GW_INMP441_DECODE_H

/* INMP441 32-bit I2S 槽位解码，不依赖 HAL/FreeRTOS。
 * 24-bit 有符号样本位于 bit31..bit8；16-bit DMA 每槽提供两个 halfword。
 * 解码处理 halfword 顺序、符号扩展和左右槽选择。
 */

#include "gw_error.h"

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define GW_INMP441_DECODE_NORMAL  0u
#define GW_INMP441_DECODE_SWAPPED 1u

/* 从一个 I²S 槽位提取有符号 PCM16。 */
int16_t gw_inmp441_decode_slot_pcm16(const uint16_t slot_words[2],
                                     uint8_t decode_variant);

/* 从交错声道数据中选取配置槽位并输出 PCM16。 */
gw_status_t gw_inmp441_decode_interleaved_pcm16(const uint16_t *halfwords,
                                                size_t halfword_count,
                                                uint8_t active_slot,
                                                uint8_t decode_variant,
                                                int16_t *pcm,
                                                size_t pcm_capacity,
                                                size_t *pcm_count);

#ifdef __cplusplus
}
#endif

#endif
