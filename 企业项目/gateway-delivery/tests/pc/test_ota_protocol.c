/**
 ******************************************************************************
 * @file    test_ota_protocol.c
 * @brief   OTA 协议主机回归
 * @details 检查帧、清单、应答、状态和安装控制载荷。
 *          使用约束与原有说明：
 *          OTA V1 帧编解码的边界、伪造与字节序测试。
 *          覆盖设计书 11 章 P1 要求的：0 字节、最后短包、最大长度、CRC 错误、
 *          长度伪造、未知类型、缓冲不足，以及 manifest/ack/status 往返。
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
#include "gw_ota_protocol.h"

#include <stdio.h>
#include <string.h>



static int s_failures;

static void expect_status(const char *label, gw_status_t actual, gw_status_t expected)
{
    if (actual != expected) {
        (void)fprintf(stderr, "%-46s expected=%d actual=%d\n", label, (int)expected, (int)actual);
        s_failures++;
    }
}

static void expect_u32(const char *label, uint32_t actual, uint32_t expected)
{
    if (actual != expected) {
        (void)fprintf(stderr, "%-46s expected=%lu actual=%lu\n",
                      label, (unsigned long)expected, (unsigned long)actual);
        s_failures++;
    }
}

static void test_roundtrip_and_wire_order(void)
{
    uint8_t payload[8] = { 1u, 2u, 3u, 4u, 5u, 6u, 7u, 8u };
    uint8_t frame_buffer[GW_OTA_PROTOCOL_MAX_FRAME];
    size_t frame_length = 0u;
    gw_ota_frame_t frame;

    expect_status("encode data frame",
                  gw_ota_protocol_encode(GW_OTA_CMD_DATA, 0x11223344u, 5u, 1280u,
                                         payload, (uint16_t)sizeof(payload),
                                         frame_buffer, sizeof(frame_buffer), &frame_length),
                  GW_OK);
    expect_u32("frame length", (uint32_t)frame_length,
               GW_OTA_FRAME_OVERHEAD + (uint32_t)sizeof(payload));

    /* 显式校验线上字节序，防止把小端主机布局直接发出去。 */
    expect_u32("magic0", frame_buffer[0], 0xA5u);
    expect_u32("magic1", frame_buffer[1], 0x5Au);
    expect_u32("version", frame_buffer[2], GW_OTA_PROTOCOL_VERSION);
    expect_u32("type", frame_buffer[3], GW_OTA_CMD_DATA);
    expect_u32("transfer_id byte0", frame_buffer[4], 0x11u);
    expect_u32("transfer_id byte3", frame_buffer[7], 0x44u);
    expect_u32("seq byte3", frame_buffer[11], 5u);
    expect_u32("offset byte2", frame_buffer[14], 0x05u);
    expect_u32("payload_len hi", frame_buffer[16], 0x00u);
    expect_u32("payload_len lo", frame_buffer[17], 0x08u);
    expect_u32("payload copied", frame_buffer[18], 1u);

    expect_status("decode data frame",
                  gw_ota_protocol_decode(frame_buffer, frame_length, &frame),
                  GW_OK);
    expect_u32("decoded type", frame.type, GW_OTA_CMD_DATA);
    expect_u32("decoded transfer_id", frame.transfer_id, 0x11223344u);
    expect_u32("decoded seq", frame.seq, 5u);
    expect_u32("decoded offset", frame.offset, 1280u);
    expect_u32("decoded payload_length", frame.payload_length, 8u);
    if ((frame.payload == 0) || (memcmp(frame.payload, payload, sizeof(payload)) != 0)) {
        (void)fprintf(stderr, "decoded payload mismatch\n");
        s_failures++;
    }
}

static void test_zero_and_short_frames(void)
{
    uint8_t frame_buffer[GW_OTA_PROTOCOL_MAX_FRAME];
    uint8_t empty[GW_OTA_PROTOCOL_MAX_FRAME];
    size_t frame_length = 0u;
    gw_ota_frame_t frame;

    /* 0 字节有效载荷是合法帧（如 QUERY），但 0 字节缓冲不是合法帧。 */
    expect_status("encode empty payload",
                  gw_ota_protocol_encode(GW_OTA_CMD_QUERY, 7u, 0u, 0u, 0, 0u,
                                         frame_buffer, sizeof(frame_buffer), &frame_length),
                  GW_OK);
    expect_u32("empty frame length", (uint32_t)frame_length, GW_OTA_FRAME_OVERHEAD);
    expect_status("decode empty frame",
                  gw_ota_protocol_decode(frame_buffer, frame_length, &frame), GW_OK);
    if (frame.payload != 0) {
        (void)fprintf(stderr, "empty frame payload should be NULL\n");
        s_failures++;
    }

    expect_status("decode zero-length", gw_ota_protocol_decode(empty, 0u, &frame),
                  GW_ERR_INVALID_ARG);
    expect_status("decode short frame", gw_ota_protocol_decode(frame_buffer,
                                                               GW_OTA_FRAME_OVERHEAD - 1u, &frame),
                  GW_ERR_INVALID_ARG);
    expect_status("decode null buffer", gw_ota_protocol_decode(0, 32u, &frame),
                  GW_ERR_INVALID_ARG);
    expect_status("decode null out", gw_ota_protocol_decode(frame_buffer, frame_length, 0),
                  GW_ERR_INVALID_ARG);
}

static void test_truncated_and_forged_length(void)
{
    uint8_t payload[16];
    uint8_t frame_buffer[GW_OTA_PROTOCOL_MAX_FRAME];
    size_t frame_length = 0u;
    gw_ota_frame_t frame;

    memset(payload, 0x5Au, sizeof(payload));
    expect_status("encode 16-byte payload",
                  gw_ota_protocol_encode(GW_OTA_CMD_DATA, 1u, 0u, 0u, payload, 16u,
                                         frame_buffer, sizeof(frame_buffer), &frame_length),
                  GW_OK);

    /* 声称 16 字节载荷但只给 15 字节真实长度：长度自洽性检查必须拒绝。 */
    expect_status("decode forged short length",
                  gw_ota_protocol_decode(frame_buffer, frame_length - 1u, &frame),
                  GW_ERR_INVALID_ARG);

    /* 伪造 payload_length 字段为超上限值。 */
    frame_buffer[16] = 0x7Fu;
    frame_buffer[17] = 0xFFu;
    expect_status("decode payload_length over max",
                  gw_ota_protocol_decode(frame_buffer, frame_length, &frame),
                  GW_ERR_OVERFLOW);

    /* 伪造 payload_length 变小，与真实长度不一致。 */
    frame_buffer[16] = 0x00u;
    frame_buffer[17] = 0x04u;
    expect_status("decode payload_length mismatch",
                  gw_ota_protocol_decode(frame_buffer, frame_length, &frame),
                  GW_ERR_INVALID_ARG);
}

static void test_crc_and_header_rejection(void)
{
    uint8_t payload[4] = { 9u, 8u, 7u, 6u };
    uint8_t frame_buffer[GW_OTA_PROTOCOL_MAX_FRAME];
    size_t frame_length = 0u;
    gw_ota_frame_t frame;

    expect_status("encode 4-byte payload",
                  gw_ota_protocol_encode(GW_OTA_CMD_DATA, 3u, 1u, 4u, payload, 4u,
                                         frame_buffer, sizeof(frame_buffer), &frame_length),
                  GW_OK);

    frame_buffer[18] ^= 0x01u;
    expect_status("decode flipped payload byte",
                  gw_ota_protocol_decode(frame_buffer, frame_length, &frame), GW_ERR_CRC);
    frame_buffer[18] ^= 0x01u;

    frame_buffer[4] ^= 0xFFu;
    expect_status("decode flipped header byte",
                  gw_ota_protocol_decode(frame_buffer, frame_length, &frame), GW_ERR_CRC);
    frame_buffer[4] ^= 0xFFu;

    frame_buffer[0] = 0x00u;
    expect_status("decode bad magic",
                  gw_ota_protocol_decode(frame_buffer, frame_length, &frame), GW_ERR_INVALID_ARG);
    frame_buffer[0] = GW_OTA_FRAME_MAGIC_0;

    frame_buffer[2] = 0x02u;
    expect_status("decode unsupported version",
                  gw_ota_protocol_decode(frame_buffer, frame_length, &frame), GW_ERR_UNSUPPORTED);
    frame_buffer[2] = GW_OTA_PROTOCOL_VERSION;

    frame_buffer[3] = 0x77u;
    expect_status("decode unknown type",
                  gw_ota_protocol_decode(frame_buffer, frame_length, &frame), GW_ERR_UNSUPPORTED);
    frame_buffer[3] = GW_OTA_CMD_DATA;

    expect_status("decode recovered",
                  gw_ota_protocol_decode(frame_buffer, frame_length, &frame), GW_OK);
}

static void test_max_payload_and_capacity(void)
{
    static uint8_t payload[GW_OTA_PROTOCOL_MAX_PAYLOAD + 1u];
    static uint8_t frame_buffer[GW_OTA_PROTOCOL_MAX_FRAME];
    size_t frame_length = 0u;
    gw_ota_frame_t frame;

    for (size_t i = 0u; i < sizeof(payload); ++i) {
        payload[i] = (uint8_t)(i & 0xFFu);
    }

    expect_status("encode max payload",
                  gw_ota_protocol_encode(GW_OTA_CMD_DATA, 2u, 0u, 0u, payload,
                                         GW_OTA_PROTOCOL_MAX_PAYLOAD,
                                         frame_buffer, sizeof(frame_buffer), &frame_length),
                  GW_OK);
    expect_u32("max frame length", (uint32_t)frame_length, GW_OTA_PROTOCOL_MAX_FRAME);
    expect_status("decode max payload",
                  gw_ota_protocol_decode(frame_buffer, frame_length, &frame), GW_OK);
    expect_u32("max decoded length", frame.payload_length, GW_OTA_PROTOCOL_MAX_PAYLOAD);

    expect_status("encode payload over max",
                  gw_ota_protocol_encode(GW_OTA_CMD_DATA, 2u, 0u, 0u, payload,
                                         GW_OTA_PROTOCOL_MAX_PAYLOAD + 1u,
                                         frame_buffer, sizeof(frame_buffer), &frame_length),
                  GW_ERR_OVERFLOW);

    expect_status("encode output too small",
                  gw_ota_protocol_encode(GW_OTA_CMD_DATA, 2u, 0u, 0u, payload, 32u,
                                         frame_buffer, GW_OTA_FRAME_OVERHEAD + 31u, &frame_length),
                  GW_ERR_OVERFLOW);
    expect_status("encode null payload with length",
                  gw_ota_protocol_encode(GW_OTA_CMD_DATA, 2u, 0u, 0u, 0, 4u,
                                         frame_buffer, sizeof(frame_buffer), &frame_length),
                  GW_ERR_INVALID_ARG);
    expect_status("encode unknown type",
                  gw_ota_protocol_encode(0x42u, 2u, 0u, 0u, 0, 0u,
                                         frame_buffer, sizeof(frame_buffer), &frame_length),
                  GW_ERR_UNSUPPORTED);

    /* 帧长超过上限的缓冲也必须被拒绝，而不是只信任 payload_length。 */
    expect_status("decode over-long buffer",
                  gw_ota_protocol_decode(frame_buffer, (size_t)GW_OTA_PROTOCOL_MAX_FRAME + 1u,
                                         &frame),
                  GW_ERR_OVERFLOW);
}

static void test_manifest(void)
{
    gw_ota_manifest_t manifest;
    gw_ota_manifest_t decoded;
    uint8_t payload[GW_OTA_MANIFEST_PAYLOAD_SIZE];
    uint16_t payload_length = 0u;

    (void)memset(&manifest, 0, sizeof(manifest));
    (void)strncpy(manifest.device_model, "F407_1", GW_OTA_DEVICE_MODEL_SIZE - 1u);
    manifest.version[0] = 1u;
    manifest.version[1] = 3u;
    manifest.version[2] = 0u;
    manifest.version[3] = 0u;
    manifest.firmware_size = 131072u;
    manifest.chunk_size = 512u;
    manifest.total_chunks = 256u;
    for (uint32_t i = 0u; i < 32u; ++i) {
        manifest.firmware_sha256[i] = (uint8_t)i;
    }
    manifest.firmware_crc32 = 0xDEADBEEFu;

    expect_status("manifest encode",
                  gw_ota_manifest_encode(&manifest, payload, sizeof(payload), &payload_length),
                  GW_OK);
    expect_u32("manifest payload size", payload_length, GW_OTA_MANIFEST_PAYLOAD_SIZE);

    expect_status("manifest decode",
                  gw_ota_manifest_decode(payload, payload_length, &decoded), GW_OK);
    if (strcmp(decoded.device_model, "F407_1") != 0) {
        (void)fprintf(stderr, "manifest device_model mismatch: %s\n", decoded.device_model);
        s_failures++;
    }
    expect_u32("manifest firmware_size", decoded.firmware_size, 131072u);
    expect_u32("manifest chunk_size", decoded.chunk_size, 512u);
    expect_u32("manifest total_chunks", decoded.total_chunks, 256u);
    expect_u32("manifest crc32", decoded.firmware_crc32, 0xDEADBEEFu);
    expect_u32("manifest version minor", decoded.version[1], 3u);

    expect_status("manifest validate ok",
                  gw_ota_manifest_validate(&decoded, "F407_1"), GW_OK);
    expect_status("manifest validate model mismatch",
                  gw_ota_manifest_validate(&decoded, "F407_2"), GW_ERR_UNSUPPORTED);

    expect_status("manifest decode short",
                  gw_ota_manifest_decode(payload, GW_OTA_MANIFEST_PAYLOAD_SIZE - 1u, &decoded),
                  GW_ERR_INVALID_ARG);

    /* 固件超 960 KiB。 */
    decoded.firmware_size = GW_OTA_MAX_FIRMWARE_SIZE + 1u;
    expect_status("manifest validate oversize",
                  gw_ota_manifest_validate(&decoded, 0), GW_ERR_OVERFLOW);
    decoded.firmware_size = 131072u;

    /* total_chunks 与 size/chunk 不自洽。 */
    decoded.total_chunks = 255u;
    expect_status("manifest validate chunk count mismatch",
                  gw_ota_manifest_validate(&decoded, 0), GW_ERR_INVALID_ARG);
    decoded.total_chunks = 256u;

    /* 块大小超出协议上限。 */
    decoded.chunk_size = GW_OTA_MAX_CHUNK_SIZE + 1u;
    expect_status("manifest validate chunk too large",
                  gw_ota_manifest_validate(&decoded, 0), GW_ERR_OVERFLOW);
    decoded.chunk_size = 512u;

    /* 型号缺失。 */
    decoded.device_model[0] = '\0';
    expect_status("manifest validate empty model",
                  gw_ota_manifest_validate(&decoded, 0), GW_ERR_INVALID_ARG);
}

static void test_ack_and_status(void)
{
    gw_ota_ack_t ack;
    gw_ota_ack_t ack_out;
    gw_ota_status_t status;
    gw_ota_status_t status_out;
    uint8_t payload[GW_OTA_STATUS_PAYLOAD_SIZE];
    uint16_t payload_length = 0u;

    ack.transfer_id = 0x01020304u;
    ack.acked_seq = 9u;
    ack.next_expected_seq = 10u;
    ack.committed_offset = 5120u;
    ack.result_code = GW_OTA_RESULT_DUPLICATE;

    expect_status("ack encode",
                  gw_ota_ack_encode(&ack, payload, sizeof(payload), &payload_length), GW_OK);
    expect_u32("ack payload size", payload_length, GW_OTA_ACK_PAYLOAD_SIZE);
    expect_status("ack decode",
                  gw_ota_ack_decode(payload, payload_length, &ack_out), GW_OK);
    expect_u32("ack transfer_id", ack_out.transfer_id, 0x01020304u);
    expect_u32("ack acked_seq", ack_out.acked_seq, 9u);
    expect_u32("ack next_expected_seq", ack_out.next_expected_seq, 10u);
    expect_u32("ack committed_offset", ack_out.committed_offset, 5120u);
    expect_u32("ack result_code", ack_out.result_code, GW_OTA_RESULT_DUPLICATE);

    status.transfer_id = 0x0A0B0C0Du;
    status.phase = GW_OTA_PHASE_READY;
    status.result_code = GW_OTA_RESULT_OK;
    status.committed_offset = 131072u;
    status.firmware_size = 131072u;
    status.image_version = 0x01030000u;

    expect_status("status encode",
                  gw_ota_status_encode(&status, payload, sizeof(payload), &payload_length), GW_OK);
    expect_u32("status payload size", payload_length, GW_OTA_STATUS_PAYLOAD_SIZE);
    expect_status("status decode",
                  gw_ota_status_decode(payload, payload_length, &status_out), GW_OK);
    expect_u32("status phase", status_out.phase, GW_OTA_PHASE_READY);
    expect_u32("status committed", status_out.committed_offset, 131072u);
    expect_u32("status image_version", status_out.image_version, 0x01030000u);

    expect_status("ack decode wrong length",
                  gw_ota_ack_decode(payload, GW_OTA_STATUS_PAYLOAD_SIZE, &ack_out),
                  GW_ERR_INVALID_ARG);
    expect_status("status decode wrong length",
                  gw_ota_status_decode(payload, GW_OTA_ACK_PAYLOAD_SIZE, &status_out),
                  GW_ERR_INVALID_ARG);
}

static void test_install_and_boot_confirm(void)
{
    gw_ota_install_request_t request;
    gw_ota_install_request_t request_out;
    gw_ota_boot_confirm_t confirm;
    gw_ota_boot_confirm_t confirm_out;
    uint8_t payload[GW_OTA_STATUS_PAYLOAD_SIZE];
    uint16_t payload_length = 0u;

    request.image_version = 0x02010000u;
    expect_status("install encode",
                  gw_ota_install_request_encode(&request, payload, sizeof(payload), &payload_length),
                  GW_OK);
    expect_u32("install payload size", payload_length, GW_OTA_INSTALL_PAYLOAD_SIZE);
    expect_u32("install wire order", payload[0], 0x02u);
    expect_status("install decode",
                  gw_ota_install_request_decode(payload, payload_length, &request_out), GW_OK);
    expect_u32("install image_version", request_out.image_version, 0x02010000u);

    /* 长度必须严格相等：多一个字节也拒绝，避免两端协议版本不一致时静默错位。 */
    expect_status("install decode long",
                  gw_ota_install_request_decode(payload, GW_OTA_INSTALL_PAYLOAD_SIZE + 1u,
                                                &request_out),
                  GW_ERR_INVALID_ARG);
    expect_status("install decode short",
                  gw_ota_install_request_decode(payload, GW_OTA_INSTALL_PAYLOAD_SIZE - 1u,
                                                &request_out),
                  GW_ERR_INVALID_ARG);
    expect_status("install encode short capacity",
                  gw_ota_install_request_encode(&request, payload, 1u, &payload_length),
                  GW_ERR_OVERFLOW);

    confirm.image_version = 0x02010000u;
    confirm.trial_attempts = 2u;
    expect_status("boot confirm encode",
                  gw_ota_boot_confirm_encode(&confirm, payload, sizeof(payload), &payload_length),
                  GW_OK);
    expect_u32("boot confirm payload size", payload_length, GW_OTA_BOOT_CONFIRM_PAYLOAD_SIZE);
    expect_status("boot confirm decode",
                  gw_ota_boot_confirm_decode(payload, payload_length, &confirm_out), GW_OK);
    expect_u32("boot confirm image_version", confirm_out.image_version, 0x02010000u);
    expect_u32("boot confirm trial_attempts", confirm_out.trial_attempts, 2u);
    expect_status("boot confirm decode wrong length",
                  gw_ota_boot_confirm_decode(payload, GW_OTA_BOOT_CONFIRM_PAYLOAD_SIZE - 1u,
                                             &confirm_out),
                  GW_ERR_INVALID_ARG);
}

static void test_command_validity(void)
{
    expect_u32("cmd START valid", gw_ota_command_is_valid(GW_OTA_CMD_START), 1u);
    expect_u32("cmd DATA valid", gw_ota_command_is_valid(GW_OTA_CMD_DATA), 1u);
    expect_u32("cmd FINISH valid", gw_ota_command_is_valid(GW_OTA_CMD_FINISH), 1u);
    expect_u32("cmd CANCEL valid", gw_ota_command_is_valid(GW_OTA_CMD_CANCEL), 1u);
    expect_u32("cmd QUERY valid", gw_ota_command_is_valid(GW_OTA_CMD_QUERY), 1u);
    expect_u32("cmd INSTALL valid", gw_ota_command_is_valid(GW_OTA_CMD_INSTALL), 1u);
    expect_u32("cmd ACK valid", gw_ota_command_is_valid(GW_OTA_CMD_ACK), 1u);
    expect_u32("cmd STATUS valid", gw_ota_command_is_valid(GW_OTA_CMD_STATUS), 1u);
    expect_u32("cmd BOOT_CONFIRM valid", gw_ota_command_is_valid(GW_OTA_CMD_BOOT_CONFIRM), 1u);
    expect_u32("cmd 0x00 invalid", gw_ota_command_is_valid(0x00u), 0u);
    expect_u32("cmd 0x07 invalid", gw_ota_command_is_valid(0x07u), 0u);
    expect_u32("cmd 0x0F invalid", gw_ota_command_is_valid(0x0Fu), 0u);
    expect_u32("cmd 0x80 invalid", gw_ota_command_is_valid(0x80u), 0u);
    expect_u32("cmd 0xFF invalid", gw_ota_command_is_valid(0xFFu), 0u);
}

int main(void)
{
    test_roundtrip_and_wire_order();
    test_zero_and_short_frames();
    test_truncated_and_forged_length();
    test_crc_and_header_rejection();
    test_max_payload_and_capacity();
    test_manifest();
    test_ack_and_status();
    test_install_and_boot_confirm();
    test_command_validity();

    if (s_failures != 0) {
        return 1;
    }
    (void)puts("OTA V1 frame codec and metadata: PASS");
    return 0;
}
