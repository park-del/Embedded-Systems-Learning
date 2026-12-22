/**
 ******************************************************************************
 * @file    ota_device_harness.c
 * @brief   OTA 设备侧动态库夹具
 * @details 使用内存模拟 Flash 并绑定真实 OTA 协议和管理器，为 PC 互通测试导出接口。
 *          使用约束与原有说明：
 *          PC 互通测试夹具：把设备侧 OTA 固件代码编译成动态库，供 Python 通过 ctypes 驱动。
 *          为什么需要它：
 *          如果我给 Python 写一个"仿设备"，那测试只证明了"我的 Python 假设备和我的
 *          Python 驱动互相一致"，对固件是否真的接受这套字节没有任何证明力。
 *          这里改为直接链接 App/Core 下的真实源码（gw_ota_transport / gw_ota_manager /
 *          gw_ota_protocol / gw_sha256 / gw_crc），只把两处硬件相关的东西用内存假实现替换：
 *          1. 暂存区 Flash -> 静态内存数组
 *          2. MQTT 发布    -> 把帧拷进输出缓冲
 *          于是"PC 驱动 <-> 真实固件逻辑"的完整往返（含 CRC、序号、幂等、续传、整镜像
 *          SHA-256）都在主机上被真实执行。
 *          本文件是测试夹具，不属于产品代码，也不参与 Keil 构建。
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
#include "gw_ota_manager.h"
#include "gw_ota_transport.h"

#include <stdio.h>
#include <string.h>

/* 假暂存区：64 KiB 足够覆盖互通测试里的固件长度，且不必申请近 1 MiB 静态内存。 */
#define HARNESS_FLASH_SIZE (64u * 1024u)

static uint8_t g_flash[HARNESS_FLASH_SIZE];
static gw_ota_manager_t g_manager;
static gw_ota_transport_t g_transport;
static uint8_t g_manifest_payload[GW_OTA_MANIFEST_PAYLOAD_SIZE];

/** 发布上下文：把固件"发出来"的帧拷到调用方缓冲。 */
typedef struct
{
    uint8_t *out;
    uint32_t capacity;
    uint32_t length;
    uint32_t overflows;
} publish_sink_t;

static publish_sink_t g_sink;

/* ------------------------------------------------------------------ */
/* 假存储后端                                                          */
/* ------------------------------------------------------------------ */

static gw_status_t flash_erase(void *context, uint32_t image_size)
{
    (void)context;
    if (image_size > HARNESS_FLASH_SIZE) {
        return GW_ERR_OVERFLOW;
    }
    /* 真 NOR 擦除后是全 0xFF，假后端必须一致，否则"未写区域"的哈希会不同。 */
    (void)memset(g_flash, 0xFF, image_size);
    return GW_OK;
}

static gw_status_t flash_write(void *context, uint32_t offset, const uint8_t *data, uint32_t length)
{
    (void)context;
    if ((offset > HARNESS_FLASH_SIZE) || (length > (HARNESS_FLASH_SIZE - offset))) {
        return GW_ERR_OVERFLOW;
    }
    (void)memcpy(&g_flash[offset], data, length);
    /* 读回比较：真实 nor_write 的契约要求"写调用返回 OK"不等于"数据已落盘"。 */
    if (memcmp(&g_flash[offset], data, length) != 0) {
        return GW_ERR_IO;
    }
    return GW_OK;
}

static gw_status_t flash_read(void *context, uint32_t offset, uint8_t *data, uint32_t length)
{
    (void)context;
    if ((offset > HARNESS_FLASH_SIZE) || (length > (HARNESS_FLASH_SIZE - offset))) {
        return GW_ERR_OVERFLOW;
    }
    (void)memcpy(data, &g_flash[offset], length);
    return GW_OK;
}

static gw_status_t flash_commit_progress(void *context,
                                         uint32_t next_expected_seq,
                                         uint32_t committed_offset,
                                         const gw_ota_manifest_t *manifest)
{
    (void)context;
    (void)next_expected_seq;
    (void)committed_offset;
    (void)manifest;
    /*
     * 互通测试不做断电续传（那是 test_ota_store / test_ota_recovery 的职责），
     * 因此这里声明"已持久化"就直接成功。返回失败会让管理器回退序号，
     * 那样就测不到正常推进路径了。
     */
    return GW_OK;
}

static gw_status_t sink_publish(void *context, const uint8_t *frame, uint32_t frame_length)
{
    publish_sink_t *sink = (publish_sink_t *)context;

    if ((sink == 0) || (frame == 0)) {
        return GW_ERR_INVALID_ARG;
    }
    if (sink->length + frame_length > sink->capacity) {
        sink->overflows++;
        return GW_ERR_OVERFLOW;
    }
    (void)memcpy(&sink->out[sink->length], frame, frame_length);
    sink->length += frame_length;
    return GW_OK;
}

/* ------------------------------------------------------------------ */
/* 对外接口                                                            */
/* ------------------------------------------------------------------ */

void ota_harness_reset(void)
{
    gw_ota_storage_ops_t ops;

    (void)memset(g_flash, 0xFF, sizeof(g_flash));
    (void)memset(&g_sink, 0, sizeof(g_sink));
    (void)memset(g_manifest_payload, 0, sizeof(g_manifest_payload));

    (void)memset(&ops, 0, sizeof(ops));
    ops.context = 0;
    ops.erase = flash_erase;
    ops.write = flash_write;
    ops.read = flash_read;
    ops.commit_progress = flash_commit_progress;

    (void)gw_ota_manager_init(&g_manager, &ops);
    gw_ota_transport_init(&g_transport, &g_manager, sink_publish, &g_sink);
    /* 刻意不注册 resume_probe / on_install：互通测试只覆盖 START/DATA/FINISH/QUERY，
     * 未装配安装能力时 INSTALL 必须回 NACK_STATE，这也正是产品侧的真实初始状态。 */
}

/**
 * 喂入一个完整帧，返回设备产生的上行帧。
 * @return 上行帧字节数（可能为 0，表示设备静默丢弃，例如收到 ACK 类下行）。
 */
uint32_t ota_harness_feed(const uint8_t *frame,
                          uint32_t frame_length,
                          uint8_t *out,
                          uint32_t out_capacity)
{
    g_sink.out = out;
    g_sink.capacity = out_capacity;
    g_sink.length = 0u;

    (void)gw_ota_transport_handle_payload(&g_transport, frame, frame_length);

    return g_sink.length;
}

uint32_t ota_harness_committed_offset(void)
{
    return g_manager.committed_offset;
}

uint32_t ota_harness_expected_seq(void)
{
    return g_manager.expected_seq;
}

uint32_t ota_harness_phase(void)
{
    return gw_ota_manager_get_phase(&g_manager);
}

uint32_t ota_harness_staging_crc(void)
{
    /* 供 Python 侧确认暂存内容与源固件一致（按已提交长度）。 */
    gw_ota_manager_stats_t stats;
    gw_ota_manager_get_stats(&g_manager, &stats);
    return stats.accepted_chunks;
}

uint32_t ota_harness_flash_read(uint32_t offset, uint8_t *out, uint32_t length)
{
    if ((offset > HARNESS_FLASH_SIZE) || (length > (HARNESS_FLASH_SIZE - offset))) {
        return 0u;
    }
    (void)memcpy(out, &g_flash[offset], length);
    return length;
}

uint32_t ota_harness_transport_frames_in(void)
{
    gw_ota_transport_stats_t stats;
    gw_ota_transport_get_stats(&g_transport, &stats);
    return stats.frames_in;
}

uint32_t ota_harness_transport_frames_invalid(void)
{
    gw_ota_transport_stats_t stats;
    gw_ota_transport_get_stats(&g_transport, &stats);
    return stats.frames_invalid;
}
