/**
 ******************************************************************************
 * @file    test_v3_protocol.c
 * @brief   V3 协议主机回归
 * @details 检查业务载荷编码、帧往返和非法数据拒绝。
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
#include "gw_v3_protocol.h"
#include "gw_crc.h"
#include "gw_stack_monitor.h"
#include <stdio.h>
#include <string.h>

static int check(int condition, const char *message)
{
    if (!condition) { printf("FAIL %s\n", message); return 1; }
    return 0;
}

int main(void)
{
    uint8_t payload[GW_V3_MAX_PAYLOAD];
    uint8_t frame[GW_V3_MAX_FRAME];
    size_t frame_length = 0u;
    gw_v3_frame_t decoded;
    gw_v3_audio_request_t request = {0x10203040u, 10000u, 16000u, 1u, 1u, 0u};
    gw_v3_run_control_t run = {GW_V3_RUN_ACTION_RESET, GW_V3_TARGET_ALL, 0x1234u};
    gw_v3_run_control_t run_decoded;
    gw_v3_config_t config = {2000u, 100u, 16u, 3u, 250u, 1200u};
    gw_v3_config_t config_decoded;
    uint8_t xyz[12] = {0x00,1,0x00,2,0x00,3,0xFF,0xFF,0xFF,0xFE,0xFF,0xFD};
    gw_v3_vibration_chunk_t vibration = {9u, 1u, 2u, 2u, 0u, xyz};
    gw_v3_vibration_chunk_t vibration_decoded;
    gw_v3_history_data_t history = {0x1122334455667788ULL, 123456u, 2u, 1u, 4u, xyz};
    gw_v3_history_data_t history_decoded;
    gw_v3_alarm_t alarm = {7u, 123u, 2u, 3u, 1u, -20, 100};
    gw_v3_alarm_t alarm_decoded;
    gw_v3_can_data_t can_data = {99u, 0x18FF0102u, 1u, 8u, xyz};
    gw_v3_can_data_t can_decoded;
    gw_v3_ota_chunk_t ota_chunk = {10u, 2u, 500u, 12u, xyz};
    gw_v3_ota_chunk_t ota_chunk_decoded;
    gw_v3_offline_complete_t offline = {2u, 0u, 100u, 101u, 0u};
    gw_v3_offline_complete_t offline_decoded;
    uint16_t payload_length = 0u;
    static const uint8_t golden[] = {
        0xFF,0xFF,0x03,0x01,0x00,0x00,0x00,0x01,0x00,0x00,0x00,0x07,
        0x80,0x09,0x00,0x10,0x10,0x20,0x30,0x40,0x00,0x00,0x27,0x10,
        0x00,0x00,0x3E,0x80,0x01,0x01,0x00,0x00,0x98,0xAC
    };
    int failures = 0;

    gw_v3_diagnostics_t diagnostics = {0}, diagnostics_decoded;
    diagnostics.reset_reason = 17u;
    diagnostics.offline_free_bytes = 123456u;
    diagnostics.stack_warning_words = GW_STACK_WARNING_WORDS;
    diagnostics.stack_critical_words = GW_STACK_CRITICAL_WORDS;
    diagnostics.stack_min_words[0] = 0u;
    diagnostics.stack_min_words[7] = 345u;
    failures += check(gw_v3_diagnostics_encode(&diagnostics, payload, sizeof(payload)) == GW_OK &&
        payload[0] == 0x44 && payload[1] == 0x47 && payload[2] == 1 && payload[3] == 8 &&
        gw_v3_diagnostics_decode(payload, GW_V3_DIAGNOSTICS_SIZE, &diagnostics_decoded) == GW_OK &&
        diagnostics_decoded.offline_free_bytes == 123456u &&
        diagnostics_decoded.stack_min_words[0] == 0u && diagnostics_decoded.stack_min_words[7] == 345u,
        "diagnostics roundtrip and schema");
    failures += check(gw_v3_diagnostics_decode(payload, GW_V3_DIAGNOSTICS_SIZE - 1u, &diagnostics_decoded) != GW_OK,
        "diagnostics truncated rejected");
    payload[2] = 2u;
    failures += check(gw_v3_diagnostics_decode(payload, GW_V3_DIAGNOSTICS_SIZE, &diagnostics_decoded) != GW_OK,
        "diagnostics unknown schema rejected");
    failures += check(gw_stack_severity(129u) == 0u && gw_stack_severity(128u) == 2u &&
        gw_stack_severity(65u) == 2u && gw_stack_severity(64u) == 3u && gw_stack_severity(0u) == 3u,
        "stack warning/error boundaries including exhausted stack");

    failures += check(gw_crc16_ccitt_false("123456789", 9u) == 0x29B1u,
                      "CRC16/CCITT-FALSE vector");
    failures += check(gw_v3_audio_request_encode(&request, payload, sizeof(payload)) == GW_OK,
                      "request encode");
    failures += check(gw_v3_frame_encode(GW_V3_FLAG_ACK_REQUIRED, 1u, 7u,
                                         GW_V3_CMD_AUDIO_REQUEST, payload,
                                         GW_V3_AUDIO_REQUEST_SIZE, frame,
                                         sizeof(frame), &frame_length) == GW_OK,
                      "frame encode");
    failures += check(frame_length == sizeof(golden) &&
                      memcmp(frame, golden, sizeof(golden)) == 0,
                      "C/Python golden vector");
    failures += check(gw_v3_frame_decode(frame, frame_length, &decoded) == GW_OK,
                      "frame decode");
    frame[17] ^= 1u;
    failures += check(gw_v3_frame_decode(frame, frame_length, &decoded) == GW_ERR_CRC,
                      "corruption rejected");

    failures += check(gw_v3_run_control_encode(&run, payload, sizeof(payload)) == GW_OK &&
                      gw_v3_run_control_decode(payload, GW_V3_RUN_CONTROL_SIZE, &run_decoded) == GW_OK &&
                      run_decoded.action == run.action && run_decoded.options == run.options,
                      "run control roundtrip");
    failures += check(gw_v3_config_encode(&config, payload, sizeof(payload)) == GW_OK &&
                      gw_v3_config_decode(payload, GW_V3_CONFIG_SIZE, &config_decoded) == GW_OK &&
                      config_decoded.vibration_odr_hz == 100u &&
                      config_decoded.audio_threshold_pcm == 1200u,
                      "config roundtrip");
    failures += check(gw_v3_vibration_chunk_encode(&vibration, payload, sizeof(payload), &payload_length) == GW_OK &&
                      gw_v3_vibration_chunk_decode(payload, payload_length, &vibration_decoded) == GW_OK &&
                      vibration_decoded.sample_count == 2u &&
                      memcmp(vibration_decoded.xyz_be, xyz, sizeof(xyz)) == 0,
                      "vibration chunk roundtrip");
    failures += check(gw_v3_history_data_encode(&history, payload, sizeof(payload), &payload_length) == GW_OK &&
                      gw_v3_history_data_decode(payload, payload_length, &history_decoded) == GW_OK &&
                      history_decoded.record_id == history.record_id &&
                      history_decoded.data_length == 4u,
                      "history data roundtrip");
    failures += check(gw_v3_alarm_encode(&alarm, payload, sizeof(payload)) == GW_OK &&
                      gw_v3_alarm_decode(payload, GW_V3_ALARM_SIZE, &alarm_decoded) == GW_OK &&
                      alarm_decoded.value == -20,
                      "alarm roundtrip");
    failures += check(gw_v3_can_data_encode(&can_data, payload, sizeof(payload), &payload_length) == GW_OK &&
                      gw_v3_can_data_decode(payload, payload_length, &can_decoded) == GW_OK &&
                      can_decoded.can_id == can_data.can_id && can_decoded.data_length == 8u,
                      "CAN data roundtrip");
    failures += check(gw_v3_ota_chunk_encode(&ota_chunk, payload, sizeof(payload), &payload_length) == GW_OK &&
                      gw_v3_ota_chunk_decode(payload, payload_length, &ota_chunk_decoded) == GW_OK &&
                      ota_chunk_decoded.offset == 500u && ota_chunk_decoded.data_length == 12u,
                      "OTA chunk roundtrip");
    failures += check(gw_v3_offline_complete_encode(&offline, payload, sizeof(payload)) == GW_OK &&
                      gw_v3_offline_complete_decode(payload, GW_V3_OFFLINE_COMPLETE_SIZE, &offline_decoded) == GW_OK &&
                      offline_decoded.next_record_id == 101u,
                      "offline complete roundtrip");

    if (failures == 0) { puts("PASS V3 protocol tests"); return 0; }
    return 1;
}
