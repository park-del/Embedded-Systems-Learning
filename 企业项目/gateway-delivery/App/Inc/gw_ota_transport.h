/**
 ******************************************************************************
 * @file    gw_ota_transport.h
 * @brief   OTA 消息传输适配接口
 * @details 声明类型、参数及调用接口。分派控制消息并发布应答、状态及启动确认，通过回调衔接下载和安装请求。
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
#ifndef GW_OTA_TRANSPORT_H
#define GW_OTA_TRANSPORT_H

/* MQTT OTA 帧与 gw_ota_manager 会话状态机之间的传输适配。
 * publish 回调发送 ACK/STATUS；Flash 和会话状态由 gw_ota_manager 管理。
 * 仅 Magic/版本正确的协议帧触发回包；CRC 错误回 NACK_BAD_FRAME。
 * 下行 ACK/STATUS 静默丢弃，避免订阅回环。
 */

#include "gw_error.h"
#include "gw_ota_manager.h"
#include "gw_ota_protocol.h"

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 静态上行响应缓冲；ACK、STATUS 和 BOOT_CONFIRM 均小于此值。 */
#define GW_OTA_TRANSPORT_RESPONSE_SIZE 96u

/** 上行帧发送回调；返回非 GW_OK 表示发送失败，本层只计数不重试。 */
typedef gw_status_t (*gw_ota_transport_publish_fn)(void *context,
                                                   const uint8_t *frame,
                                                   uint32_t frame_length);

/**
 * @brief 复位续传探测回调。
 * @note OTA_START 重发时，GW_OK 和 persisted_offset 指示暂存区可续传；
 *       否则启动新会话并擦除暂存区。
 */
typedef gw_status_t (*gw_ota_transport_resume_probe_fn)(void *context,
                                                        const gw_ota_manifest_t *manifest,
                                                        uint32_t *persisted_offset);

/** 会话事件类型。 */
#define GW_OTA_TRANSPORT_EVENT_STARTED 1u
#define GW_OTA_TRANSPORT_EVENT_RESUMED 2u
#define GW_OTA_TRANSPORT_EVENT_FINISHED 3u
#define GW_OTA_TRANSPORT_EVENT_CANCELLED 4u

/* 会话事件回调；上层据此同步 DOWNLOAD_READY 或 EMPTY 元数据。 */
typedef void (*gw_ota_transport_event_fn)(void *context,
                                          uint8_t event,
                                          uint32_t transfer_id,
                                          uint8_t result_code);

/**
 * @brief OTA_INSTALL 回调。
 * @param target_version 服务器请求安装的镜像版本。
 * @param ack 应填写 result_code；默认 NACK_STATE，transfer_id 由传输层补齐。
 * @note 安装涉及恢复镜像、INSTALL_PENDING 和复位，由应用层处理。
 */
typedef gw_status_t (*gw_ota_transport_install_fn)(void *context,
                                                   uint32_t target_version,
                                                   gw_ota_ack_t *ack);

/** 传输层统计。 */
typedef struct
{
    uint32_t frames_in;
    uint32_t frames_invalid;
    uint32_t wrong_topic;
    uint32_t responses_sent;
    uint32_t response_failures;
} gw_ota_transport_stats_t;

/** 传输层上下文。 */
typedef struct
{
    gw_ota_manager_t *manager;
    gw_ota_transport_publish_fn publish;
    void *publish_context;
    gw_ota_transport_resume_probe_fn resume_probe;
    void *resume_probe_context;
    gw_ota_transport_event_fn on_event;
    void *event_context;
    gw_ota_transport_install_fn on_install;
    void *install_context;
    /** 上行帧组装缓冲，避免在任务栈上临时开缓冲区。 */
    uint8_t response[GW_OTA_TRANSPORT_RESPONSE_SIZE];
    gw_ota_transport_stats_t stats;
} gw_ota_transport_t;

/** 绑定会话管理器与上行回调。 */
void gw_ota_transport_init(gw_ota_transport_t *transport,
                           gw_ota_manager_t *manager,
                           gw_ota_transport_publish_fn publish,
                           void *publish_context);

/**
 * @brief 处理一条 MQTT 下行载荷。
 *
 * 无论会话层接受还是拒绝，都会尝试回一帧 ACK；返回值为"本次处理链路"的状态，
 * 会话层的业务拒绝通过 ACK 的 result_code 表达，不算处理失败。
 */
gw_status_t gw_ota_transport_handle_payload(gw_ota_transport_t *transport,
                                            const uint8_t *payload,
                                            uint32_t length);

/**
 * @brief 带主题校验的入口：只有 topic 等于 expected_topic 才交给会话层处理。
 */
gw_status_t gw_ota_transport_handle_message(gw_ota_transport_t *transport,
                                            const char *topic,
                                            const uint8_t *payload,
                                            uint32_t length,
                                            const char *expected_topic);

/** 主动上报一帧 OTA_STATUS（例如上电、安装前、空闲心跳）。 */
gw_status_t gw_ota_transport_publish_status(gw_ota_transport_t *transport);

/* 用调用方给定字段上报 OTA_STATUS，供复位后恢复持久化状态。
 * RAM 会话复位后为 phase=EMPTY、transfer_id=0；安装/试运行/回滚取自元数据。
 */
gw_status_t gw_ota_transport_publish_status_fields(gw_ota_transport_t *transport,
                                                  uint32_t transfer_id,
                                                  uint8_t phase,
                                                  uint8_t result_code,
                                                  uint32_t committed_offset,
                                                  uint32_t firmware_size,
                                                  uint32_t image_version);

/** 可选：注册复位续传探测回调。 */
void gw_ota_transport_set_resume_probe(gw_ota_transport_t *transport,
                                       gw_ota_transport_resume_probe_fn probe,
                                       void *context);

/** 可选：注册会话事件回调。 */
void gw_ota_transport_set_event_handler(gw_ota_transport_t *transport,
                                        gw_ota_transport_event_fn handler,
                                        void *context);

/**
 * @brief 可选：注册安装请求处理回调。
 *
 * 未注册时收到 OTA_INSTALL 一律回 NACK_STATE——宁可让服务器重试，也不能在
 * 没有安装能力的情况下假装接受。
 */
void gw_ota_transport_set_install_handler(gw_ota_transport_t *transport,
                                          gw_ota_transport_install_fn handler,
                                          void *context);

/**
 * @brief 主动上报 OTA_BOOT_CONFIRM（新镜像试运行自检通过）。
 *
 * 必须在本地已持久化 CONFIRMED 之后调用：设计书 7.4 步骤 8 要求"联网成功不应是
 * 唯一的健康判断"，因此先落盘再上报，上报失败不影响已经生效的确认。
 */
gw_status_t gw_ota_transport_publish_boot_confirm(gw_ota_transport_t *transport,
                                                  uint32_t image_version,
                                                  uint8_t trial_attempts);

/** 读取统计副本。 */
void gw_ota_transport_get_stats(const gw_ota_transport_t *transport,
                                gw_ota_transport_stats_t *stats);

/**
 * @brief 判断载荷是否像一个 OTA 帧。
 *
 * 用于 TCP 透传（+IPD 无主题）场景：按魔数区分 OTA 二进制帧与 JSON 文本命令。
 */
uint8_t gw_ota_transport_looks_like_frame(const uint8_t *payload, uint32_t length);

#ifdef __cplusplus
}
#endif

#endif
