/**
 ******************************************************************************
 * @file    test_ota_manager.c
 * @brief   OTA 下载管理主机回归
 * @details 模拟写入与元数据提交，检查会话、分块与摘要验证。
 *          使用约束与原有说明：
 *          OTA 会话状态机的正常流程与故障注入测试。
 *          存储后端为内存假实现，因此可在 PC 上完整复现设计书第 12 章的部分场景：
 *          T02 丢包重发、T03 重复 ACK、T04 重复消息幂等、T05 乱序、T06 坏包、
 *          T07 暂存被篡改、T09 复位续传、T14/T15 越界与超长、T16 重复 START。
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
#include "gw_ota_manager.h"
#include "gw_ota_protocol.h"
#include "gw_sha256.h"

#include <stdio.h>
#include <string.h>



#define FAKE_IMAGE_CAPACITY 8192u
#define TEST_FIRMWARE_SIZE 3000u
#define TEST_CHUNK_SIZE 1024u
#define TEST_TOTAL_CHUNKS 3u
#define TEST_TRANSFER_ID 0x00ABCDEFu
#define TEST_DEVICE_MODEL "F407_1"

static int s_failures;

typedef struct
{
    uint8_t image[FAKE_IMAGE_CAPACITY];
    uint32_t erase_calls;
    uint32_t write_calls;
    uint32_t read_calls;
    uint32_t commit_calls;
    int fail_next_write;
    int fail_next_commit;
    int fail_next_read;
    uint32_t committed_seq;
    uint32_t committed_offset;
} fake_storage_t;

static gw_status_t fake_erase(void *context, uint32_t image_size)
{
    fake_storage_t *fake = (fake_storage_t *)context;

    if (image_size > FAKE_IMAGE_CAPACITY) {
        return GW_ERR_OVERFLOW;
    }
    (void)memset(fake->image, 0xFF, image_size);
    fake->erase_calls++;
    fake->committed_seq = 0u;
    fake->committed_offset = 0u;
    return GW_OK;
}

static gw_status_t fake_write(void *context, uint32_t offset, const uint8_t *data, uint32_t length)
{
    fake_storage_t *fake = (fake_storage_t *)context;

    if (fake->fail_next_write != 0) {
        fake->fail_next_write = 0;
        return GW_ERR_IO;
    }
    if ((offset + length) > FAKE_IMAGE_CAPACITY) {
        return GW_ERR_OVERFLOW;
    }
    (void)memcpy(&fake->image[offset], data, length);
    /* 存储后端必须自己做读回校验，才能让 ACK 代表"确实写进去了"。 */
    if (memcmp(&fake->image[offset], data, length) != 0) {
        return GW_ERR_IO;
    }
    fake->write_calls++;
    return GW_OK;
}

static gw_status_t fake_read(void *context, uint32_t offset, uint8_t *data, uint32_t length)
{
    fake_storage_t *fake = (fake_storage_t *)context;

    if (fake->fail_next_read != 0) {
        fake->fail_next_read = 0;
        return GW_ERR_IO;
    }
    if ((offset + length) > FAKE_IMAGE_CAPACITY) {
        return GW_ERR_OVERFLOW;
    }
    (void)memcpy(data, &fake->image[offset], length);
    fake->read_calls++;
    return GW_OK;
}

static gw_status_t fake_commit(void *context,
                               uint32_t next_expected_seq,
                               uint32_t committed_offset,
                               const gw_ota_manifest_t *manifest)
{
    fake_storage_t *fake = (fake_storage_t *)context;

    (void)manifest;
    if (fake->fail_next_commit != 0) {
        fake->fail_next_commit = 0;
        return GW_ERR_IO;
    }
    fake->committed_seq = next_expected_seq;
    fake->committed_offset = committed_offset;
    fake->commit_calls++;
    return GW_OK;
}

static void make_ops(gw_ota_storage_ops_t *ops, fake_storage_t *fake, int with_commit)
{
    ops->context = fake;
    ops->erase = fake_erase;
    ops->write = fake_write;
    ops->read = fake_read;
    ops->commit_progress = with_commit ? fake_commit : 0;
}

static void build_manifest(gw_ota_manifest_t *manifest, const uint8_t *image, uint32_t size, uint16_t chunk)
{
    (void)memset(manifest, 0, sizeof(*manifest));
    (void)strncpy(manifest->device_model, TEST_DEVICE_MODEL, GW_OTA_DEVICE_MODEL_SIZE - 1u);
    manifest->version[0] = 1u;
    manifest->version[1] = 3u;
    manifest->version[2] = 0u;
    manifest->version[3] = 0u;
    manifest->firmware_size = size;
    manifest->chunk_size = chunk;
    manifest->total_chunks = (size + chunk - 1u) / chunk;
    gw_sha256(image, size, manifest->firmware_sha256);
    manifest->firmware_crc32 = 0u;
}

static void fill_image(uint8_t *image, uint32_t size)
{
    for (uint32_t i = 0u; i < size; ++i) {
        image[i] = (uint8_t)((i * 13u + 41u) & 0xFFu);
    }
}

/** 通过真实编解码构造并投递一个 OTA_DATA 帧。 */
static gw_status_t send_chunk(gw_ota_manager_t *manager,
                              const uint8_t *image,
                              uint32_t transfer_id,
                              uint32_t seq,
                              uint32_t offset,
                              uint16_t length,
                              gw_ota_ack_t *ack)
{
    uint8_t frame_buffer[GW_OTA_PROTOCOL_MAX_FRAME];
    size_t frame_length = 0u;
    gw_ota_frame_t frame;

    if (gw_ota_protocol_encode(GW_OTA_CMD_DATA, transfer_id, seq, offset,
                               &image[offset], length,
                               frame_buffer, sizeof(frame_buffer), &frame_length) != GW_OK) {
        return GW_ERR_INVALID_ARG;
    }
    if (gw_ota_protocol_decode(frame_buffer, frame_length, &frame) != GW_OK) {
        return GW_ERR_INVALID_ARG;
    }
    return gw_ota_manager_accept_data(manager, &frame, ack);
}

static void expect_u32(const char *label, uint32_t actual, uint32_t expected)
{
    if (actual != expected) {
        (void)fprintf(stderr, "%-50s expected=%lu actual=%lu\n",
                      label, (unsigned long)expected, (unsigned long)actual);
        s_failures++;
    }
}

static void expect_status(const char *label, gw_status_t actual, gw_status_t expected)
{
    if (actual != expected) {
        (void)fprintf(stderr, "%-50s expected=%d actual=%d\n", label, (int)expected, (int)actual);
        s_failures++;
    }
}

static void expect_image(const char *label, const fake_storage_t *fake, const uint8_t *image, uint32_t size)
{
    if (memcmp(fake->image, image, size) != 0) {
        (void)fprintf(stderr, "%s: staged image mismatch\n", label);
        s_failures++;
    }
}

/* 每个用例都使用独立的静态管理器，避免 1 KiB 临时缓冲放在栈上。 */
static gw_ota_manager_t s_manager;
static gw_ota_manager_t s_manager_b;
static fake_storage_t s_fake;
static gw_ota_storage_ops_t s_ops;
static uint8_t s_image[TEST_FIRMWARE_SIZE];
static gw_ota_manifest_t s_manifest;

static void setup(uint32_t transfer_id, int with_commit)
{
    (void)memset(&s_fake, 0, sizeof(s_fake));
    fill_image(s_image, TEST_FIRMWARE_SIZE);
    build_manifest(&s_manifest, s_image, TEST_FIRMWARE_SIZE, TEST_CHUNK_SIZE);
    make_ops(&s_ops, &s_fake, with_commit);
    expect_status("manager init", gw_ota_manager_init(&s_manager, &s_ops), GW_OK);
    (void)transfer_id;
}

static void test_full_transfer_and_finish(void)
{
    gw_ota_ack_t ack;

    setup(TEST_TRANSFER_ID, 1);

    expect_status("start", gw_ota_manager_start(&s_manager, TEST_TRANSFER_ID, &s_manifest, &ack), GW_OK);
    expect_u32("start result", ack.result_code, GW_OTA_RESULT_OK);
    expect_u32("erase called once", s_fake.erase_calls, 1u);
    expect_u32("phase receiving", gw_ota_manager_get_phase(&s_manager), GW_OTA_PHASE_RECEIVING);

    expect_status("chunk 0", send_chunk(&s_manager, s_image, TEST_TRANSFER_ID, 0u, 0u, 1024u, &ack), GW_OK);
    expect_u32("chunk0 result", ack.result_code, GW_OTA_RESULT_OK);
    expect_u32("chunk0 acked_seq", ack.acked_seq, 0u);
    expect_u32("chunk0 committed", ack.committed_offset, 1024u);

    expect_status("chunk 1", send_chunk(&s_manager, s_image, TEST_TRANSFER_ID, 1u, 1024u, 1024u, &ack), GW_OK);
    expect_u32("chunk1 result", ack.result_code, GW_OTA_RESULT_OK);
    expect_u32("chunk1 next seq", ack.next_expected_seq, 2u);

    /* 末块 952 字节：必须按"剩余长度"精确匹配。 */
    expect_status("chunk 2", send_chunk(&s_manager, s_image, TEST_TRANSFER_ID, 2u, 2048u, 952u, &ack), GW_OK);
    expect_u32("chunk2 result", ack.result_code, GW_OTA_RESULT_OK);
    expect_u32("chunk2 committed", ack.committed_offset, TEST_FIRMWARE_SIZE);

    expect_image("staged", &s_fake, s_image, TEST_FIRMWARE_SIZE);
    expect_u32("commit count", s_fake.commit_calls, TEST_TOTAL_CHUNKS);

    expect_status("finish", gw_ota_manager_finish(&s_manager, TEST_TRANSFER_ID, &ack), GW_OK);
    expect_u32("finish result", ack.result_code, GW_OTA_RESULT_OK);
    expect_u32("phase ready", gw_ota_manager_get_phase(&s_manager), GW_OTA_PHASE_READY);

    expect_u32("write calls", s_fake.write_calls, TEST_TOTAL_CHUNKS);
    expect_u32("accepted stat", s_manager.stats.accepted_chunks, TEST_TOTAL_CHUNKS);
    expect_u32("duplicate stat", s_manager.stats.duplicate_chunks, 0u);

    /* 已 READY 后继续发数据必须被拒，而不是污染暂存区。 */
    expect_status("data after ready", send_chunk(&s_manager, s_image, TEST_TRANSFER_ID, 3u, 3000u, 0u, &ack), GW_OK);
    expect_u32("data after ready result", ack.result_code, GW_OTA_RESULT_NACK_STATE);
}

static void test_idempotent_start(void)
{
    gw_ota_ack_t ack;

    setup(TEST_TRANSFER_ID, 1);
    expect_status("start", gw_ota_manager_start(&s_manager, TEST_TRANSFER_ID, &s_manifest, &ack), GW_OK);
    expect_status("chunk 0", send_chunk(&s_manager, s_image, TEST_TRANSFER_ID, 0u, 0u, 1024u, &ack), GW_OK);

    /* T16：重复 START 同会话必须幂等，不能重新擦除或丢进度。 */
    expect_status("start again", gw_ota_manager_start(&s_manager, TEST_TRANSFER_ID, &s_manifest, &ack), GW_OK);
    expect_u32("idempotent result", ack.result_code, GW_OTA_RESULT_OK);
    expect_u32("idempotent next seq", ack.next_expected_seq, 1u);
    expect_u32("idempotent committed", ack.committed_offset, 1024u);
    expect_u32("erase still once", s_fake.erase_calls, 1u);
    expect_u32("write still once", s_fake.write_calls, 1u);
}

static void test_duplicate_and_conflict(void)
{
    gw_ota_ack_t ack;

    setup(TEST_TRANSFER_ID, 1);
    expect_status("start", gw_ota_manager_start(&s_manager, TEST_TRANSFER_ID, &s_manifest, &ack), GW_OK);
    expect_status("chunk 0", send_chunk(&s_manager, s_image, TEST_TRANSFER_ID, 0u, 0u, 1024u, &ack), GW_OK);

    /* T03/T04：重复块幂等确认，且不重复写入。 */
    expect_status("duplicate chunk 0",
                  send_chunk(&s_manager, s_image, TEST_TRANSFER_ID, 0u, 0u, 1024u, &ack), GW_OK);
    expect_u32("duplicate result", ack.result_code, GW_OTA_RESULT_DUPLICATE);
    expect_u32("duplicate acked_seq", ack.acked_seq, 0u);
    expect_u32("duplicate next seq", ack.next_expected_seq, 1u);
    expect_u32("no extra write", s_fake.write_calls, 1u);
    expect_u32("duplicate stat", s_manager.stats.duplicate_chunks, 1u);

    /* 同序号但内容不同：必须拒绝，绝不静默覆盖已提交数据。 */
    s_image[10] ^= 0x5Au;
    expect_status("conflicting duplicate",
                  send_chunk(&s_manager, s_image, TEST_TRANSFER_ID, 0u, 0u, 1024u, &ack), GW_OK);
    expect_u32("conflict result", ack.result_code, GW_OTA_RESULT_NACK_CONFLICT);
    expect_u32("conflict no write", s_fake.write_calls, 1u);
    s_image[10] ^= 0x5Au;
}

static void test_out_of_order_and_session(void)
{
    gw_ota_ack_t ack;

    setup(TEST_TRANSFER_ID, 1);
    expect_status("start", gw_ota_manager_start(&s_manager, TEST_TRANSFER_ID, &s_manifest, &ack), GW_OK);

    /* T05：乱序包返回期望序号，让服务器重新同步。 */
    expect_status("out of order seq 2",
                  send_chunk(&s_manager, s_image, TEST_TRANSFER_ID, 2u, 2048u, 952u, &ack), GW_OK);
    expect_u32("o-o-o result", ack.result_code, GW_OTA_RESULT_NACK_SEQUENCE);
    expect_u32("o-o-o expected seq", ack.next_expected_seq, 0u);
    expect_u32("o-o-o no write", s_fake.write_calls, 0u);

    /* 会话 ID 不匹配。 */
    expect_status("wrong transfer id",
                  send_chunk(&s_manager, s_image, TEST_TRANSFER_ID + 1u, 0u, 0u, 1024u, &ack), GW_OK);
    expect_u32("wrong session result", ack.result_code, GW_OTA_RESULT_NACK_SESSION);
    expect_u32("wrong session no write", s_fake.write_calls, 0u);

    /* 偏移与已提交偏移不一致。 */
    expect_status("wrong offset",
                  send_chunk(&s_manager, s_image, TEST_TRANSFER_ID, 0u, 512u, 512u, &ack), GW_OK);
    expect_u32("wrong offset result", ack.result_code, GW_OTA_RESULT_NACK_RANGE);

    /* 非整块长度：块 0 应为 1024 字节。 */
    expect_status("short chunk",
                  send_chunk(&s_manager, s_image, TEST_TRANSFER_ID, 0u, 0u, 512u, &ack), GW_OK);
    expect_u32("short chunk result", ack.result_code, GW_OTA_RESULT_NACK_RANGE);

    /* 非法类型帧。 */
    {
        uint8_t frame_buffer[GW_OTA_PROTOCOL_MAX_FRAME];
        size_t frame_length = 0u;
        gw_ota_frame_t frame;

        expect_status("encode finish frame",
                      gw_ota_protocol_encode(GW_OTA_CMD_FINISH, TEST_TRANSFER_ID, 0u, 0u, 0, 0u,
                                             frame_buffer, sizeof(frame_buffer), &frame_length),
                      GW_OK);
        expect_status("decode finish frame",
                      gw_ota_protocol_decode(frame_buffer, frame_length, &frame), GW_OK);
        expect_status("finish frame to accept_data",
                      gw_ota_manager_accept_data(&s_manager, &frame, &ack), GW_OK);
        expect_u32("bad frame result", ack.result_code, GW_OTA_RESULT_NACK_BAD_FRAME);
    }
}

static void test_flash_and_metadata_failures(void)
{
    gw_ota_ack_t ack;

    /* 写失败：序号不得前移，重试同一块应成功。 */
    setup(TEST_TRANSFER_ID, 1);
    expect_status("start", gw_ota_manager_start(&s_manager, TEST_TRANSFER_ID, &s_manifest, &ack), GW_OK);
    s_fake.fail_next_write = 1;
    expect_status("chunk0 write fail",
                  send_chunk(&s_manager, s_image, TEST_TRANSFER_ID, 0u, 0u, 1024u, &ack), GW_OK);
    expect_u32("write fail result", ack.result_code, GW_OTA_RESULT_NACK_FLASH);
    expect_u32("write fail next seq", ack.next_expected_seq, 0u);
    expect_u32("write fail committed", ack.committed_offset, 0u);

    /* T02：超时重发同一 seq，这次成功。 */
    expect_status("chunk0 retry",
                  send_chunk(&s_manager, s_image, TEST_TRANSFER_ID, 0u, 0u, 1024u, &ack), GW_OK);
    expect_u32("retry result", ack.result_code, GW_OTA_RESULT_OK);
    expect_u32("retry next seq", ack.next_expected_seq, 1u);
    expect_image("staged after retry", &s_fake, s_image, 1024u);

    /* 进度提交失败：ACK 不得前移，序号回退。 */
    setup(TEST_TRANSFER_ID, 1);
    expect_status("start2", gw_ota_manager_start(&s_manager, TEST_TRANSFER_ID, &s_manifest, &ack), GW_OK);
    s_fake.fail_next_commit = 1;
    expect_status("chunk0 commit fail",
                  send_chunk(&s_manager, s_image, TEST_TRANSFER_ID, 0u, 0u, 1024u, &ack), GW_OK);
    expect_u32("commit fail result", ack.result_code, GW_OTA_RESULT_NACK_METADATA);
    expect_u32("commit fail next seq", ack.next_expected_seq, 0u);
    expect_u32("commit fail committed", ack.committed_offset, 0u);
    expect_u32("commit fail accepted stat", s_manager.stats.accepted_chunks, 0u);

    /* 重发同块：暂存区内容一致，应判为重复而不是冲突。 */
    expect_status("chunk0 after commit fail",
                  send_chunk(&s_manager, s_image, TEST_TRANSFER_ID, 0u, 0u, 1024u, &ack), GW_OK);
    expect_u32("after commit fail result", ack.result_code, GW_OTA_RESULT_OK);
}

static void test_finish_paths(void)
{
    gw_ota_ack_t ack;

    /* 未传完就 FINISH：拒绝。 */
    setup(TEST_TRANSFER_ID, 1);
    expect_status("start", gw_ota_manager_start(&s_manager, TEST_TRANSFER_ID, &s_manifest, &ack), GW_OK);
    expect_status("chunk 0", send_chunk(&s_manager, s_image, TEST_TRANSFER_ID, 0u, 0u, 1024u, &ack), GW_OK);
    expect_status("early finish", gw_ota_manager_finish(&s_manager, TEST_TRANSFER_ID, &ack), GW_OK);
    expect_u32("early finish result", ack.result_code, GW_OTA_RESULT_NACK_RANGE);

    /* T07：全部块提交后篡改暂存区 1 字节，整镜像哈希必须失败。 */
    expect_status("chunk 1", send_chunk(&s_manager, s_image, TEST_TRANSFER_ID, 1u, 1024u, 1024u, &ack), GW_OK);
    expect_status("chunk 2", send_chunk(&s_manager, s_image, TEST_TRANSFER_ID, 2u, 2048u, 952u, &ack), GW_OK);
    s_fake.image[1500u] ^= 0x01u;
    expect_status("finish after tamper", gw_ota_manager_finish(&s_manager, TEST_TRANSFER_ID, &ack), GW_OK);
    expect_u32("tamper result", ack.result_code, GW_OTA_RESULT_NACK_HASH);
    expect_u32("tamper phase", gw_ota_manager_get_phase(&s_manager), GW_OTA_PHASE_FAILED);

    /* 哈希失败后，同会话的数据帧也不能再被接受。 */
    expect_status("data after tamper", send_chunk(&s_manager, s_image, TEST_TRANSFER_ID, 0u, 0u, 1024u, &ack), GW_OK);
    expect_u32("data after tamper result", ack.result_code, GW_OTA_RESULT_NACK_STATE);

    /* 用新的 transfer_id 重新开始应能恢复。 */
    expect_status("restart new session",
                  gw_ota_manager_start(&s_manager, TEST_TRANSFER_ID + 7u, &s_manifest, &ack), GW_OK);
    expect_u32("restart result", ack.result_code, GW_OTA_RESULT_OK);
    expect_u32("restart phase", gw_ota_manager_get_phase(&s_manager), GW_OTA_PHASE_RECEIVING);
    expect_u32("restart erase count", s_fake.erase_calls, 2u);

    expect_status("chunk 0 fresh", send_chunk(&s_manager, s_image, TEST_TRANSFER_ID + 7u, 0u, 0u, 1024u, &ack), GW_OK);
    expect_u32("fresh chunk0 result", ack.result_code, GW_OTA_RESULT_OK);
}

static void test_resume_after_reboot(void)
{
    gw_ota_ack_t ack;

    /* 第一阶段：传 2 块后模拟掉电。 */
    setup(TEST_TRANSFER_ID, 1);
    expect_status("start", gw_ota_manager_start(&s_manager, TEST_TRANSFER_ID, &s_manifest, &ack), GW_OK);
    expect_status("chunk 0", send_chunk(&s_manager, s_image, TEST_TRANSFER_ID, 0u, 0u, 1024u, &ack), GW_OK);
    expect_status("chunk 1", send_chunk(&s_manager, s_image, TEST_TRANSFER_ID, 1u, 1024u, 1024u, &ack), GW_OK);
    expect_u32("persisted offset", s_fake.committed_offset, 2048u);
    expect_u32("persisted seq", s_fake.committed_seq, 2u);

    /* 第二阶段：新管理器 + 同一份内存存储（等价于复位后 NOR 内容保留）。 */
    expect_status("manager re-init", gw_ota_manager_init(&s_manager_b, &s_ops), GW_OK);
    expect_status("resume",
                  gw_ota_manager_resume(&s_manager_b, TEST_TRANSFER_ID, &s_manifest,
                                        s_fake.committed_offset, &ack),
                  GW_OK);
    expect_u32("resume result", ack.result_code, GW_OTA_RESULT_OK);
    expect_u32("resume acked seq", ack.acked_seq, 1u);
    expect_u32("resume next seq", ack.next_expected_seq, 2u);
    expect_u32("resume committed", ack.committed_offset, 2048u);

    /* 服务器从 next_expected_seq 继续发最后一块。 */
    expect_status("chunk 2 after resume",
                  send_chunk(&s_manager_b, s_image, TEST_TRANSFER_ID, 2u, 2048u, 952u, &ack), GW_OK);
    expect_u32("resume chunk2 result", ack.result_code, GW_OTA_RESULT_OK);
    expect_status("finish after resume",
                  gw_ota_manager_finish(&s_manager_b, TEST_TRANSFER_ID, &ack), GW_OK);
    expect_u32("resume finish result", ack.result_code, GW_OTA_RESULT_OK);
    expect_u32("resume phase", gw_ota_manager_get_phase(&s_manager_b), GW_OTA_PHASE_READY);
    expect_image("staged after resume", &s_fake, s_image, TEST_FIRMWARE_SIZE);
}

static void test_cancel_and_query(void)
{
    gw_ota_ack_t ack;
    gw_ota_status_t status;

    setup(TEST_TRANSFER_ID, 1);
    expect_status("start", gw_ota_manager_start(&s_manager, TEST_TRANSFER_ID, &s_manifest, &ack), GW_OK);
    expect_status("chunk 0", send_chunk(&s_manager, s_image, TEST_TRANSFER_ID, 0u, 0u, 1024u, &ack), GW_OK);

    expect_status("query", gw_ota_manager_query(&s_manager, &status), GW_OK);
    expect_u32("query transfer", status.transfer_id, TEST_TRANSFER_ID);
    expect_u32("query phase", status.phase, GW_OTA_PHASE_RECEIVING);
    expect_u32("query committed", status.committed_offset, 1024u);
    expect_u32("query firmware size", status.firmware_size, TEST_FIRMWARE_SIZE);
    expect_u32("query image version", status.image_version, 0x01030000u);

    expect_status("cancel wrong id", gw_ota_manager_cancel(&s_manager, 0x1234u, &ack), GW_OK);
    expect_u32("cancel wrong result", ack.result_code, GW_OTA_RESULT_NACK_SESSION);

    expect_status("cancel", gw_ota_manager_cancel(&s_manager, TEST_TRANSFER_ID, &ack), GW_OK);
    expect_u32("cancel result", ack.result_code, GW_OTA_RESULT_OK);
    expect_u32("cancel phase", gw_ota_manager_get_phase(&s_manager), GW_OTA_PHASE_EMPTY);

    /* 取消后再发数据必须被拒。 */
    expect_status("data after cancel",
                  send_chunk(&s_manager, s_image, TEST_TRANSFER_ID, 1u, 1024u, 1024u, &ack), GW_OK);
    expect_u32("data after cancel result", ack.result_code, GW_OTA_RESULT_NACK_STATE);
}

static void test_bad_manifest_and_no_commit(void)
{
    gw_ota_ack_t ack;
    gw_ota_manifest_t bad;

    setup(TEST_TRANSFER_ID, 0);
    bad = s_manifest;

    bad.firmware_size = 0u;
    bad.total_chunks = 0u;
    expect_status("start size 0", gw_ota_manager_start(&s_manager, TEST_TRANSFER_ID, &bad, &ack), GW_OK);
    expect_u32("size 0 result", ack.result_code, GW_OTA_RESULT_NACK_RANGE);

    bad = s_manifest;
    bad.firmware_size = GW_OTA_MAX_FIRMWARE_SIZE + 1024u;
    bad.total_chunks = (bad.firmware_size + TEST_CHUNK_SIZE - 1u) / TEST_CHUNK_SIZE;
    expect_status("start oversize", gw_ota_manager_start(&s_manager, TEST_TRANSFER_ID, &bad, &ack), GW_OK);
    expect_u32("oversize result", ack.result_code, GW_OTA_RESULT_NACK_RANGE);

    bad = s_manifest;
    bad.total_chunks = 5u;
    expect_status("start chunk mismatch", gw_ota_manager_start(&s_manager, TEST_TRANSFER_ID, &bad, &ack), GW_OK);
    expect_u32("chunk mismatch result", ack.result_code, GW_OTA_RESULT_NACK_RANGE);

    /* 未经 bsp/参数校验的会话不应被建立。 */
    expect_u32("no erase on bad manifest", s_fake.erase_calls, 0u);

    /* commit_progress 为 NULL 时仍应能完成完整流程（纯内存会话）。 */
    setup(TEST_TRANSFER_ID, 0);
    expect_status("start no-commit", gw_ota_manager_start(&s_manager, TEST_TRANSFER_ID, &s_manifest, &ack), GW_OK);
    expect_status("no-commit chunk 0",
                  send_chunk(&s_manager, s_image, TEST_TRANSFER_ID, 0u, 0u, 1024u, &ack), GW_OK);
    expect_u32("no-commit chunk0", ack.result_code, GW_OTA_RESULT_OK);
    expect_status("no-commit chunk 1",
                  send_chunk(&s_manager, s_image, TEST_TRANSFER_ID, 1u, 1024u, 1024u, &ack), GW_OK);
    expect_status("no-commit chunk 2",
                  send_chunk(&s_manager, s_image, TEST_TRANSFER_ID, 2u, 2048u, 952u, &ack), GW_OK);
    expect_status("no-commit finish", gw_ota_manager_finish(&s_manager, TEST_TRANSFER_ID, &ack), GW_OK);
    expect_u32("no-commit finish result", ack.result_code, GW_OTA_RESULT_OK);
}

static void test_finish_read_failure(void)
{
    gw_ota_ack_t ack;

    setup(TEST_TRANSFER_ID, 1);
    expect_status("start", gw_ota_manager_start(&s_manager, TEST_TRANSFER_ID, &s_manifest, &ack), GW_OK);
    expect_status("chunk 0", send_chunk(&s_manager, s_image, TEST_TRANSFER_ID, 0u, 0u, 1024u, &ack), GW_OK);
    expect_status("chunk 1", send_chunk(&s_manager, s_image, TEST_TRANSFER_ID, 1u, 1024u, 1024u, &ack), GW_OK);
    expect_status("chunk 2", send_chunk(&s_manager, s_image, TEST_TRANSFER_ID, 2u, 2048u, 952u, &ack), GW_OK);

    s_fake.fail_next_read = 1;
    expect_status("finish read fail", gw_ota_manager_finish(&s_manager, TEST_TRANSFER_ID, &ack), GW_OK);
    expect_u32("finish read fail result", ack.result_code, GW_OTA_RESULT_NACK_FLASH);
    expect_u32("finish read fail phase", gw_ota_manager_get_phase(&s_manager), GW_OTA_PHASE_RECEIVING);

    /* 读恢复后重试 FINISH 应成功，说明失败没有破坏会话。 */
    expect_status("finish retry", gw_ota_manager_finish(&s_manager, TEST_TRANSFER_ID, &ack), GW_OK);
    expect_u32("finish retry result", ack.result_code, GW_OTA_RESULT_OK);
}

int main(void)
{
    test_full_transfer_and_finish();
    test_idempotent_start();
    test_duplicate_and_conflict();
    test_out_of_order_and_session();
    test_flash_and_metadata_failures();
    test_finish_paths();
    test_resume_after_reboot();
    test_cancel_and_query();
    test_bad_manifest_and_no_commit();
    test_finish_read_failure();

    if (s_failures != 0) {
        (void)fprintf(stderr, "OTA manager failures: %d\n", s_failures);
        return 1;
    }
    (void)puts("OTA stop-and-wait session manager: PASS");
    return 0;
}
