/**
 ******************************************************************************
 * @file    gw_mqtt_rx.h
 * @brief   ESP AT 下行载荷解析接口
 * @details 声明类型、参数及调用接口。逐 B 识别 MQTT 接收通知，按声明长度提取二进制载荷并提交回调。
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
#ifndef GW_MQTT_RX_H
#define GW_MQTT_RX_H

/* ESP-AT MQTT/TCP 下行 URC 的按长度字节流解析器。
 * MQTT: +MQTTSUBRECV:<LinkID>,"<Topic>",<DataLen>,<DataLen 个原始字节>\r\n
 * TCP:  +IPD,<DataLen>:<DataLen 个原始字节>
 * 载荷允许 0x0D/0x0A；feed 可在任意字节处分段。
 * 超长载荷按 DataLen 丢弃后重同步，并报告 truncated。
 */

#include "gw_error.h"

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** 主题字段缓冲长度（含结尾 NUL）。 */
#define GW_MQTT_RX_TOPIC_MAX 96u

/**
 * 单条下行报文载荷缓冲长度。
 *
 * 必须不小于 OTA 单帧总长（GW_OTA_PROTOCOL_MAX_FRAME = 22 + 1024 = 1046），
 * 低于此长度时 OTA 帧会被判为 truncated；gw_ota_transport.h 有编译期断言。
 */
#define GW_MQTT_RX_PAYLOAD_MAX 1088u

/* DataLen 超出可信上限时计数并回到扫描态。
 * 不按畸形长度继续消费，以免串口误码使解析器长期失步。
 */
#define GW_MQTT_RX_MAX_DECLARED_LENGTH 0x00010000u

/** 来源通道。 */
#define GW_MQTT_RX_SOURCE_NONE 0u
#define GW_MQTT_RX_SOURCE_SUBRECV 1u
#define GW_MQTT_RX_SOURCE_IPD 2u

/** 解析器状态。 */
typedef enum
{
    GW_MQTT_RX_STATE_SCAN = 0,
    GW_MQTT_RX_STATE_LINK_ID,
    GW_MQTT_RX_STATE_TOPIC_OPEN,
    GW_MQTT_RX_STATE_TOPIC,
    GW_MQTT_RX_STATE_TOPIC_CLOSE,
    GW_MQTT_RX_STATE_LENGTH,
    GW_MQTT_RX_STATE_IPD_LENGTH,
    GW_MQTT_RX_STATE_HEADER_EOL,
    GW_MQTT_RX_STATE_PAYLOAD,
    GW_MQTT_RX_STATE_DISCARD
} gw_mqtt_rx_state_t;

/** 一条解析完成的下行报文。 */
typedef struct
{
    /** 来源通道，见 GW_MQTT_RX_SOURCE_*。 */
    uint8_t source;
    /** 载荷是否因超过 GW_MQTT_RX_PAYLOAD_MAX 而被丢弃；非 0 时 payload 不可用。 */
    uint8_t truncated;
    /** 主题字符串长度（不含结尾 NUL）；SOURCE_IPD 时恒为 0。 */
    uint16_t topic_length;
    /** 实际载荷长度；truncated 非 0 时为协议声明长度。 */
    uint32_t payload_length;
    uint8_t payload[GW_MQTT_RX_PAYLOAD_MAX];
    char topic[GW_MQTT_RX_TOPIC_MAX];
} gw_mqtt_rx_message_t;

/** 计数统计，用于现场诊断。 */
typedef struct
{
    uint32_t messages;
    uint32_t truncated_messages;
    uint32_t parse_errors;
    uint32_t discarded_bytes;
} gw_mqtt_rx_stats_t;

/** 每完成一条报文回调一次。message 仅在回调期间有效。 */
typedef void (*gw_mqtt_rx_callback_t)(void *context, const gw_mqtt_rx_message_t *message);

/** 解析器运行上下文。 */
typedef struct
{
    gw_mqtt_rx_callback_t callback;
    void *callback_context;
    gw_mqtt_rx_message_t message;
    gw_mqtt_rx_stats_t stats;
    uint32_t expected_length;
    uint32_t received_length;
    uint16_t topic_length;
    uint8_t state;
    uint8_t source;
    /** 最近 16 字节滚动窗口，仅在 SCAN 态用于识别 URC 前缀。 */
    uint8_t history[16];
    uint8_t history_length;
} gw_mqtt_rx_t;

/** 绑定回调并把解析器复位到扫描态。 */
void gw_mqtt_rx_init(gw_mqtt_rx_t *rx, gw_mqtt_rx_callback_t callback, void *context);

/** 复位解析状态与历史窗口；统计计数保留（由 gw_mqtt_rx_reset_stats 清零）。 */
void gw_mqtt_rx_reset(gw_mqtt_rx_t *rx);

/** 清零统计计数。 */
void gw_mqtt_rx_reset_stats(gw_mqtt_rx_t *rx);

/**
 * @brief 喂入一段原始 UART 字节。
 *
 * 允许任意切分；内部逐字节推进状态机。
 */
void gw_mqtt_rx_feed(gw_mqtt_rx_t *rx, const uint8_t *data, uint32_t length);

/** 单字节版本，便于在 UART 中断里直接推进。 */
void gw_mqtt_rx_feed_byte(gw_mqtt_rx_t *rx, uint8_t byte);

/** 读取统计副本。 */
void gw_mqtt_rx_get_stats(const gw_mqtt_rx_t *rx, gw_mqtt_rx_stats_t *stats);

/** 当前状态，便于诊断卡在哪个字段。 */
uint8_t gw_mqtt_rx_get_state(const gw_mqtt_rx_t *rx);

/** 是否处于"已看到 URC 头、正在等载荷"的中间态；上层据此判定链路半包。 */
uint8_t gw_mqtt_rx_in_message(const gw_mqtt_rx_t *rx);

#ifdef __cplusplus
}
#endif

#endif
