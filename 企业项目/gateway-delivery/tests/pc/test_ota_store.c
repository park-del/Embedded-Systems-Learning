/**
 ******************************************************************************
 * @file    test_ota_store.c
 * @brief   OTA 存储集成主机回归
 * @details 组合存储与传输回调，检查接收和持久化交互。
 *          使用约束与原有说明：
 *          OTA 存储层 + 会话层的端到端集成测试（PC 内存假 NOR）。
 *          链路：假 NOR 扇区模型 -> gw_ota_store_t -> gw_ota_storage_ops_t -> gw_ota_manager_t
 *          -> gw_ota_transport_t -> 抓包式上行回调。
 *          覆盖设计书第 7 章与实际现场最相关的几件事：
 *          - 完整下载可跑通，且 ACK 只在确实落盘后才前移；
 *          - 下载中途"断电"（重建存储桥与会话管理器）后能按持久化进度续传，
 *          且不擦除已经下好的字节；
 *          - CANCEL 之后不会被误判成"可续传"，从而不会把旧镜像当成新会话；
 *          - 元数据写一半掉电时旧记录仍然有效；
 *          - 暂存写入被静默篡改时，写接口必须凭读回比较发现并返回错误。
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
#include "gw_ota_storage.h"
#include "gw_ota_transport.h"
#include "gw_crc.h"
#include "gw_sha256.h"

#include <stdio.h>
#include <string.h>



#define CAPTURE_MAX 64u
#define TEST_IMAGE_SIZE 40960u
#define TEST_CHUNK_SIZE 1024u
#define TEST_TOTAL_CHUNKS (TEST_IMAGE_SIZE / TEST_CHUNK_SIZE)
#define TEST_TRANSFER_ID 0x0BADF00Du
#define TEST_DEVICE_MODEL "F407_1"

#define FAKE_FLASH_SIZE (OTA_STAGING_BASE + TEST_IMAGE_SIZE + OTA_EXT_FLASH_SECTOR_SIZE)

static int s_failures;

static void expect_status_internal(const char *label, gw_status_t actual, gw_status_t expected)
{
    if (actual != expected) {
        (void)fprintf(stderr, "%-52s expected=%d actual=%d\n", label, (int)expected, (int)actual);
        s_failures++;
    }
}

static void expect_u32(const char *label, uint32_t actual, uint32_t expected)
{
    if (actual != expected) {
        (void)fprintf(stderr, "%-52s expected=%lu actual=%lu\n",
                      label, (unsigned long)expected, (unsigned long)actual);
        s_failures++;
    }
}

/* ---------------- 假 NOR ---------------- */

typedef struct
{
    uint8_t bytes[FAKE_FLASH_SIZE];
    uint32_t erase_calls;
    uint32_t write_calls;
    /*
     * 故障注入用显式使能位，而不是用地址 0 当哨兵：
     * 元数据 slot0 的地址恰好就是 OTA_META_BASE == 0，用 0 当哨兵会导致
     * "注入半写" 被静默忽略，测试变成假通过。
     */
    uint32_t torn_enable;
    uint32_t torn_write_address;
    uint32_t torn_write_bytes;
    uint32_t corrupt_enable;
    uint32_t corrupt_write_address;
} fake_flash_t;

static fake_flash_t s_flash;

static gw_status_t flash_read(void *context, uint32_t address, uint8_t *buffer, uint32_t length)
{
    fake_flash_t *flash = (fake_flash_t *)context;

    if ((address + length) > FAKE_FLASH_SIZE) {
        return GW_ERR_OVERFLOW;
    }
    (void)memcpy(buffer, &flash->bytes[address], length);
    return GW_OK;
}

static gw_status_t flash_erase_sector(void *context, uint32_t address)
{
    fake_flash_t *flash = (fake_flash_t *)context;

    if (((address % OTA_EXT_FLASH_SECTOR_SIZE) != 0u) ||
        ((address + OTA_EXT_FLASH_SECTOR_SIZE) > FAKE_FLASH_SIZE)) {
        return GW_ERR_INVALID_ARG;
    }
    (void)memset(&flash->bytes[address], 0xFF, OTA_EXT_FLASH_SECTOR_SIZE);
    flash->erase_calls++;
    return GW_OK;
}

static gw_status_t flash_write(void *context, uint32_t address, const uint8_t *buffer, uint32_t length)
{
    fake_flash_t *flash = (fake_flash_t *)context;
    uint32_t effective = length;

    if ((address + length) > FAKE_FLASH_SIZE) {
        return GW_ERR_OVERFLOW;
    }

    if ((flash->torn_enable != 0u) && (address == flash->torn_write_address)) {
        effective = flash->torn_write_bytes;
        if (effective > length) {
            effective = length;
        }
    }

    (void)memcpy(&flash->bytes[address], buffer, effective);

    if ((flash->corrupt_enable != 0u) && (address == flash->corrupt_write_address) &&
        (effective > 0u)) {
        flash->bytes[address] ^= 0xFFu;
    }

    flash->write_calls++;
    return GW_OK;
}

/* ---------------- 全局装置（上电顺序由此决定） ---------------- */

static gw_ota_store_t s_store;
static gw_ota_manager_t s_manager;
static gw_ota_transport_t s_transport;
static uint8_t s_image[TEST_IMAGE_SIZE];
static gw_ota_manifest_t s_manifest;

/* ---------------- 抓包式上行 ---------------- */

typedef struct
{
    uint32_t count;
    uint32_t type[CAPTURE_MAX];
    gw_ota_ack_t ack[CAPTURE_MAX];
    uint8_t last_event;
    uint32_t event_count;
} capture_t;

static capture_t s_capture;

static gw_status_t capture_publish(void *context, const uint8_t *frame, uint32_t frame_length)
{
    capture_t *capture = (capture_t *)context;
    gw_ota_frame_t decoded;

    if (capture->count >= CAPTURE_MAX) {
        return GW_ERR_OVERFLOW;
    }
    if (gw_ota_protocol_decode(frame, frame_length, &decoded) != GW_OK) {
        return GW_ERR_CRC;
    }

    capture->type[capture->count] = decoded.type;
    (void)memset(&capture->ack[capture->count], 0, sizeof(capture->ack[0]));
    if (decoded.type == GW_OTA_CMD_ACK) {
        (void)gw_ota_ack_decode(decoded.payload, decoded.payload_length,
                               &capture->ack[capture->count]);
    }
    capture->count++;
    return GW_OK;
}

static void capture_reset(void)
{
    (void)memset(&s_capture, 0, sizeof(s_capture));
}

/**
 * @brief 会话事件处理：与实机应用层的职责一致。
 *
 * FINISHED 后把元数据置为 DOWNLOAD_READY，CANCELLED 后置为 EMPTY。
 * 后者尤其重要：否则复位续传探测会把"已被服务器取消"的会话误判成可恢复。
 */
static void on_event(void *context, uint8_t event, uint32_t transfer_id, uint8_t result_code)
{
    capture_t *capture = (capture_t *)context;

    (void)transfer_id;
    (void)result_code;
    capture->last_event = event;
    capture->event_count++;

    if (event == GW_OTA_TRANSPORT_EVENT_FINISHED) {
        (void)gw_ota_store_commit_state(&s_store, OTA_STATE_DOWNLOAD_READY);
    } else if (event == GW_OTA_TRANSPORT_EVENT_CANCELLED) {
        (void)gw_ota_store_commit_state(&s_store, OTA_STATE_EMPTY);
    }
}

/* ---------------- 组装 ---------------- */

static void build_image(void)
{
    for (uint32_t i = 0u; i < TEST_IMAGE_SIZE; ++i) {
        s_image[i] = (uint8_t)((i * 31u + 7u) & 0xFFu);
    }
}

static void build_manifest(void)
{
    gw_sha256_ctx_t ctx;

    (void)memset(&s_manifest, 0, sizeof(s_manifest));
    (void)strncpy(s_manifest.device_model, TEST_DEVICE_MODEL, GW_OTA_DEVICE_MODEL_SIZE - 1u);
    s_manifest.version[0] = 2u;
    s_manifest.version[1] = 1u;
    s_manifest.version[2] = 0u;
    s_manifest.version[3] = 0u;
    s_manifest.firmware_size = TEST_IMAGE_SIZE;
    s_manifest.chunk_size = (uint16_t)TEST_CHUNK_SIZE;
    s_manifest.total_chunks = TEST_TOTAL_CHUNKS;
    s_manifest.firmware_crc32 = gw_crc32(s_image, TEST_IMAGE_SIZE);
    gw_sha256_init(&ctx);
    gw_sha256_update(&ctx, s_image, TEST_IMAGE_SIZE);
    gw_sha256_finalize(&ctx, s_manifest.firmware_sha256);
}

static void make_flash_ops(gw_ota_flash_ops_t *ops)
{
    ops->context = &s_flash;
    ops->read = flash_read;
    ops->erase_sector = flash_erase_sector;
    ops->write = flash_write;
}

static gw_status_t resume_probe(void *context,
                                const gw_ota_manifest_t *manifest,
                                uint32_t *persisted_offset)
{
    return gw_ota_store_match_resume((const gw_ota_store_t *)context, manifest, persisted_offset);
}

/**
 * @brief 一次完整的"上电"：初始化存储桥、恢复持久化进度、绑定管理器与传输层。
 *
 * Flash 内容跨调用保留，RAM 状态全部重建，因此可用来模拟复位/掉电。
 */
static void power_on(uint32_t commit_stride, gw_status_t *recover_status)
{
    gw_ota_flash_ops_t flash_ops;
    gw_ota_storage_ops_t ops;

    make_flash_ops(&flash_ops);
    expect_status_internal("store init", gw_ota_store_init(&s_store, &flash_ops), GW_OK);
    s_store.commit_stride = commit_stride;
    *recover_status = gw_ota_store_recover(&s_store);

    expect_status_internal("store make ops", gw_ota_store_make_ops(&s_store, &ops), GW_OK);
    expect_status_internal("manager init", gw_ota_manager_init(&s_manager, &ops), GW_OK);

    gw_ota_transport_init(&s_transport, &s_manager, capture_publish, &s_capture);
    gw_ota_transport_set_resume_probe(&s_transport, resume_probe, &s_store);
    gw_ota_transport_set_event_handler(&s_transport, on_event, &s_capture);
}

static void flash_wipe(void)
{
    (void)memset(&s_flash, 0, sizeof(s_flash));
    (void)memset(s_flash.bytes, 0xFF, sizeof(s_flash.bytes));
}

/* ---------------- 下行帧递送 ---------------- */

static void send_start(uint32_t transfer_id)
{
    uint8_t payload[GW_OTA_MANIFEST_PAYLOAD_SIZE];
    uint8_t frame[GW_OTA_PROTOCOL_MAX_FRAME];
    uint16_t payload_length = 0u;
    size_t frame_length = 0u;

    expect_status_internal("manifest encode",
                           gw_ota_manifest_encode(&s_manifest, payload, sizeof(payload),
                                                  &payload_length),
                           GW_OK);
    expect_status_internal("start encode",
                           gw_ota_protocol_encode(GW_OTA_CMD_START, transfer_id, 0u, 0u, payload,
                                                  payload_length, frame, sizeof(frame),
                                                  &frame_length),
                           GW_OK);
    expect_status_internal("start handle",
                           gw_ota_transport_handle_payload(&s_transport, frame,
                                                           (uint32_t)frame_length),
                           GW_OK);
}

static void send_data(uint32_t transfer_id, uint32_t seq)
{
    uint8_t frame[GW_OTA_PROTOCOL_MAX_FRAME];
    size_t frame_length = 0u;
    uint32_t offset = seq * TEST_CHUNK_SIZE;

    expect_status_internal("data encode",
                           gw_ota_protocol_encode(GW_OTA_CMD_DATA, transfer_id, seq, offset,
                                                  &s_image[offset], (uint16_t)TEST_CHUNK_SIZE,
                                                  frame, sizeof(frame), &frame_length),
                           GW_OK);
    expect_status_internal("data handle",
                           gw_ota_transport_handle_payload(&s_transport, frame,
                                                           (uint32_t)frame_length),
                           GW_OK);
}

static void send_finish(uint32_t transfer_id)
{
    uint8_t frame[64];
    size_t frame_length = 0u;

    expect_status_internal("finish encode",
                           gw_ota_protocol_encode(GW_OTA_CMD_FINISH, transfer_id,
                                                  TEST_TOTAL_CHUNKS, TEST_IMAGE_SIZE,
                                                  0, 0u, frame, sizeof(frame), &frame_length),
                           GW_OK);
    expect_status_internal("finish handle",
                           gw_ota_transport_handle_payload(&s_transport, frame,
                                                           (uint32_t)frame_length),
                           GW_OK);
}

static void send_cancel(uint32_t transfer_id)
{
    uint8_t frame[64];
    size_t frame_length = 0u;

    expect_status_internal("cancel encode",
                           gw_ota_protocol_encode(GW_OTA_CMD_CANCEL, transfer_id, 0u, 0u, 0, 0u,
                                                  frame, sizeof(frame), &frame_length),
                           GW_OK);
    expect_status_internal("cancel handle",
                           gw_ota_transport_handle_payload(&s_transport, frame,
                                                           (uint32_t)frame_length),
                           GW_OK);
}

static uint32_t staged_matches(void)
{
    return (memcmp(&s_flash.bytes[OTA_STAGING_BASE], s_image, TEST_IMAGE_SIZE) == 0) ? 1u : 0u;
}

/* ---------------- 1. 空片首次上电 ---------------- */

static void test_cold_start_has_no_progress(void)
{
    gw_status_t recover_status;
    ota_metadata_view_t progress;
    uint32_t persisted = 123u;

    flash_wipe();
    capture_reset();
    power_on(1u, &recover_status);

    expect_status_internal("cold start recover", recover_status, GW_ERR_NOT_READY);
    gw_ota_store_get_progress(&s_store, &progress);
    expect_u32("cold start downloaded", progress.downloaded_bytes, 0u);
    expect_status_internal("cold start no resume",
                           gw_ota_store_match_resume(&s_store, &s_manifest, &persisted),
                           GW_ERR_NOT_READY);
}

/* ---------------- 2. 完整下载 ---------------- */

static void test_full_download(void)
{
    gw_status_t recover_status;
    ota_metadata_view_t progress;

    flash_wipe();
    capture_reset();
    power_on(1u, &recover_status);

    send_start(TEST_TRANSFER_ID);
    expect_u32("start response count", s_capture.count, 1u);
    expect_u32("start ack result", s_capture.ack[0].result_code, GW_OTA_RESULT_OK);
    expect_u32("start event", s_capture.last_event, GW_OTA_TRANSPORT_EVENT_STARTED);

    for (uint32_t seq = 0u; seq < TEST_TOTAL_CHUNKS; ++seq) {
        capture_reset();
        send_data(TEST_TRANSFER_ID, seq);
        expect_u32("chunk response count", s_capture.count, 1u);
        expect_u32("chunk ack result", s_capture.ack[0].result_code, GW_OTA_RESULT_OK);
        expect_u32("chunk ack next seq", s_capture.ack[0].next_expected_seq, seq + 1u);
    }

    expect_u32("staged content matches", staged_matches(), 1u);

    capture_reset();
    send_finish(TEST_TRANSFER_ID);
    expect_u32("finish ack result", s_capture.ack[0].result_code, GW_OTA_RESULT_OK);
    expect_u32("finish event", s_capture.last_event, GW_OTA_TRANSPORT_EVENT_FINISHED);
    expect_u32("finish phase", gw_ota_manager_get_phase(&s_manager), GW_OTA_PHASE_READY);

    gw_ota_store_get_progress(&s_store, &progress);
    expect_u32("persisted bytes", progress.downloaded_bytes, TEST_IMAGE_SIZE);
    expect_u32("persisted state", progress.state, OTA_STATE_DOWNLOAD_READY);
    /*
     * schema 2 起 SHA-256 必须随进度一起落盘：manifest 不持久化，BIN 自身也不带哈希，
     * 元数据记录是 Bootloader 安装时唯一的镜像身份来源，这里丢了就等于无法校验。
     */
    expect_u32("persisted image_sha256 matches manifest",
               (uint32_t)memcmp(progress.image_sha256, s_manifest.firmware_sha256,
                                GW_SHA256_DIGEST_SIZE),
               0u);
}

/* ---------------- 3. 掉电续传 ---------------- */

static void test_power_cut_resume(void)
{
    gw_status_t recover_status;
    ota_metadata_view_t progress;
    const uint32_t half_chunks = TEST_TOTAL_CHUNKS / 2u;
    const uint32_t half_bytes = half_chunks * TEST_CHUNK_SIZE;
    uint32_t erase_before_resume;
    uint32_t persisted = 0u;

    flash_wipe();
    capture_reset();

    power_on(1u, &recover_status);
    send_start(TEST_TRANSFER_ID);
    for (uint32_t seq = 0u; seq < half_chunks; ++seq) {
        send_data(TEST_TRANSFER_ID, seq);
    }

    gw_ota_store_get_progress(&s_store, &progress);
    expect_u32("pre-cut persisted bytes", progress.downloaded_bytes, half_bytes);
    expect_u32("pre-cut state", progress.state, OTA_STATE_DOWNLOADING);

    /* 模拟复位：Flash 保留，RAM 全部重建。 */
    erase_before_resume = s_flash.erase_calls;
    capture_reset();

    power_on(1u, &recover_status);
    expect_status_internal("resume recover", recover_status, GW_OK);
    gw_ota_store_get_progress(&s_store, &progress);
    expect_u32("reloaded persisted bytes", progress.downloaded_bytes, half_bytes);

    /* 服务器重发同样的 START：必须续传而不是重来。 */
    capture_reset();
    send_start(TEST_TRANSFER_ID);
    expect_u32("resume event", s_capture.last_event, GW_OTA_TRANSPORT_EVENT_RESUMED);
    expect_u32("resume ack result", s_capture.ack[0].result_code, GW_OTA_RESULT_OK);
    expect_u32("resume ack next seq", s_capture.ack[0].next_expected_seq, half_chunks);
    expect_u32("resume ack committed", s_capture.ack[0].committed_offset, half_bytes);
    /* 硬性要求：续传路径绝不能重新擦除暂存区。 */
    expect_u32("resume did not erase", s_flash.erase_calls, erase_before_resume);

    for (uint32_t seq = half_chunks; seq < TEST_TOTAL_CHUNKS; ++seq) {
        send_data(TEST_TRANSFER_ID, seq);
    }
    capture_reset();
    send_finish(TEST_TRANSFER_ID);
    expect_u32("resume finish result", s_capture.ack[0].result_code, GW_OTA_RESULT_OK);
    expect_u32("resume finish phase", gw_ota_manager_get_phase(&s_manager), GW_OTA_PHASE_READY);
    expect_u32("resume staged matches", staged_matches(), 1u);

    /* 完整之后再次复位：不应再被判为可续传。 */
    power_on(1u, &recover_status);
    expect_status_internal("no resume when complete",
                           gw_ota_store_match_resume(&s_store, &s_manifest, &persisted),
                           GW_ERR_NOT_READY);
}

/* ---------------- 4. CANCEL 后不得被误判为可续传 ---------------- */

static void test_cancel_clears_resume(void)
{
    gw_status_t recover_status;
    ota_metadata_view_t progress;
    uint32_t persisted = 0u;

    flash_wipe();
    capture_reset();
    power_on(1u, &recover_status);

    send_start(TEST_TRANSFER_ID);
    for (uint32_t seq = 0u; seq < 4u; ++seq) {
        send_data(TEST_TRANSFER_ID, seq);
    }

    capture_reset();
    send_cancel(TEST_TRANSFER_ID);
    expect_u32("cancel ack result", s_capture.ack[0].result_code, GW_OTA_RESULT_OK);
    expect_u32("cancel event", s_capture.last_event, GW_OTA_TRANSPORT_EVENT_CANCELLED);

    gw_ota_store_get_progress(&s_store, &progress);
    expect_u32("cancel persisted state", progress.state, OTA_STATE_EMPTY);

    /* 关键：复位后不得把已取消的会话当成可续传。 */
    power_on(1u, &recover_status);
    expect_status_internal("cancelled session not resumable",
                           gw_ota_store_match_resume(&s_store, &s_manifest, &persisted),
                           GW_ERR_NOT_READY);
}

/* ---------------- 5. 元数据半写掉电 ---------------- */

static void test_torn_metadata_write(void)
{
    gw_status_t recover_status;
    ota_metadata_view_t progress;
    const uint32_t slot0_address = OTA_META_BASE;
    uint32_t good_bytes;

    flash_wipe();
    capture_reset();
    power_on(1u, &recover_status);

    /* 四条正常记录：代次 1..4 依次落在 slot0/slot1/slot0/slot1。 */
    send_start(TEST_TRANSFER_ID);
    for (uint32_t seq = 0u; seq < 4u; ++seq) {
        send_data(TEST_TRANSFER_ID, seq);
    }
    gw_ota_store_get_progress(&s_store, &progress);
    good_bytes = progress.downloaded_bytes;
    expect_u32("torn baseline bytes", good_bytes, 4u * TEST_CHUNK_SIZE);
    expect_u32("torn baseline active slot", gw_ota_journal_active_slot(&s_store.journal), 1u);

    /* 下一次提交的目标槽是 slot0：只落盘 40 字节就"断电"。 */
    s_flash.torn_enable = 1u;
    s_flash.torn_write_address = slot0_address;
    s_flash.torn_write_bytes = 40u;

    capture_reset();
    send_data(TEST_TRANSFER_ID, 4u);
    expect_u32("torn chunk result", s_capture.ack[0].result_code, GW_OTA_RESULT_NACK_METADATA);
    expect_u32("torn chunk seq not advanced", s_capture.ack[0].next_expected_seq, 4u);

    s_flash.torn_enable = 0u;
    s_flash.torn_write_bytes = 0u;

    /* 复位后必须仍然拿到半写之前的那条有效记录。 */
    power_on(1u, &recover_status);
    expect_status_internal("torn recover", recover_status, GW_OK);
    gw_ota_store_get_progress(&s_store, &progress);
    expect_u32("torn recovered bytes", progress.downloaded_bytes, good_bytes);
}

/* ---------------- 6. 暂存写读回比较与分区边界 ---------------- */

static void test_staging_readback_and_bounds(void)
{
    gw_ota_flash_ops_t flash_ops;
    gw_ota_staging_t staging;
    uint8_t data[TEST_CHUNK_SIZE];

    flash_wipe();
    make_flash_ops(&flash_ops);
    expect_status_internal("staging init", gw_ota_staging_init(&staging, &flash_ops), GW_OK);
    expect_status_internal("staging erase",
                           gw_ota_staging_erase(&staging, TEST_IMAGE_SIZE), GW_OK);

    for (uint32_t i = 0u; i < sizeof(data); ++i) {
        data[i] = (uint8_t)i;
    }

    expect_status_internal("clean write",
                           gw_ota_staging_write(&staging, 0u, data, sizeof(data)), GW_OK);

    /* 写入被静默篡改：读回比较必须发现，不能返回 OK。 */
    s_flash.corrupt_enable = 1u;
    s_flash.corrupt_write_address = OTA_STAGING_BASE + TEST_CHUNK_SIZE;
    expect_status_internal("corrupted write detected",
                           gw_ota_staging_write(&staging, TEST_CHUNK_SIZE, data, sizeof(data)),
                           GW_ERR_CRC);
    s_flash.corrupt_enable = 0u;

    /* 越出 staging 分区的写入必须被边界检查直接拒绝。 */
    expect_status_internal("out of range write",
                           gw_ota_staging_write(&staging, OTA_STAGING_SIZE, data, sizeof(data)),
                           GW_ERR_OVERFLOW);

    /* 擦除请求超过单个 App 分区上限时也必须拒绝。 */
    expect_status_internal("over size erase",
                           gw_ota_staging_erase(&staging, OTA_APP_MAX_SIZE + OTA_EXT_FLASH_SECTOR_SIZE),
                           GW_ERR_OVERFLOW);
}

/* ---------------- 7. 提交节流仍然保证最终一致 ---------------- */

static void test_commit_stride(void)
{
    gw_status_t recover_status;
    ota_metadata_view_t progress;
    uint32_t erase_stride_one;
    uint32_t erase_stride_eight;
    const uint32_t stride = 8u;

    flash_wipe();
    capture_reset();
    power_on(1u, &recover_status);
    send_start(TEST_TRANSFER_ID);
    for (uint32_t seq = 0u; seq < TEST_TOTAL_CHUNKS; ++seq) {
        send_data(TEST_TRANSFER_ID, seq);
    }
    erase_stride_one = s_flash.erase_calls;

    flash_wipe();
    capture_reset();
    power_on(stride, &recover_status);
    send_start(TEST_TRANSFER_ID);
    for (uint32_t seq = 0u; seq < TEST_TOTAL_CHUNKS; ++seq) {
        send_data(TEST_TRANSFER_ID, seq);
    }
    erase_stride_eight = s_flash.erase_calls;

    expect_u32("stride reduces erases", (erase_stride_eight < erase_stride_one) ? 1u : 0u, 1u);

    /* 但最后一个块必须强制提交，保证复位后进度是完整的。 */
    gw_ota_store_get_progress(&s_store, &progress);
    expect_u32("stride final persisted bytes", progress.downloaded_bytes, TEST_IMAGE_SIZE);

    power_on(stride, &recover_status);
    gw_ota_store_get_progress(&s_store, &progress);
    expect_u32("stride reload bytes", progress.downloaded_bytes, TEST_IMAGE_SIZE);
}

int main(void)
{
    build_image();
    build_manifest();

    test_cold_start_has_no_progress();
    test_full_download();
    test_power_cut_resume();
    test_cancel_clears_resume();
    test_torn_metadata_write();
    test_staging_readback_and_bounds();
    test_commit_stride();

    if (s_failures != 0) {
        (void)fprintf(stderr, "ota store: %d failure(s)\n", s_failures);
        return 1;
    }

    (void)printf("OTA store bridge and resume: PASS\n");
    return 0;
}
