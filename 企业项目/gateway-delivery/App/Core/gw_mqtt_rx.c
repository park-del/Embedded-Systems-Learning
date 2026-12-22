/**
 ******************************************************************************
 * @file    gw_mqtt_rx.c
 * @brief   ESP AT 下行载荷解析
 * @details 逐 B 识别 MQTT 接收通知，按声明长度提取二进制载荷并提交回调。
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
#include "gw_mqtt_rx.h"

#include <string.h>

/* ESP-AT 下行 URC 按 DataLen 解析，不以 \r\n 切分二进制载荷。
 * 逐字节推进；超长载荷完整消费后重同步。
 * 离开 PAYLOAD/DISCARD 时清空前缀窗口。
 */

/** 用于识别 URC 前缀的滚动窗口长度。 */
#define GW_MQTT_RX_HISTORY_BYTES 16u
/** MQTT 订阅 URC 的完整前缀（含结尾冒号）。 */
#define GW_MQTT_SUBRECV_MARKER "+MQTTSUBRECV:"
/** TCP 透传 URC 的前缀（CIPMUX=0 单连接，长度字段紧跟其后）。 */
#define GW_MQTT_IPD_MARKER "+IPD,"
/* 检查 MQTT URC 长度字段中的 ASCII 数字。 */
static uint8_t rx_is_digit(uint8_t byte)
{
    return ((byte >= (uint8_t)'0') && (byte <= (uint8_t)'9')) ? 1u : 0u;
}

/* 滚动保存解析前缀及故障诊断所需的最近字节。 */
static void rx_history_push(gw_mqtt_rx_t *rx, uint8_t byte)
{
    if (rx->history_length < (uint8_t)GW_MQTT_RX_HISTORY_BYTES) {
        rx->history[rx->history_length] = byte;
        rx->history_length++;
        return;
    }

    for (uint8_t i = 1u; i < (uint8_t)GW_MQTT_RX_HISTORY_BYTES; ++i) {
        rx->history[i - 1u] = rx->history[i];
    }
    rx->history[GW_MQTT_RX_HISTORY_BYTES - 1u] = byte;
}

/* 从滚动历史检查是否匹配已知 URC 前缀。 */
static uint8_t rx_history_ends_with(const gw_mqtt_rx_t *rx, const char *token, uint8_t token_length)
{
    const uint8_t *tail;

    if (rx->history_length < token_length) {
        return 0u;
    }

    tail = &rx->history[(uint8_t)(rx->history_length - token_length)];
    for (uint8_t i = 0u; i < token_length; ++i) {
        if (tail[i] != (uint8_t)token[i]) {
            return 0u;
        }
    }
    return 1u;
}

/* 返回扫描状态，等待下一条可识别的消息前缀。 */
static void rx_enter_scan(gw_mqtt_rx_t *rx)
{
    rx->state = GW_MQTT_RX_STATE_SCAN;
    rx->history_length = 0u;
    rx->topic_length = 0u;
    rx->expected_length = 0u;
    rx->received_length = 0u;
    rx->source = GW_MQTT_RX_SOURCE_NONE;
    rx->message.truncated = 0u;
}

/* 记录解析异常并重置当前接收状态。 */
static void rx_parse_error(gw_mqtt_rx_t *rx)
{
    rx->stats.parse_errors++;
    rx_enter_scan(rx);
}

/* 向上层分发一条完整 MQTT 消息。 */
static void rx_dispatch(gw_mqtt_rx_t *rx)
{
    rx->message.source = rx->source;
    rx->message.topic_length = rx->topic_length;
    if (rx->topic_length < (uint16_t)GW_MQTT_RX_TOPIC_MAX) {
        rx->message.topic[rx->topic_length] = '\0';
    } else {
        rx->message.topic[GW_MQTT_RX_TOPIC_MAX - 1u] = '\0';
    }
    rx->message.payload_length = rx->expected_length;

    rx->stats.messages++;
    if (rx->message.truncated != 0u) {
        rx->stats.truncated_messages++;
    }

    if (rx->callback != 0) {
        rx->callback(rx->callback_context, &rx->message);
    }

    rx_enter_scan(rx);
}

/**
 * @brief 载荷开始前的公共入口：决定进入收数据态还是丢弃态。
 *
 * 声明长度超过缓冲容量时进入 DISCARD，仍然是"精确消费 DataLen 字节"，
 * 超长消息继续消费但不存储，保留下一帧同步并向上层报告 truncated。
 */
static void rx_begin_payload(gw_mqtt_rx_t *rx)
{
    rx->received_length = 0u;
    rx->message.topic_length = 0u;
    rx->message.payload_length = 0u;
    rx->message.truncated = 0u;

    if (rx->expected_length == 0u) {
        rx_dispatch(rx);
        return;
    }

    if (rx->expected_length > (uint32_t)GW_MQTT_RX_PAYLOAD_MAX) {
        rx->message.truncated = 1u;
        rx->state = GW_MQTT_RX_STATE_DISCARD;
        return;
    }

    rx->state = GW_MQTT_RX_STATE_PAYLOAD;
}

/* 推进单字节解析状态，二进制载荷按声明长度收齐。 */
/* 串口字节流解析
 * 串口读块的边界与 MQTT 消息边界无关，解析状态跨调用保留。
 * 载荷按声明长度接收，允许包含二进制 0。
 */
static void rx_feed_one(gw_mqtt_rx_t *rx, uint8_t byte)
{
    switch (rx->state) {
    case GW_MQTT_RX_STATE_SCAN: {
        rx_history_push(rx, byte);

        if (rx_history_ends_with(rx, GW_MQTT_SUBRECV_MARKER,
                                 (uint8_t)(sizeof(GW_MQTT_SUBRECV_MARKER) - 1u)) != 0u) {
            rx->source = GW_MQTT_RX_SOURCE_SUBRECV;
            rx->topic_length = 0u;
            rx->expected_length = 0u;
            rx->received_length = 0u;
            rx->message.truncated = 0u;
            rx->state = GW_MQTT_RX_STATE_LINK_ID;
        } else if (rx_history_ends_with(rx, GW_MQTT_IPD_MARKER,
                                        (uint8_t)(sizeof(GW_MQTT_IPD_MARKER) - 1u)) != 0u) {
            rx->source = GW_MQTT_RX_SOURCE_IPD;
            rx->topic_length = 0u;
            rx->expected_length = 0u;
            rx->received_length = 0u;
            rx->message.truncated = 0u;
            rx->state = GW_MQTT_RX_STATE_IPD_LENGTH;
        }
        break;
    }

    case GW_MQTT_RX_STATE_LINK_ID:
        /* LinkID 只用于区分多连接，本项目固定单连接，因此只消费不保存。 */
        if (byte == (uint8_t)',') {
            rx->state = GW_MQTT_RX_STATE_TOPIC_OPEN;
        } else if (rx_is_digit(byte) == 0u) {
            rx_parse_error(rx);
        }
        break;

    case GW_MQTT_RX_STATE_TOPIC_OPEN:
        if (byte == (uint8_t)'"') {
            rx->topic_length = 0u;
            rx->state = GW_MQTT_RX_STATE_TOPIC;
        } else {
            rx_parse_error(rx);
        }
        break;

    case GW_MQTT_RX_STATE_TOPIC:
        if (byte == (uint8_t)'"') {
            rx->state = GW_MQTT_RX_STATE_TOPIC_CLOSE;
        } else if (rx->topic_length < (uint16_t)(GW_MQTT_RX_TOPIC_MAX - 1u)) {
            /*
             * 超长主题截断存储：主题长度不影响帧同步，
             * 而中途放弃会让解析器在头字段里重新扫描，风险更大。
             */
            rx->message.topic[rx->topic_length] = (char)byte;
            rx->topic_length++;
        } else {
            rx->stats.discarded_bytes++;
        }
        break;

    case GW_MQTT_RX_STATE_TOPIC_CLOSE:
        if (byte == (uint8_t)',') {
            rx->expected_length = 0u;
            rx->state = GW_MQTT_RX_STATE_LENGTH;
        } else {
            rx_parse_error(rx);
        }
        break;

    case GW_MQTT_RX_STATE_LENGTH:
        if (rx_is_digit(byte) != 0u) {
            /* 超限立即拒绝，因此 expected_length 不会超过上限，乘 10 不会溢出。 */
            uint32_t next = (rx->expected_length * 10u) + (uint32_t)(byte - (uint8_t)'0');
            if (next > (uint32_t)GW_MQTT_RX_MAX_DECLARED_LENGTH) {
                rx_parse_error(rx);
                break;
            }
            rx->expected_length = next;
        } else if (byte == (uint8_t)',') {
            /* +MQTTSUBRECV:<LinkID>,"topic",<DataLen>,<Data> 中的逗号分隔载荷。
             * 载荷字节可含 0x00、CR、LF，按长度接收。
             */
            rx_begin_payload(rx);
        } else if (byte == (uint8_t)'\n') {
            rx_begin_payload(rx);
        } else if (byte == (uint8_t)'\r') {
            rx->state = GW_MQTT_RX_STATE_HEADER_EOL;
        } else {
            rx_parse_error(rx);
        }
        break;

    case GW_MQTT_RX_STATE_IPD_LENGTH:
        if (rx_is_digit(byte) != 0u) {
            uint32_t next = (rx->expected_length * 10u) + (uint32_t)(byte - (uint8_t)'0');
            if (next > (uint32_t)GW_MQTT_RX_MAX_DECLARED_LENGTH) {
                rx_parse_error(rx);
                break;
            }
            rx->expected_length = next;
        } else if (byte == (uint8_t)':') {
            rx_begin_payload(rx);
        } else {
            rx_parse_error(rx);
        }
        break;

    case GW_MQTT_RX_STATE_HEADER_EOL:
        if (byte == (uint8_t)'\n') {
            rx_begin_payload(rx);
        } else {
            rx_parse_error(rx);
        }
        break;

    case GW_MQTT_RX_STATE_PAYLOAD:
        rx->message.payload[rx->received_length] = byte;
        rx->received_length++;
        if (rx->received_length >= rx->expected_length) {
            rx_dispatch(rx);
        }
        break;

    case GW_MQTT_RX_STATE_DISCARD:
        rx->received_length++;
        if (rx->received_length >= rx->expected_length) {
            rx_dispatch(rx);
        }
        break;

    default:
        rx_parse_error(rx);
        break;
    }
}

/* 初始化 URC 解析上下文和消息回调。 */
void gw_mqtt_rx_init(gw_mqtt_rx_t *rx, gw_mqtt_rx_callback_t callback, void *context)
{
    if (rx == 0) {
        return;
    }

    memset(rx, 0, sizeof(*rx));
    rx->callback = callback;
    rx->callback_context = context;
    rx_enter_scan(rx);
}

/* 丢弃解析中的半条消息并回到扫描状态。 */
void gw_mqtt_rx_reset(gw_mqtt_rx_t *rx)
{
    if (rx == 0) {
        return;
    }
    rx_enter_scan(rx);
}

/* 清除 MQTT 接收统计，不改变解析状态。 */
void gw_mqtt_rx_reset_stats(gw_mqtt_rx_t *rx)
{
    if (rx == 0) {
        return;
    }
    memset(&rx->stats, 0, sizeof(rx->stats));
}

/* 把一个串口字节交给 MQTT 状态机。 */
void gw_mqtt_rx_feed_byte(gw_mqtt_rx_t *rx, uint8_t byte)
{
    if (rx == 0) {
        return;
    }
    rx_feed_one(rx, byte);
}

/* 连续喂入一段串口数据，允许数据在任意位置断开。 */
void gw_mqtt_rx_feed(gw_mqtt_rx_t *rx, const uint8_t *data, uint32_t length)
{
    if ((rx == 0) || (data == 0)) {
        return;
    }

    for (uint32_t i = 0u; i < length; ++i) {
        rx_feed_one(rx, data[i]);
    }
}

/* 复制 MQTT 字节流解析统计。 */
void gw_mqtt_rx_get_stats(const gw_mqtt_rx_t *rx, gw_mqtt_rx_stats_t *stats)
{
    if ((rx == 0) || (stats == 0)) {
        return;
    }
    *stats = rx->stats;
}

/* 返回 MQTT 字节流解析器当前状态。 */
uint8_t gw_mqtt_rx_get_state(const gw_mqtt_rx_t *rx)
{
    return (rx == 0) ? (uint8_t)GW_MQTT_RX_STATE_SCAN : rx->state;
}

/* 查询解析器是否仍处于一条 MQTT 消息内部。 */
uint8_t gw_mqtt_rx_in_message(const gw_mqtt_rx_t *rx)
{
    if (rx == 0) {
        return 0u;
    }

    switch (rx->state) {
    case GW_MQTT_RX_STATE_SCAN:
        return 0u;
    case GW_MQTT_RX_STATE_PAYLOAD:
    case GW_MQTT_RX_STATE_DISCARD:
        return 1u;
    default:
        /* 头字段已部分收下，属于半包，链路仍在本条 URC 内部。 */
        return 1u;
    }
}
