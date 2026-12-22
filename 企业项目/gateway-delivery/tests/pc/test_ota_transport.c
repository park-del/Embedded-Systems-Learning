/**
 ******************************************************************************
 * @file    test_ota_transport.c
 * @brief   OTA 传输主机回归
 * @details 模拟发布端和存储操作，检查命令分派与应答。
 *          使用约束与原有说明：
 *          OTA 传输胶水层的端到端（PC 内存后端）测试。
 *          用内存假 Flash + 抓包式 publish 回调，完整跑通
 *          "下行原始 MQTT 载荷 -> 会话状态机 -> 上行 ACK/STATUS 帧" 这条链路，
 *          并覆盖坏帧、无关载荷、主题不匹配、方向错误帧、发送失败等分支。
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
#include "gw_ota_transport.h"
#include "gw_ota_protocol.h"
#include "gw_sha256.h"
#include "gw_crc.h"

#include <stdio.h>
#include <string.h>



#define CAPTURE_MAX 16u
#define FAKE_IMAGE_CAPACITY 8192u
#define TEST_FIRMWARE_SIZE 3000u
#define TEST_CHUNK_SIZE 1024u
#define TEST_TOTAL_CHUNKS 3u
#define TEST_TRANSFER_ID 0x00ABCDEFu
#define TEST_DEVICE_MODEL "F407_1"
#define TEST_TOPIC "gateway/F407_1/ota/down"

static int s_failures;

/* ---------------- 内存假 Flash ---------------- */

typedef struct
{
    uint8_t image[FAKE_IMAGE_CAPACITY];
    uint32_t erase_calls;
    uint32_t write_calls;
} fake_storage_t;

static gw_status_t fake_erase(void *context, uint32_t image_size)
{
    fake_storage_t *fake = (fake_storage_t *)context;

    if (image_size > FAKE_IMAGE_CAPACITY) {
        return GW_ERR_OVERFLOW;
    }
    (void)memset(fake->image, 0xFF, image_size);
    fake->erase_calls++;
    return GW_OK;
}

static gw_status_t fake_write(void *context, uint32_t offset, const uint8_t *data, uint32_t length)
{
    fake_storage_t *fake = (fake_storage_t *)context;

    if ((offset + length) > FAKE_IMAGE_CAPACITY) {
        return GW_ERR_OVERFLOW;
    }
    (void)memcpy(&fake->image[offset], data, length);
    /* 存储后端必须自己做读回校验，ACK 才能代表"确实写进去了"。 */
    if (memcmp(&fake->image[offset], data, length) != 0) {
        return GW_ERR_IO;
    }
    fake->write_calls++;
    return GW_OK;
}

static gw_status_t fake_read(void *context, uint32_t offset, uint8_t *data, uint32_t length)
{
    fake_storage_t *fake = (fake_storage_t *)context;

    if ((offset + length) > FAKE_IMAGE_CAPACITY) {
        return GW_ERR_OVERFLOW;
    }
    (void)memcpy(data, &fake->image[offset], length);
    return GW_OK;
}

static gw_status_t fake_commit(void *context,
                               uint32_t next_expected_seq,
                               uint32_t committed_offset,
                               const gw_ota_manifest_t *manifest)
{
    (void)context;
    (void)next_expected_seq;
    (void)committed_offset;
    (void)manifest;
    return GW_OK;
}

/* ---------------- 抓包式 publish ---------------- */

typedef struct
{
    uint32_t count;
    uint32_t length[CAPTURE_MAX];
    uint8_t frame[CAPTURE_MAX][GW_OTA_PROTOCOL_MAX_FRAME];
    uint32_t fail_next;
    uint32_t publish_calls;
} capture_t;

static capture_t s_capture;

static gw_status_t capture_publish(void *context, const uint8_t *frame, uint32_t frame_length)
{
    capture_t *capture = (capture_t *)context;

    capture->publish_calls++;
    if (capture->fail_next != 0u) {
        capture->fail_next--;
        return GW_ERR_IO;
    }
    if ((capture->count >= CAPTURE_MAX) || (frame_length > GW_OTA_PROTOCOL_MAX_FRAME)) {
        return GW_ERR_OVERFLOW;
    }

    (void)memcpy(capture->frame[capture->count], frame, frame_length);
    capture->length[capture->count] = frame_length;
    capture->count++;
    return GW_OK;
}

static void capture_reset(void)
{
    (void)memset(&s_capture, 0, sizeof(s_capture));
}

/* ---------------- 断言辅助 ---------------- */

static void expect_u32(const char *label, uint32_t actual, uint32_t expected)
{
    if (actual != expected) {
        (void)fprintf(stderr, "%-52s expected=%lu actual=%lu\n",
                      label, (unsigned long)expected, (unsigned long)actual);
        s_failures++;
    }
}

static void expect_status(const char *label, gw_status_t actual, gw_status_t expected)
{
    if (actual != expected) {
        (void)fprintf(stderr, "%-52s expected=%d actual=%d\n", label, (int)expected, (int)actual);
        s_failures++;
    }
}

/* ---------------- 公共装置 ---------------- */

static fake_storage_t s_fake;
static gw_ota_manager_t s_manager;
static gw_ota_transport_t s_transport;

static void transport_setup(void)
{
    gw_ota_storage_ops_t ops;

    capture_reset();
    (void)memset(&s_fake, 0, sizeof(s_fake));

    ops.context = &s_fake;
    ops.erase = fake_erase;
    ops.write = fake_write;
    ops.read = fake_read;
    ops.commit_progress = fake_commit;

    (void)gw_ota_manager_init(&s_manager, &ops);
    gw_ota_transport_init(&s_transport, &s_manager, capture_publish, &s_capture);
}

static void build_image(uint8_t *image, uint32_t size)
{
    for (uint32_t i = 0u; i < size; ++i) {
        image[i] = (uint8_t)((i * 7u + 3u) & 0xFFu);
    }
}

static void build_manifest(gw_ota_manifest_t *manifest, const uint8_t *image, uint32_t size)
{
    gw_sha256_ctx_t ctx;

    (void)memset(manifest, 0, sizeof(*manifest));
    (void)strncpy(manifest->device_model, TEST_DEVICE_MODEL, GW_OTA_DEVICE_MODEL_SIZE - 1u);
    manifest->version[0] = 1u;
    manifest->version[1] = 2u;
    manifest->version[2] = 3u;
    manifest->version[3] = 4u;
    manifest->firmware_size = size;
    manifest->chunk_size = (uint16_t)TEST_CHUNK_SIZE;
    manifest->total_chunks = (size + TEST_CHUNK_SIZE - 1u) / TEST_CHUNK_SIZE;
    manifest->firmware_crc32 = gw_crc32(image, size);
    gw_sha256_init(&ctx);
    gw_sha256_update(&ctx, image, size);
    gw_sha256_finalize(&ctx, manifest->firmware_sha256);
}

/** 组一条下行帧到给定缓冲，返回帧长。 */
static uint32_t build_frame(uint8_t type,
                            uint32_t transfer_id,
                            uint32_t seq,
                            uint32_t offset,
                            const uint8_t *payload,
                            uint16_t payload_length,
                            uint8_t *output,
                            size_t capacity)
{
    size_t frame_length = 0u;

    if (gw_ota_protocol_encode(type, transfer_id, seq, offset, payload, payload_length,
                               output, capacity, &frame_length) != GW_OK) {
        return 0u;
    }
    return (uint32_t)frame_length;
}

/** 解码抓到的第 index 帧，并断言它是 ACK。 */
static gw_ota_ack_t decode_captured_ack(uint32_t index, const char *label)
{
    gw_ota_frame_t frame;
    gw_ota_ack_t ack;

    (void)memset(&ack, 0, sizeof(ack));
    expect_u32(label, (index < s_capture.count) ? 1u : 0u, 1u);
    if (index >= s_capture.count) {
        return ack;
    }

    expect_status(label, gw_ota_protocol_decode(s_capture.frame[index],
                                                s_capture.length[index],
                                                &frame),
                  GW_OK);
    expect_u32(label, frame.type, GW_OTA_CMD_ACK);
    expect_status(label, gw_ota_ack_decode(frame.payload, frame.payload_length, &ack), GW_OK);
    return ack;
}

/* ---------------- 1. 全流程 ---------------- */

static void test_full_download_flow(void)
{
    uint8_t image[TEST_FIRMWARE_SIZE];
    gw_ota_manifest_t manifest;
    uint8_t manifest_payload[GW_OTA_MANIFEST_PAYLOAD_SIZE];
    uint16_t manifest_length = 0u;
    uint8_t frame_buffer[GW_OTA_PROTOCOL_MAX_FRAME];
    uint32_t frame_length;
    gw_ota_ack_t ack;
    uint32_t offset = 0u;

    transport_setup();
    build_image(image, TEST_FIRMWARE_SIZE);
    build_manifest(&manifest, image, TEST_FIRMWARE_SIZE);

    /* START */
    expect_status("manifest encode",
                  gw_ota_manifest_encode(&manifest, manifest_payload,
                                         sizeof(manifest_payload), &manifest_length),
                  GW_OK);
    frame_length = build_frame(GW_OTA_CMD_START, TEST_TRANSFER_ID, 0u, 0u,
                               manifest_payload, manifest_length,
                               frame_buffer, sizeof(frame_buffer));
    expect_u32("start frame built", (frame_length > 0u) ? 1u : 0u, 1u);
    expect_status("start handled",
                  gw_ota_transport_handle_payload(&s_transport, frame_buffer, frame_length),
                  GW_OK);
    expect_u32("start response count", s_capture.count, 1u);
    ack = decode_captured_ack(0u, "start ack");
    expect_u32("start ack result", ack.result_code, GW_OTA_RESULT_OK);
    expect_u32("start ack next seq", ack.next_expected_seq, 0u);
    expect_u32("start ack transfer", ack.transfer_id, TEST_TRANSFER_ID);
    expect_u32("start erased staging", s_fake.erase_calls, 1u);

    /* DATA x3 */
    for (uint32_t seq = 0u; seq < TEST_TOTAL_CHUNKS; ++seq) {
        uint32_t remaining = TEST_FIRMWARE_SIZE - offset;
        uint16_t chunk = (uint16_t)((remaining > TEST_CHUNK_SIZE) ? TEST_CHUNK_SIZE : remaining);

        capture_reset();
        frame_length = build_frame(GW_OTA_CMD_DATA, TEST_TRANSFER_ID, seq, offset,
                                   &image[offset], chunk, frame_buffer, sizeof(frame_buffer));
        expect_u32("data frame built", (frame_length > 0u) ? 1u : 0u, 1u);
        expect_status("data handled",
                      gw_ota_transport_handle_payload(&s_transport, frame_buffer, frame_length),
                      GW_OK);
        expect_u32("data response count", s_capture.count, 1u);
        ack = decode_captured_ack(0u, "data ack");
        expect_u32("data ack result", ack.result_code, GW_OTA_RESULT_OK);
        expect_u32("data ack acked seq", ack.acked_seq, seq);
        expect_u32("data ack next seq", ack.next_expected_seq, seq + 1u);
        expect_u32("data ack committed offset", ack.committed_offset, offset + chunk);

        offset += chunk;
    }
    expect_u32("all chunks written", s_fake.write_calls, TEST_TOTAL_CHUNKS);
    expect_u32("staged image matches",
               (memcmp(s_fake.image, image, TEST_FIRMWARE_SIZE) == 0) ? 1u : 0u, 1u);

    /* FINISH */
    capture_reset();
    frame_length = build_frame(GW_OTA_CMD_FINISH, TEST_TRANSFER_ID, TEST_TOTAL_CHUNKS,
                               TEST_FIRMWARE_SIZE, 0, 0u, frame_buffer, sizeof(frame_buffer));
    expect_status("finish handled",
                  gw_ota_transport_handle_payload(&s_transport, frame_buffer, frame_length),
                  GW_OK);
    ack = decode_captured_ack(0u, "finish ack");
    expect_u32("finish ack result", ack.result_code, GW_OTA_RESULT_OK);
    expect_u32("finish phase ready", gw_ota_manager_get_phase(&s_manager), GW_OTA_PHASE_READY);
}

/* ---------------- 2. CRC 损坏帧 ---------------- */

static void test_corrupt_frame_reports_bad_frame(void)
{
    uint8_t frame_buffer[64];
    gw_ota_ack_t ack;

    transport_setup();

    frame_buffer[0] = GW_OTA_FRAME_MAGIC_0;
    frame_buffer[1] = GW_OTA_FRAME_MAGIC_1;
    frame_buffer[2] = GW_OTA_PROTOCOL_VERSION;
    frame_buffer[3] = GW_OTA_CMD_DATA;
    /* transfer_id = 0x00ABCDEF，其余字段随意，CRC 故意错。 */
    frame_buffer[4] = 0x00u;
    frame_buffer[5] = 0xABu;
    frame_buffer[6] = 0xCDu;
    frame_buffer[7] = 0xEFu;
    (void)memset(&frame_buffer[8], 0, 14u);

    expect_status("corrupt handled",
                  gw_ota_transport_handle_payload(&s_transport, frame_buffer,
                                                  GW_OTA_FRAME_HEADER_SIZE),
                  GW_OK);

    expect_u32("corrupt response count", s_capture.count, 1u);
    ack = decode_captured_ack(0u, "corrupt ack");
    expect_u32("corrupt ack result", ack.result_code, GW_OTA_RESULT_NACK_BAD_FRAME);
    expect_u32("corrupt ack transfer preserved", ack.transfer_id, TEST_TRANSFER_ID);

    /* 帧头被截断时无法取 transfer_id，此时回 0 而不是越界读取。 */
    capture_reset();
    expect_status("short handled",
                  gw_ota_transport_handle_payload(&s_transport, frame_buffer, 6u),
                  GW_OK);
    expect_u32("short no response", s_capture.count, 0u);
    /* 前一条 CRC 失败也算 invalid，因此这里是 2 而不是 1。 */
    expect_u32("short counted invalid", s_transport.stats.frames_invalid, 2u);
    expect_u32("bad frame not counted as processed", s_transport.stats.frames_in, 0u);
}

/* ---------------- 3. 无关载荷与方向错误帧 ---------------- */

static void test_irrelevant_payload_silent(void)
{
    const uint8_t json[] = "{\"cmd\":\"audio_capture\",\"capture_id\":\"abc\"}";
    uint8_t frame_buffer[GW_OTA_PROTOCOL_MAX_FRAME];
    uint32_t frame_length;

    transport_setup();

    /* JSON 文本命令不应该被当成 OTA 帧，也不应该触发回包。 */
    expect_status("json handled",
                  gw_ota_transport_handle_payload(&s_transport, json,
                                                  (uint32_t)sizeof(json) - 1u),
                  GW_OK);
    expect_u32("json no response", s_capture.count, 0u);

    /* 空载荷。 */
    expect_status("empty handled", gw_ota_transport_handle_payload(&s_transport, 0, 0u), GW_OK);
    expect_u32("empty no response", s_capture.count, 0u);

    /* 下行动作方向错误的 MCU->PC 帧：必须静默丢弃，避免回环。 */
    frame_length = build_frame(GW_OTA_CMD_ACK, TEST_TRANSFER_ID, 0u, 0u, 0, 0u,
                               frame_buffer, sizeof(frame_buffer));
    expect_status("downlink ack handled",
                  gw_ota_transport_handle_payload(&s_transport, frame_buffer, frame_length),
                  GW_OK);
    expect_u32("downlink ack no response", s_capture.count, 0u);

    frame_length = build_frame(GW_OTA_CMD_STATUS, TEST_TRANSFER_ID, 0u, 0u, 0, 0u,
                               frame_buffer, sizeof(frame_buffer));
    expect_status("downlink status handled",
                  gw_ota_transport_handle_payload(&s_transport, frame_buffer, frame_length),
                  GW_OK);
    expect_u32("downlink status no response", s_capture.count, 0u);

    /* JSON 文本、空载荷各算一次非法；两帧方向错误的上行帧也各算一次。 */
    expect_u32("irrelevant invalid count", s_transport.stats.frames_invalid, 4u);
    expect_u32("irrelevant no frames in", s_transport.stats.frames_in, 0u);
}

/* ---------------- 4. QUERY -> STATUS ---------------- */

static void test_query_publishes_status(void)
{
    uint8_t frame_buffer[GW_OTA_PROTOCOL_MAX_FRAME];
    uint32_t frame_length;
    gw_ota_frame_t frame;
    gw_ota_status_t status_report;

    transport_setup();

    frame_length = build_frame(GW_OTA_CMD_QUERY, TEST_TRANSFER_ID, 0u, 0u, 0, 0u,
                               frame_buffer, sizeof(frame_buffer));
    expect_status("query handled",
                  gw_ota_transport_handle_payload(&s_transport, frame_buffer, frame_length),
                  GW_OK);

    expect_u32("query response count", s_capture.count, 1u);
    expect_status("query response decode",
                  gw_ota_protocol_decode(s_capture.frame[0], s_capture.length[0], &frame),
                  GW_OK);
    expect_u32("query response type", frame.type, GW_OTA_CMD_STATUS);
    expect_status("query status decode",
                  gw_ota_status_decode(frame.payload, frame.payload_length, &status_report),
                  GW_OK);
    expect_u32("query status phase", status_report.phase, GW_OTA_PHASE_EMPTY);

    /* 主动上报也要能工作。 */
    capture_reset();
    expect_status("publish status", gw_ota_transport_publish_status(&s_transport), GW_OK);
    expect_u32("publish status count", s_capture.count, 1u);
}

/* ---------------- 5. 主题路由 ---------------- */

static void test_topic_routing(void)
{
    uint8_t frame_buffer[GW_OTA_PROTOCOL_MAX_FRAME];
    uint32_t frame_length;

    transport_setup();

    frame_length = build_frame(GW_OTA_CMD_QUERY, TEST_TRANSFER_ID, 0u, 0u, 0u, 0u,
                               frame_buffer, sizeof(frame_buffer));

    expect_status("wrong topic ignored",
                  gw_ota_transport_handle_message(&s_transport,
                                                  "gateway/F407_1/audio/cmd",
                                                  frame_buffer, frame_length,
                                                  TEST_TOPIC),
                  GW_OK);
    expect_u32("wrong topic no response", s_capture.count, 0u);
    expect_u32("wrong topic counter", s_transport.stats.wrong_topic, 1u);

    expect_status("right topic accepted",
                  gw_ota_transport_handle_message(&s_transport, TEST_TOPIC,
                                                  frame_buffer, frame_length,
                                                  TEST_TOPIC),
                  GW_OK);
    expect_u32("right topic response", s_capture.count, 1u);
}

/* ---------------- 6. DATA 早于 START ---------------- */

static void test_data_before_start(void)
{
    uint8_t frame_buffer[GW_OTA_PROTOCOL_MAX_FRAME];
    uint32_t frame_length;
    gw_ota_ack_t ack;

    transport_setup();

    frame_length = build_frame(GW_OTA_CMD_DATA, TEST_TRANSFER_ID, 0u, 0u,
                               (const uint8_t *)"ABCD", 4u, frame_buffer, sizeof(frame_buffer));
    expect_status("orphan data handled",
                  gw_ota_transport_handle_payload(&s_transport, frame_buffer, frame_length),
                  GW_OK);

    ack = decode_captured_ack(0u, "orphan data ack");
    expect_u32("orphan data result", ack.result_code, GW_OTA_RESULT_NACK_STATE);
}

/* ---------------- 7. 最大帧长度 ---------------- */

static void test_max_payload_frame(void)
{
    uint8_t image[FAKE_IMAGE_CAPACITY];
    gw_ota_manifest_t manifest;
    uint8_t manifest_payload[GW_OTA_MANIFEST_PAYLOAD_SIZE];
    uint16_t manifest_length = 0u;
    uint8_t frame_buffer[GW_OTA_PROTOCOL_MAX_FRAME];
    uint32_t frame_length;
    gw_ota_ack_t ack;

    transport_setup();
    build_image(image, FAKE_IMAGE_CAPACITY);
    build_manifest(&manifest, image, FAKE_IMAGE_CAPACITY);
    manifest.chunk_size = (uint16_t)GW_OTA_PROTOCOL_MAX_PAYLOAD;

    (void)gw_ota_manifest_encode(&manifest, manifest_payload, sizeof(manifest_payload),
                                &manifest_length);
    frame_length = build_frame(GW_OTA_CMD_START, TEST_TRANSFER_ID, 0u, 0u,
                               manifest_payload, manifest_length,
                               frame_buffer, sizeof(frame_buffer));
    (void)gw_ota_transport_handle_payload(&s_transport, frame_buffer, frame_length);

    capture_reset();
    frame_length = build_frame(GW_OTA_CMD_DATA, TEST_TRANSFER_ID, 0u, 0u,
                               image, (uint16_t)GW_OTA_PROTOCOL_MAX_PAYLOAD,
                               frame_buffer, sizeof(frame_buffer));
    expect_u32("max frame length",
               frame_length, GW_OTA_FRAME_OVERHEAD + GW_OTA_PROTOCOL_MAX_PAYLOAD);
    expect_status("max frame handled",
                  gw_ota_transport_handle_payload(&s_transport, frame_buffer, frame_length),
                  GW_OK);

    expect_u32("max frame response", s_capture.count, 1u);
    ack = decode_captured_ack(0u, "max frame ack");
    expect_u32("max frame result", ack.result_code, GW_OTA_RESULT_OK);
    expect_u32("max frame committed", ack.committed_offset, GW_OTA_PROTOCOL_MAX_PAYLOAD);
}

/* ---------------- 8. 上行发送失败只计数 ---------------- */

static void test_publish_failure_counted(void)
{
    uint8_t frame_buffer[GW_OTA_PROTOCOL_MAX_FRAME];
    uint32_t frame_length;

    transport_setup();

    frame_length = build_frame(GW_OTA_CMD_QUERY, TEST_TRANSFER_ID, 0u, 0u, 0u, 0u,
                               frame_buffer, sizeof(frame_buffer));

    s_capture.fail_next = 1u;
    expect_status("publish failure surfaced",
                  gw_ota_transport_handle_payload(&s_transport, frame_buffer, frame_length),
                  GW_ERR_IO);
    expect_u32("publish failure counted", s_transport.stats.response_failures, 1u);
    expect_u32("publish failure sent", s_transport.stats.responses_sent, 0u);

    /* 会话状态不因上行失败而改变：下一次查询仍应正常返回。 */
    expect_status("publish recovers",
                  gw_ota_transport_handle_payload(&s_transport, frame_buffer, frame_length),
                  GW_OK);
    expect_u32("publish recovered count", s_transport.stats.responses_sent, 1u);
}

/* ---------------- 9. looks_like_frame ---------------- */

static void test_frame_sniffing(void)
{
    uint8_t good[GW_OTA_FRAME_HEADER_SIZE];
    uint8_t bad[GW_OTA_FRAME_HEADER_SIZE];
    const uint8_t json[] = "{\"a\":1}";

    (void)memset(good, 0, sizeof(good));
    good[0] = GW_OTA_FRAME_MAGIC_0;
    good[1] = GW_OTA_FRAME_MAGIC_1;
    good[2] = GW_OTA_PROTOCOL_VERSION;

    (void)memcpy(bad, good, sizeof(bad));
    bad[2] = 0x7Fu;

    expect_u32("sniff good", gw_ota_transport_looks_like_frame(good, sizeof(good)), 1u);
    expect_u32("sniff bad version", gw_ota_transport_looks_like_frame(bad, sizeof(bad)), 0u);
    expect_u32("sniff json", gw_ota_transport_looks_like_frame(json, (uint32_t)sizeof(json) - 1u), 0u);
    expect_u32("sniff short", gw_ota_transport_looks_like_frame(good, 4u), 0u);
}

/* ---------------- 10. 安装请求与试运行确认 ---------------- */

typedef struct
{
    uint32_t calls;
    uint32_t last_version;
    uint8_t respond_with;
} install_capture_t;

static install_capture_t s_install;

static gw_status_t install_handler(void *context, uint32_t target_version, gw_ota_ack_t *ack)
{
    install_capture_t *capture = (install_capture_t *)context;

    capture->calls++;
    capture->last_version = target_version;
    ack->result_code = capture->respond_with;
    return GW_OK;
}

static uint32_t build_install_frame(uint32_t version, uint8_t *output, size_t capacity)
{
    gw_ota_install_request_t request;
    uint8_t payload[GW_OTA_INSTALL_PAYLOAD_SIZE];
    uint16_t payload_length = 0u;

    request.image_version = version;
    if (gw_ota_install_request_encode(&request, payload, sizeof(payload), &payload_length) != GW_OK) {
        return 0u;
    }
    return build_frame(GW_OTA_CMD_INSTALL, TEST_TRANSFER_ID, 0u, 0u, payload, payload_length,
                       output, capacity);
}

static void test_install_request(void)
{
    uint8_t frame_buffer[GW_OTA_PROTOCOL_MAX_FRAME];
    uint32_t frame_length;
    gw_ota_ack_t ack;

    transport_setup();
    (void)memset(&s_install, 0, sizeof(s_install));
    s_install.respond_with = GW_OTA_RESULT_OK;

    frame_length = build_install_frame(0x00020300u, frame_buffer, sizeof(frame_buffer));
    expect_u32("install frame built", (frame_length > 0u) ? 1u : 0u, 1u);

    /* 未注册处理器时必须明确拒绝，不能让服务器以为设备接受了安装。 */
    expect_status("install without handler",
                  gw_ota_transport_handle_payload(&s_transport, frame_buffer, frame_length), GW_OK);
    ack = decode_captured_ack(0u, "install no-handler ack");
    expect_u32("install no-handler result", ack.result_code, GW_OTA_RESULT_NACK_STATE);
    expect_u32("install no-handler not called", s_install.calls, 0u);

    /* 注册处理器后应被调用，并拿到帧里的目标版本号。 */
    capture_reset();
    gw_ota_transport_set_install_handler(&s_transport, install_handler, &s_install);
    expect_status("install with handler",
                  gw_ota_transport_handle_payload(&s_transport, frame_buffer, frame_length), GW_OK);
    expect_u32("install handler calls", s_install.calls, 1u);
    expect_u32("install handler version", s_install.last_version, 0x00020300u);
    ack = decode_captured_ack(0u, "install ok ack");
    expect_u32("install ok result", ack.result_code, GW_OTA_RESULT_OK);
    expect_u32("install ack transfer id", ack.transfer_id, TEST_TRANSFER_ID);

    /* 处理器拒绝时必须原样上报，不能被改成成功。 */
    capture_reset();
    s_install.respond_with = GW_OTA_RESULT_NACK_STATE;
    expect_status("install rejected by handler",
                  gw_ota_transport_handle_payload(&s_transport, frame_buffer, frame_length), GW_OK);
    ack = decode_captured_ack(0u, "install rejected ack");
    expect_u32("install rejected result", ack.result_code, GW_OTA_RESULT_NACK_STATE);

    /* 载荷长度不对：必须回 NACK_RANGE，且不得调用处理器。 */
    capture_reset();
    s_install.calls = 0u;
    {
        const uint8_t short_payload[3] = {0x00u, 0x00u, 0x02u};

        frame_length = build_frame(GW_OTA_CMD_INSTALL, TEST_TRANSFER_ID, 0u, 0u, short_payload, 3u,
                                   frame_buffer, sizeof(frame_buffer));
        expect_u32("install bad payload frame built", (frame_length > 0u) ? 1u : 0u, 1u);
        expect_status("install bad payload length",
                      gw_ota_transport_handle_payload(&s_transport, frame_buffer, frame_length),
                      GW_OK);
        ack = decode_captured_ack(0u, "install bad payload ack");
        expect_u32("install bad payload result", ack.result_code, GW_OTA_RESULT_NACK_RANGE);
        expect_u32("install bad payload handler not called", s_install.calls, 0u);
    }

    /* 下行收到 BOOT_CONFIRM（上行方向）必须静默丢弃，防止回环。 */
    capture_reset();
    frame_length = build_frame(GW_OTA_CMD_BOOT_CONFIRM, TEST_TRANSFER_ID, 0u, 0u, 0u, 0u,
                               frame_buffer, sizeof(frame_buffer));
    expect_status("boot confirm downlink dropped",
                  gw_ota_transport_handle_payload(&s_transport, frame_buffer, frame_length), GW_OK);
    expect_u32("boot confirm downlink no response", s_capture.count, 0u);
}

static void test_boot_confirm_uplink(void)
{
    gw_ota_frame_t frame;
    gw_ota_boot_confirm_t confirm;

    transport_setup();

    expect_status("publish boot confirm",
                  gw_ota_transport_publish_boot_confirm(&s_transport, 0x00020400u, 3u), GW_OK);
    expect_u32("boot confirm captured", s_capture.count, 1u);

    expect_status("boot confirm decode frame",
                  gw_ota_protocol_decode(s_capture.frame[0], s_capture.length[0], &frame), GW_OK);
    expect_u32("boot confirm frame type", frame.type, GW_OTA_CMD_BOOT_CONFIRM);
    expect_status("boot confirm decode payload",
                  gw_ota_boot_confirm_decode(frame.payload, frame.payload_length, &confirm), GW_OK);
    expect_u32("boot confirm version", confirm.image_version, 0x00020400u);
    expect_u32("boot confirm attempts", confirm.trial_attempts, 3u);

    /* 上行失败只计数，不影响任何会话状态。 */
    capture_reset();
    s_capture.fail_next = 1u;
    expect_status("boot confirm publish failure",
                  gw_ota_transport_publish_boot_confirm(&s_transport, 1u, 1u), GW_ERR_IO);
    expect_u32("boot confirm failure counted", s_transport.stats.response_failures, 1u);
}

static void test_persisted_status_upload(void)
{
    gw_ota_frame_t frame;
    gw_ota_status_t status;

    transport_setup();

    /*
     * 复位后会话管理器为空（transfer_id=0、phase=EMPTY），只有持久化元数据知道
     * 设备处在 TRIAL_BOOT / INSTALL_PENDING 这些阶段。这条路径必须能把
     * 调用方给定的字段原样编码出去。
     */
    expect_status("persisted status publish",
                  gw_ota_transport_publish_status_fields(&s_transport,
                                                        0u,
                                                        GW_OTA_PHASE_PENDING_CONFIRM,
                                                        GW_OTA_RESULT_OK,
                                                        65536u,
                                                        65536u,
                                                        0x00020600u),
                  GW_OK);
    expect_u32("persisted status captured", s_capture.count, 1u);

    expect_status("persisted status decode frame",
                  gw_ota_protocol_decode(s_capture.frame[0], s_capture.length[0], &frame), GW_OK);
    expect_u32("persisted status frame type", frame.type, GW_OTA_CMD_STATUS);
    expect_status("persisted status decode payload",
                  gw_ota_status_decode(frame.payload, frame.payload_length, &status), GW_OK);
    expect_u32("persisted status phase", status.phase, GW_OTA_PHASE_PENDING_CONFIRM);
    expect_u32("persisted status offset", status.committed_offset, 65536u);
    expect_u32("persisted status size", status.firmware_size, 65536u);
    expect_u32("persisted status version", status.image_version, 0x00020600u);
    expect_u32("persisted status transfer id", status.transfer_id, 0u);
    expect_u32("persisted status frame offset", frame.offset, 65536u);

    expect_status("persisted status null transport",
                  gw_ota_transport_publish_status_fields(NULL, 0u, 0u, 0u, 0u, 0u, 0u),
                  GW_ERR_INVALID_ARG);
}

int main(void)
{
    test_full_download_flow();
    test_corrupt_frame_reports_bad_frame();
    test_irrelevant_payload_silent();
    test_query_publishes_status();
    test_topic_routing();
    test_data_before_start();
    test_max_payload_frame();
    test_publish_failure_counted();
    test_frame_sniffing();
    test_install_request();
    test_boot_confirm_uplink();
    test_persisted_status_upload();

    if (s_failures != 0) {
        (void)fprintf(stderr, "ota transport: %d failure(s)\n", s_failures);
        return 1;
    }

    (void)printf("OTA transport glue: PASS\n");
    return 0;
}
