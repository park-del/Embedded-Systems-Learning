/**
 ******************************************************************************
 * @file    gw_ota_transport.c
 * @brief   OTA 消息传输适配
 * @details 分派控制消息并发布应答、状态及启动确认，通过回调衔接下载和安装请求。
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

#include <string.h>

/* OTA 下行帧在单次调用内完成解析与回包决策。
 * 仅 Magic/版本匹配的帧可能触发回包，避免订阅回环。
 * 回包编码或发送失败只计数；会话进度由管理器独占。
 */

/** 从原始帧头取 transfer_id；长度不足时返回 0。 */
static uint32_t peek_transfer_id(const uint8_t *payload, uint32_t length)
{
    if (length < GW_OTA_FRAME_HEADER_SIZE) {
        return 0u;
    }

    return ((uint32_t)payload[4] << 24u) |
           ((uint32_t)payload[5] << 16u) |
           ((uint32_t)payload[6] << 8u) |
           ((uint32_t)payload[7]);
}

/* 判断输入是否具有 OTA 专用帧头。 */
uint8_t gw_ota_transport_looks_like_frame(const uint8_t *payload, uint32_t length)
{
    if ((payload == 0) || (length < GW_OTA_FRAME_HEADER_SIZE)) {
        return 0u;
    }
    if ((payload[0] != GW_OTA_FRAME_MAGIC_0) || (payload[1] != GW_OTA_FRAME_MAGIC_1)) {
        return 0u;
    }
    return (payload[2] == GW_OTA_PROTOCOL_VERSION) ? 1u : 0u;
}

/* 把 OTA 传输状态变化交给已注册的应用回调。 */
static void notify_event(gw_ota_transport_t *transport,
                         uint8_t event,
                         uint32_t transfer_id,
                         uint8_t result_code)
{
    if (transport->on_event != 0) {
        transport->on_event(transport->event_context, event, transfer_id, result_code);
    }
}

/* 编码 OTA 响应并交给底层发布回调。 */
static gw_status_t publish_frame(gw_ota_transport_t *transport, uint32_t frame_length)
{
    gw_status_t status;

    if (transport->publish == 0) {
        transport->stats.response_failures++;
        return GW_ERR_NOT_READY;
    }

    status = transport->publish(transport->publish_context, transport->response, frame_length);
    if (status != GW_OK) {
        transport->stats.response_failures++;
        return status;
    }

    transport->stats.responses_sent++;
    return GW_OK;
}

/* 按原命令和包序号构造 OTA 应答。 */
static gw_status_t send_ack(gw_ota_transport_t *transport, const gw_ota_ack_t *ack)
{
    uint8_t payload[GW_OTA_ACK_PAYLOAD_SIZE];
    uint16_t payload_length = 0u;
    size_t frame_length = 0u;
    gw_status_t status;

    status = gw_ota_ack_encode(ack, payload, sizeof(payload), &payload_length);
    if (status != GW_OK) {
        return status;
    }

    status = gw_ota_protocol_encode(GW_OTA_CMD_ACK,
                                    ack->transfer_id,
                                    ack->acked_seq,
                                    ack->committed_offset,
                                    payload,
                                    payload_length,
                                    transport->response,
                                    sizeof(transport->response),
                                    &frame_length);
    if (status != GW_OK) {
        return status;
    }

    return publish_frame(transport, (uint32_t)frame_length);
}

/** 构造一个"只有拒绝码"的空 ACK，用于帧结构本身不可信的场合。 */
static void fill_reject_ack(gw_ota_ack_t *ack, uint32_t transfer_id, uint8_t result_code)
{
    (void)memset(ack, 0, sizeof(*ack));
    ack->transfer_id = transfer_id;
    ack->result_code = result_code;
}

/* 读取管理器状态并发送 OTA 状态帧。 */
gw_status_t gw_ota_transport_publish_status(gw_ota_transport_t *transport)
{
    gw_ota_status_t status_report;
    gw_status_t status;

    if ((transport == 0) || (transport->manager == 0)) {
        return GW_ERR_INVALID_ARG;
    }

    status = gw_ota_manager_query(transport->manager, &status_report);
    if (status != GW_OK) {
        return status;
    }

    return gw_ota_transport_publish_status_fields(transport,
                                                 status_report.transfer_id,
                                                 status_report.phase,
                                                 status_report.result_code,
                                                 status_report.committed_offset,
                                                 status_report.firmware_size,
                                                 status_report.image_version);
}

/* 按调用方提供的字段发送 OTA 状态帧。 */
gw_status_t gw_ota_transport_publish_status_fields(gw_ota_transport_t *transport,
                                                  uint32_t transfer_id,
                                                  uint8_t phase,
                                                  uint8_t result_code,
                                                  uint32_t committed_offset,
                                                  uint32_t firmware_size,
                                                  uint32_t image_version)
{
    gw_ota_status_t status_report;
    uint8_t payload[GW_OTA_STATUS_PAYLOAD_SIZE];
    uint16_t payload_length = 0u;
    size_t frame_length = 0u;
    gw_status_t status;

    if (transport == 0) {
        return GW_ERR_INVALID_ARG;
    }

    status_report.transfer_id = transfer_id;
    status_report.phase = phase;
    status_report.result_code = result_code;
    status_report.committed_offset = committed_offset;
    status_report.firmware_size = firmware_size;
    status_report.image_version = image_version;

    status = gw_ota_status_encode(&status_report, payload, sizeof(payload), &payload_length);
    if (status != GW_OK) {
        return status;
    }

    status = gw_ota_protocol_encode(GW_OTA_CMD_STATUS,
                                    status_report.transfer_id,
                                    0u,
                                    status_report.committed_offset,
                                    payload,
                                    payload_length,
                                    transport->response,
                                    sizeof(transport->response),
                                    &frame_length);
    if (status != GW_OK) {
        return status;
    }

    return publish_frame(transport, (uint32_t)frame_length);
}

/* 解码 OTA 命令并分派给接收状态机或安装回调。 */
gw_status_t gw_ota_transport_handle_payload(gw_ota_transport_t *transport,
                                            const uint8_t *payload,
                                            uint32_t length)
{
    gw_ota_frame_t frame;
    gw_ota_ack_t ack;
    gw_status_t status;

    if ((transport == 0) || (transport->manager == 0)) {
        return GW_ERR_INVALID_ARG;
    }
    if ((payload == 0) || (length == 0u)) {
        transport->stats.frames_invalid++;
        return GW_OK;
    }

    /* 不是本协议帧就静默丢弃：避免主题上任何无关消息都触发回包。 */
    if (gw_ota_transport_looks_like_frame(payload, length) == 0u) {
        transport->stats.frames_invalid++;
        return GW_OK;
    }

    status = gw_ota_protocol_decode(payload, length, &frame);
    if (status != GW_OK) {
        transport->stats.frames_invalid++;
        fill_reject_ack(&ack, peek_transfer_id(payload, length), GW_OTA_RESULT_NACK_BAD_FRAME);
        return send_ack(transport, &ack);
    }

    /*
     * ACK/STATUS/BOOT_CONFIRM 属于 MCU -> PC 方向。下行收到说明服务器把上行帧
     * 又贴回来了（或主题配置反了），必须静默丢弃，否则两端会互相回应形成回环。
     */
    if ((frame.type == GW_OTA_CMD_ACK) || (frame.type == GW_OTA_CMD_STATUS) ||
        (frame.type == GW_OTA_CMD_BOOT_CONFIRM)) {
        transport->stats.frames_invalid++;
        return GW_OK;
    }

    transport->stats.frames_in++;

    switch (frame.type) {
    case GW_OTA_CMD_START: {
        gw_ota_manifest_t manifest;
        uint32_t persisted_offset = 0u;
        uint8_t resumed = 0u;

        if (gw_ota_manifest_decode(frame.payload, frame.payload_length, &manifest) != GW_OK) {
            fill_reject_ack(&ack, frame.transfer_id, GW_OTA_RESULT_NACK_RANGE);
            return send_ack(transport, &ack);
        }

        /*
         * 只有"当前没有任何活会话"时才考虑按持久化进度续传；已活会话下
         * gw_ota_manager_start 本身就是幂等的，交给它处理更准确。
         */
        if ((transport->resume_probe != 0) &&
            (gw_ota_manager_get_phase(transport->manager) == GW_OTA_PHASE_EMPTY) &&
            (transport->resume_probe(transport->resume_probe_context, &manifest,
                                     &persisted_offset) == GW_OK)) {
            (void)gw_ota_manager_resume(transport->manager, frame.transfer_id, &manifest,
                                        persisted_offset, &ack);
            resumed = 1u;
        }

        if (resumed == 0u) {
            (void)gw_ota_manager_start(transport->manager, frame.transfer_id, &manifest, &ack);
        }

        notify_event(transport,
                     (resumed != 0u) ? GW_OTA_TRANSPORT_EVENT_RESUMED
                                     : GW_OTA_TRANSPORT_EVENT_STARTED,
                     frame.transfer_id,
                     ack.result_code);
        return send_ack(transport, &ack);
    }

    case GW_OTA_CMD_DATA:
        (void)gw_ota_manager_accept_data(transport->manager, &frame, &ack);
        return send_ack(transport, &ack);

    case GW_OTA_CMD_FINISH:
        (void)gw_ota_manager_finish(transport->manager, frame.transfer_id, &ack);
        if (ack.result_code == GW_OTA_RESULT_OK) {
            notify_event(transport, GW_OTA_TRANSPORT_EVENT_FINISHED,
                         frame.transfer_id, ack.result_code);
        }
        return send_ack(transport, &ack);

    case GW_OTA_CMD_CANCEL:
        (void)gw_ota_manager_cancel(transport->manager, frame.transfer_id, &ack);
        if (ack.result_code == GW_OTA_RESULT_OK) {
            notify_event(transport, GW_OTA_TRANSPORT_EVENT_CANCELLED,
                         frame.transfer_id, ack.result_code);
        }
        return send_ack(transport, &ack);

    case GW_OTA_CMD_QUERY:
        return gw_ota_transport_publish_status(transport);

    case GW_OTA_CMD_INSTALL: {
        gw_ota_install_request_t request;

        if (gw_ota_install_request_decode(frame.payload, frame.payload_length, &request) != GW_OK) {
            fill_reject_ack(&ack, frame.transfer_id, GW_OTA_RESULT_NACK_RANGE);
            return send_ack(transport, &ack);
        }
        if (transport->on_install == 0) {
            /* 未装配安装能力：明确拒绝，绝不能让服务器以为设备接受了安装。 */
            fill_reject_ack(&ack, frame.transfer_id, GW_OTA_RESULT_NACK_STATE);
            return send_ack(transport, &ack);
        }

        fill_reject_ack(&ack, frame.transfer_id, GW_OTA_RESULT_NACK_STATE);
        if (transport->on_install(transport->install_context, request.image_version, &ack) != GW_OK) {
            /* 回调内部异常一律归为 NACK_METADATA，避免把半成品结果当成成功。 */
            fill_reject_ack(&ack, frame.transfer_id, GW_OTA_RESULT_NACK_METADATA);
        }
        ack.transfer_id = frame.transfer_id;
        return send_ack(transport, &ack);
    }

    default:
        /*
         * 解码器过滤非法类型；兜底分支仍返回 BAD_FRAME，不静默丢帧。
         */
        fill_reject_ack(&ack, frame.transfer_id, GW_OTA_RESULT_NACK_BAD_FRAME);
        return send_ack(transport, &ack);
    }
}

/* 按 Topic 筛选 OTA 消息，再处理载荷。 */
gw_status_t gw_ota_transport_handle_message(gw_ota_transport_t *transport,
                                            const char *topic,
                                            const uint8_t *payload,
                                            uint32_t length,
                                            const char *expected_topic)
{
    if ((transport == 0) || (topic == 0) || (expected_topic == 0)) {
        return GW_ERR_INVALID_ARG;
    }

    if (strcmp(topic, expected_topic) != 0) {
        transport->stats.wrong_topic++;
        return GW_OK;
    }

    return gw_ota_transport_handle_payload(transport, payload, length);
}

/* 绑定 OTA 管理器、设备身份和传输回调。 */
void gw_ota_transport_init(gw_ota_transport_t *transport,
                           gw_ota_manager_t *manager,
                           gw_ota_transport_publish_fn publish,
                           void *publish_context)
{
    if (transport == 0) {
        return;
    }

    (void)memset(transport, 0, sizeof(*transport));
    transport->manager = manager;
    transport->publish = publish;
    transport->publish_context = publish_context;
}

/* 配置 OTA 接收会话的续传匹配回调。 */
void gw_ota_transport_set_resume_probe(gw_ota_transport_t *transport,
                                       gw_ota_transport_resume_probe_fn probe,
                                       void *context)
{
    if (transport == 0) {
        return;
    }
    transport->resume_probe = probe;
    transport->resume_probe_context = context;
}

/* 绑定 OTA 传输事件回调。 */
void gw_ota_transport_set_event_handler(gw_ota_transport_t *transport,
                                        gw_ota_transport_event_fn handler,
                                        void *context)
{
    if (transport == 0) {
        return;
    }
    transport->on_event = handler;
    transport->event_context = context;
}

/* 绑定 OTA 安装请求的处理回调。 */
void gw_ota_transport_set_install_handler(gw_ota_transport_t *transport,
                                          gw_ota_transport_install_fn handler,
                                          void *context)
{
    if (transport == 0) {
        return;
    }
    transport->on_install = handler;
    transport->install_context = context;
}

/* 向后端报告试运行固件的启动确认结果。 */
gw_status_t gw_ota_transport_publish_boot_confirm(gw_ota_transport_t *transport,
                                                  uint32_t image_version,
                                                  uint8_t trial_attempts)
{
    gw_ota_boot_confirm_t confirm;
    uint8_t payload[GW_OTA_BOOT_CONFIRM_PAYLOAD_SIZE];
    uint16_t payload_length = 0u;
    size_t frame_length = 0u;
    gw_status_t status;

    if (transport == 0) {
        return GW_ERR_INVALID_ARG;
    }

    confirm.image_version = image_version;
    confirm.trial_attempts = trial_attempts;

    status = gw_ota_boot_confirm_encode(&confirm, payload, sizeof(payload), &payload_length);
    if (status != GW_OK) {
        return status;
    }

    /*
     * transfer_id 传 0：BOOT_CONFIRM 发生在复位之后，RAM 里的会话早已丢失，
     * 而持久化记录里也不保存 transfer_id（每轮由服务器新分配）。服务器应按
     * "设备 ID + 镜像版本号"而不是 transfer_id 来对齐这次确认。
     */
    status = gw_ota_protocol_encode(GW_OTA_CMD_BOOT_CONFIRM,
                                    0u,
                                    0u,
                                    0u,
                                    payload,
                                    payload_length,
                                    transport->response,
                                    sizeof(transport->response),
                                    &frame_length);
    if (status != GW_OK) {
        return status;
    }

    return publish_frame(transport, (uint32_t)frame_length);
}

/* 读取 OTA 传输层统计。 */
void gw_ota_transport_get_stats(const gw_ota_transport_t *transport,
                                gw_ota_transport_stats_t *stats)
{
    if ((transport == 0) || (stats == 0)) {
        return;
    }
    *stats = transport->stats;
}
