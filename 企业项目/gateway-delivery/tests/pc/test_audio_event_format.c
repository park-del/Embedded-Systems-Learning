/**
 ******************************************************************************
 * @file    test_audio_event_format.c
 * @brief   录音描述符格式主机回归
 * @details 检查序列化往返、格式错误和校验拒绝。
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
#include "audio_event_format.h"

#include <stdio.h>
#include <string.h>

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
    uint8_t header[AUDIO_EVENT_RECORD_HEADER_BYTES];
    audio_event_descriptor_t input;
    audio_event_descriptor_t output;
    uint32_t generation = 0u;

    memset(&input, 0, sizeof(input));
    memset(&output, 0, sizeof(output));
    input.event_id = 17u;
    input.trigger_timestamp_ms = 123456u;
    input.first_sample_seq = 0x0000000100000020ULL;
    input.trigger_sample_seq = input.first_sample_seq + AUDIO_EVENT_PRE_SAMPLES;
    input.sample_rate_hz = AUDIO_EVENT_SAMPLE_RATE_HZ;
    input.sample_count = AUDIO_EVENT_TOTAL_SAMPLES;
    input.data_crc32 = 0x1234ABCDu;

    expect_status("encode", GW_OK,
                  audio_event_format_encode(header, &input, 9u));
    expect_status("decode", GW_OK,
                  audio_event_format_decode(header, &output, &generation));
    if ((generation != 9u) || (memcmp(&input, &output, sizeof(input)) != 0)) {
        failed++;
    }

    header[20] ^= 0x01u;
    expect_status("header crc", GW_ERR_CRC,
                  audio_event_format_decode(header, &output, &generation));
    header[20] ^= 0x01u;
    header[8] = 0xFFu;
    expect_status("missing commit", GW_ERR_NOT_READY,
                  audio_event_format_decode(header, &output, &generation));

    if (failed != 0) return 1;
    puts("audio event header/commit/CRC contract: PASS");
    return 0;
}
