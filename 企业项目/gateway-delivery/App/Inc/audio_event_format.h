/**
 ******************************************************************************
 * @file    audio_event_format.h
 * @brief   录音持久化描述符格式接口
 * @details 声明类型、参数及调用接口。按固定布局编码录音信息，检查格式标识与 CRC 后恢复描述符。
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
#ifndef AUDIO_EVENT_FORMAT_H
#define AUDIO_EVENT_FORMAT_H

#include "audio_event_recorder.h"
#include "gw_error.h"

#include <stdint.h>

#define AUDIO_EVENT_RECORD_MAGIC          0x44554147UL /* "GAUD" little-endian */
#define AUDIO_EVENT_RECORD_SCHEMA         2u
#define AUDIO_EVENT_RECORD_HEADER_BYTES   128u
#define AUDIO_EVENT_RECORD_COMMIT_MARKER  0xA6410D1FUL

/* 编解码仅处理记录头；PCM 数据 CRC 由调用者单独计算和验证。 */

gw_status_t audio_event_format_encode(uint8_t header[AUDIO_EVENT_RECORD_HEADER_BYTES],
                                      const audio_event_descriptor_t *descriptor,
                                      uint32_t generation);
/* 核对格式与校验值后解码录音描述符。 */
gw_status_t audio_event_format_decode(const uint8_t header[AUDIO_EVENT_RECORD_HEADER_BYTES],
                                      audio_event_descriptor_t *descriptor,
                                      uint32_t *generation);

#endif
