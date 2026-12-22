/**
 ******************************************************************************
 * @file    audio_event_store.h
 * @brief   录音 NOR 持久化接口
 * @details 声明类型、参数及调用接口。写入并校验 PCM 和描述符，提供恢复读取与已上传标记接口。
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
#ifndef AUDIO_EVENT_STORE_H
#define AUDIO_EVENT_STORE_H

#include "audio_event_format.h"
#include "gw_spi_nor.h"

#include <stdint.h>

typedef void (*audio_event_store_progress_fn)(void *context);

/* NOR 写入涉及擦除和读回校验，须由持有 Flash 访问权的任务调用。 */

gw_status_t audio_event_store_persist(gw_spi_nor_t *nor,
                                      const audio_event_descriptor_t *descriptor,
                                      const volatile uint8_t *snapshot,
                                      uint32_t generation,
                                      audio_event_store_progress_fn progress,
                                      void *progress_context);
/* 从 NOR 读取并解析录音描述符。 */
gw_status_t audio_event_store_read_header(gw_spi_nor_t *nor,
                                          audio_event_descriptor_t *descriptor,
                                          uint32_t *generation);
/* 按录音 PCM 偏移读取持久化数据。 */
gw_status_t audio_event_store_read_pcm(gw_spi_nor_t *nor,
                                       const audio_event_descriptor_t *descriptor,
                                       volatile uint8_t *snapshot,
                                       audio_event_store_progress_fn progress,
                                       void *progress_context);
/* 修改 NOR 中的已上传标记。 */
gw_status_t audio_event_store_mark_uploaded(gw_spi_nor_t *nor,
                                            uint32_t event_id,
                                            uint32_t upload_cursor);

#endif
