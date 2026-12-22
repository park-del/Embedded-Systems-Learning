/**
 ******************************************************************************
 * @file    test_mqtt_rx.c
 * @brief   MQTT 接收解析主机回归
 * @details 构造逐 B、分段及错误消息，检查 payload 与状态恢复。
 *          使用约束与原有说明：
 *          ESP-AT 下行数据报长度驱动解析的契约测试。
 *          重点验证设计书 8 章的硬性要求："按长度回调、不得以 \r\n 截断"，
 *          以及任意字节切分点、超长丢弃后重同步、畸形头重同步等鲁棒性要求。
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

#include <stdio.h>
#include <string.h>



#define CAPTURE_MAX 8u

typedef struct
{
    uint8_t source;
    uint8_t truncated;
    uint16_t topic_length;
    uint32_t payload_length;
    uint8_t payload[GW_MQTT_RX_PAYLOAD_MAX];
    char topic[GW_MQTT_RX_TOPIC_MAX];
} capture_message_t;

static capture_message_t s_captured[CAPTURE_MAX];
static uint32_t s_captured_count;

static int s_failures;

static void expect_u32(const char *label, uint32_t actual, uint32_t expected)
{
    if (actual != expected) {
        (void)fprintf(stderr, "%-52s expected=%lu actual=%lu\n",
                      label, (unsigned long)expected, (unsigned long)actual);
        s_failures++;
    }
}

static void expect_str(const char *label, const char *actual, const char *expected)
{
    if (strcmp(actual, expected) != 0) {
        (void)fprintf(stderr, "%-52s expected=\"%s\" actual=\"%s\"\n", label, expected, actual);
        s_failures++;
    }
}

static void expect_bytes(const char *label,
                         const uint8_t *actual,
                         const uint8_t *expected,
                         uint32_t length)
{
    if (memcmp(actual, expected, length) != 0) {
        (void)fprintf(stderr, "%-52s payload mismatch (%lu bytes)\n", label, (unsigned long)length);
        s_failures++;
    }
}

static void capture_reset(void)
{
    memset(s_captured, 0, sizeof(s_captured));
    s_captured_count = 0u;
}

static void capture_callback(void *context, const gw_mqtt_rx_message_t *message)
{
    capture_message_t *slot;

    (void)context;
    if (s_captured_count >= CAPTURE_MAX) {
        return;
    }

    slot = &s_captured[s_captured_count];
    s_captured_count++;

    slot->source = message->source;
    slot->truncated = message->truncated;
    slot->topic_length = message->topic_length;
    slot->payload_length = message->payload_length;
    (void)memcpy(slot->topic, message->topic, sizeof(slot->topic));

    if ((message->truncated == 0u) && (message->payload_length <= (uint32_t)GW_MQTT_RX_PAYLOAD_MAX)) {
        (void)memcpy(slot->payload, message->payload, message->payload_length);
    }
}

static void feed_text(gw_mqtt_rx_t *rx, const char *text)
{
    gw_mqtt_rx_feed(rx, (const uint8_t *)text, (uint32_t)strlen(text));
}

static void feed_bytes(gw_mqtt_rx_t *rx, const uint8_t *data, uint32_t length)
{
    gw_mqtt_rx_feed(rx, data, length);
}

static uint32_t build_subrecv(uint8_t *output,
                              uint32_t capacity,
                              const char *topic,
                              const uint8_t *payload,
                              uint32_t payload_length)
{
    int written = snprintf((char *)output, capacity, "+MQTTSUBRECV:0,\"%s\",%lu,",
                           topic, (unsigned long)payload_length);

    if ((written <= 0) || ((uint32_t)written + payload_length > capacity)) {
        return 0u;
    }

    if (payload_length > 0u) {
        (void)memcpy(&output[written], payload, payload_length);
    }
    return (uint32_t)written + payload_length;
}

/* 1. 完整 URC 一次性喂入。 */
static void test_single_message(void)
{
    static gw_mqtt_rx_t rx;
    static uint8_t wire[256];
    const uint8_t payload[5] = { 0x01u, 0x02u, 0x03u, 0x04u, 0x05u };
    uint32_t wire_length;
    gw_mqtt_rx_stats_t stats;

    capture_reset();
    gw_mqtt_rx_init(&rx, capture_callback, 0);

    wire_length = build_subrecv(wire, sizeof(wire), "gateway/dev/ota/down", payload, 5u);
    expect_u32("wire built", (wire_length > 0u) ? 1u : 0u, 1u);

    feed_bytes(&rx, wire, wire_length);

    expect_u32("single message count", s_captured_count, 1u);
    expect_u32("single message source", s_captured[0].source, GW_MQTT_RX_SOURCE_SUBRECV);
    expect_u32("single message truncated", s_captured[0].truncated, 0u);
    expect_str("single message topic", s_captured[0].topic, "gateway/dev/ota/down");
    expect_u32("single message topic length", s_captured[0].topic_length, 20u);
    expect_u32("single message payload length", s_captured[0].payload_length, 5u);
    expect_bytes("single message payload", s_captured[0].payload, payload, 5u);

    gw_mqtt_rx_get_stats(&rx, &stats);
    expect_u32("single message stats", stats.messages, 1u);
    expect_u32("single message parse errors", stats.parse_errors, 0u);
    expect_u32("single message back to scan", gw_mqtt_rx_get_state(&rx), GW_MQTT_RX_STATE_SCAN);
    expect_u32("single message not in message", gw_mqtt_rx_in_message(&rx), 0u);
}

/* 2. 逐字节喂入必须与一次性喂入等价。 */
static void test_byte_by_byte(void)
{
    static gw_mqtt_rx_t rx;
    static uint8_t wire[256];
    const uint8_t payload[9] = { 0xAAu, 0xBBu, 0xCCu, 0x0Du, 0x0Au, 0x00u, 0x7Fu, 0x80u, 0xFFu };
    uint32_t wire_length;
    uint32_t seen_before_last = 0u;

    capture_reset();
    gw_mqtt_rx_init(&rx, capture_callback, 0);

    wire_length = build_subrecv(wire, sizeof(wire), "gateway/dev/ota/down", payload, 9u);
    expect_u32("bytewise wire built", (wire_length > 0u) ? 1u : 0u, 1u);

    for (uint32_t i = 0u; i < wire_length; ++i) {
        gw_mqtt_rx_feed_byte(&rx, wire[i]);
        if ((i + 1u) < wire_length) {
            seen_before_last += s_captured_count;
        }
    }

    expect_u32("bytewise no early dispatch", seen_before_last, 0u);
    expect_u32("bytewise message count", s_captured_count, 1u);
    expect_u32("bytewise payload length", s_captured[0].payload_length, 9u);
    expect_bytes("bytewise payload", s_captured[0].payload, payload, 9u);
}

/* 3. 载荷内含 \r\n 与 0x00，绝不能被截断（设计书 8 章核心要求）。 */
static void test_binary_payload_not_truncated(void)
{
    static gw_mqtt_rx_t rx;
    static uint8_t wire[256];
    const uint8_t payload[12] = {
        0x0Du, 0x0Au, 0x22u, 0x00u, 0xFFu, 0x0Du, 0x0Au, 0x0Du, 0x0Au, 0x7Bu, 0x7Du, 0x5Cu
    };
    uint32_t wire_length;

    capture_reset();
    gw_mqtt_rx_init(&rx, capture_callback, 0);

    wire_length = build_subrecv(wire, sizeof(wire), "t", payload, 12u);
    expect_u32("binary wire built", (wire_length > 0u) ? 1u : 0u, 1u);

    feed_bytes(&rx, wire, wire_length);

    expect_u32("binary message count", s_captured_count, 1u);
    expect_u32("binary payload length", s_captured[0].payload_length, 12u);
    expect_bytes("binary payload intact", s_captured[0].payload, payload, 12u);
}

/* 4. 零长度载荷仍是一条合法消息。 */
static void test_zero_length(void)
{
    static gw_mqtt_rx_t rx;

    capture_reset();
    gw_mqtt_rx_init(&rx, capture_callback, 0);

    feed_text(&rx, "+MQTTSUBRECV:0,\"t\",0\r\n");

    expect_u32("zero length count", s_captured_count, 1u);
    expect_u32("zero length payload", s_captured[0].payload_length, 0u);
    expect_u32("zero length truncated", s_captured[0].truncated, 0u);
}

/* 5. 超长载荷：精确丢弃后重同步，且下一条消息不受影响。 */
static void test_oversized_discard_then_resync(void)
{
    static gw_mqtt_rx_t rx;
    static uint8_t junk[2048];
    static uint8_t wire[2048];
    const uint8_t follow_payload[4] = { 0x10u, 0x20u, 0x30u, 0x40u };
    uint32_t wire_length;
    gw_mqtt_rx_stats_t stats;

    capture_reset();
    gw_mqtt_rx_init(&rx, capture_callback, 0);
    memset(junk, 0x5Au, sizeof(junk));

    /* 声明 2000 字节，超过 GW_MQTT_RX_PAYLOAD_MAX(1088)。 */
    wire_length = build_subrecv(wire, sizeof(wire), "big", junk, 2000u);
    expect_u32("oversized wire built", (wire_length > 0u) ? 1u : 0u, 1u);
    feed_bytes(&rx, wire, wire_length);

    expect_u32("oversized message count", s_captured_count, 1u);
    expect_u32("oversized truncated flag", s_captured[0].truncated, 1u);
    expect_u32("oversized declared length", s_captured[0].payload_length, 2000u);

    /* 紧跟一条正常消息，必须能被正确解析，说明丢弃是精确的。 */
    wire_length = build_subrecv(wire, sizeof(wire), "t", follow_payload, 4u);
    feed_bytes(&rx, wire, wire_length);

    expect_u32("resync message count", s_captured_count, 2u);
    expect_u32("resync truncated flag", s_captured[1].truncated, 0u);
    expect_u32("resync payload length", s_captured[1].payload_length, 4u);
    expect_bytes("resync payload", s_captured[1].payload, follow_payload, 4u);

    gw_mqtt_rx_get_stats(&rx, &stats);
    expect_u32("resync total messages", stats.messages, 2u);
    expect_u32("resync truncated count", stats.truncated_messages, 1u);
}

/* 6. 前置的普通 AT 应答不应干扰识别。 */
static void test_at_noise_ignored(void)
{
    static gw_mqtt_rx_t rx;
    static uint8_t wire[256];
    const uint8_t payload[3] = { 0xDEu, 0xADu, 0xBEu };
    uint32_t wire_length;
    gw_mqtt_rx_stats_t stats;

    capture_reset();
    gw_mqtt_rx_init(&rx, capture_callback, 0);

    feed_text(&rx, "AT\r\r\nOK\r\nWIFI GOT IP\r\n");
    wire_length = build_subrecv(wire, sizeof(wire), "gateway/x/ota/down", payload, 3u);
    feed_bytes(&rx, wire, wire_length);
    feed_text(&rx, "\r\nOK\r\n");

    expect_u32("noise message count", s_captured_count, 1u);
    expect_u32("noise payload length", s_captured[0].payload_length, 3u);
    expect_bytes("noise payload", s_captured[0].payload, payload, 3u);

    gw_mqtt_rx_get_stats(&rx, &stats);
    expect_u32("noise parse errors", stats.parse_errors, 0u);
}

/* 7. 背靠背两帧。 */
static void test_back_to_back(void)
{
    static gw_mqtt_rx_t rx;
    static uint8_t wire[512];
    static uint8_t combined[512];
    const uint8_t first[2] = { 0x11u, 0x12u };
    const uint8_t second[3] = { 0x21u, 0x22u, 0x23u };
    uint32_t length_a;
    uint32_t length_b;

    capture_reset();
    gw_mqtt_rx_init(&rx, capture_callback, 0);

    length_a = build_subrecv(wire, sizeof(wire), "a", first, 2u);
    (void)memcpy(combined, wire, length_a);
    length_b = build_subrecv(wire, sizeof(wire), "b", second, 3u);
    (void)memcpy(&combined[length_a], wire, length_b);

    feed_bytes(&rx, combined, length_a + length_b);

    expect_u32("back to back count", s_captured_count, 2u);
    expect_str("back to back topic a", s_captured[0].topic, "a");
    expect_bytes("back to back payload a", s_captured[0].payload, first, 2u);
    expect_str("back to back topic b", s_captured[1].topic, "b");
    expect_bytes("back to back payload b", s_captured[1].payload, second, 3u);
}

/* 8. TCP 透传 +IPD 通道。 */
static void test_ipd_channel(void)
{
    static gw_mqtt_rx_t rx;
    gw_mqtt_rx_stats_t stats;

    capture_reset();
    gw_mqtt_rx_init(&rx, capture_callback, 0);

    feed_text(&rx, "\r\n+IPD,5:hello");

    expect_u32("ipd count", s_captured_count, 1u);
    expect_u32("ipd source", s_captured[0].source, GW_MQTT_RX_SOURCE_IPD);
    expect_u32("ipd payload length", s_captured[0].payload_length, 5u);
    expect_u32("ipd topic length", s_captured[0].topic_length, 0u);
    expect_bytes("ipd payload", s_captured[0].payload, (const uint8_t *)"hello", 5u);

    gw_mqtt_rx_get_stats(&rx, &stats);
    expect_u32("ipd parse errors", stats.parse_errors, 0u);
}

/* 9. 长度字段非数字 -> 计数并重同步，后续消息仍可解析。 */
static void test_malformed_length_resync(void)
{
    static gw_mqtt_rx_t rx;
    static uint8_t wire[256];
    const uint8_t payload[2] = { 0x77u, 0x88u };
    uint32_t wire_length;
    gw_mqtt_rx_stats_t stats;

    capture_reset();
    gw_mqtt_rx_init(&rx, capture_callback, 0);

    feed_text(&rx, "+MQTTSUBRECV:0,\"t\",abcXY\r\n");

    gw_mqtt_rx_get_stats(&rx, &stats);
    expect_u32("malformed length parse errors", stats.parse_errors >= 1u ? 1u : 0u, 1u);
    expect_u32("malformed length no message", s_captured_count, 0u);

    wire_length = build_subrecv(wire, sizeof(wire), "t", payload, 2u);
    feed_bytes(&rx, wire, wire_length);

    expect_u32("malformed resync count", s_captured_count, 1u);
    expect_bytes("malformed resync payload", s_captured[0].payload, payload, 2u);
}

/* 10. 声明长度超过可信上限 -> 判为不可信，不吞掉后续海量数据。 */
static void test_declared_length_over_limit(void)
{
    static gw_mqtt_rx_t rx;
    static uint8_t wire[256];
    const uint8_t payload[3] = { 0x01u, 0x02u, 0x03u };
    uint32_t wire_length;
    gw_mqtt_rx_stats_t stats;

    capture_reset();
    gw_mqtt_rx_init(&rx, capture_callback, 0);

    feed_text(&rx, "+MQTTSUBRECV:0,\"t\",999999");

    gw_mqtt_rx_get_stats(&rx, &stats);
    expect_u32("over limit parse errors", stats.parse_errors >= 1u ? 1u : 0u, 1u);
    expect_u32("over limit no message", s_captured_count, 0u);
    expect_u32("over limit not in message", gw_mqtt_rx_in_message(&rx), 0u);

    wire_length = build_subrecv(wire, sizeof(wire), "t", payload, 3u);
    feed_bytes(&rx, wire, wire_length);

    expect_u32("over limit resync count", s_captured_count, 1u);
    expect_bytes("over limit resync payload", s_captured[0].payload, payload, 3u);
}

/* 11. 超长主题：存储被截断，但帧同步必须仍然正确。 */
static void test_topic_overflow_keeps_framing(void)
{
    static gw_mqtt_rx_t rx;
    static uint8_t wire[512];
    char long_topic[200];
    const uint8_t payload[4] = { 0x51u, 0x52u, 0x53u, 0x54u };
    uint32_t wire_length;

    capture_reset();
    gw_mqtt_rx_init(&rx, capture_callback, 0);

    for (uint32_t i = 0u; i < (sizeof(long_topic) - 1u); ++i) {
        long_topic[i] = 'k';
    }
    long_topic[sizeof(long_topic) - 1u] = '\0';

    wire_length = build_subrecv(wire, sizeof(wire), long_topic, payload, 4u);
    expect_u32("long topic wire built", (wire_length > 0u) ? 1u : 0u, 1u);
    feed_bytes(&rx, wire, wire_length);

    expect_u32("long topic message count", s_captured_count, 1u);
    expect_u32("long topic stored length", s_captured[0].topic_length, GW_MQTT_RX_TOPIC_MAX - 1u);
    expect_u32("long topic payload length", s_captured[0].payload_length, 4u);
    expect_bytes("long topic payload framing", s_captured[0].payload, payload, 4u);
}

/* 12. 官方逗号分隔格式必须从逗号后立即按长度接收任意二进制数据。 */
static void test_official_inline_binary_payload(void)
{
    static gw_mqtt_rx_t rx;

    capture_reset();
    gw_mqtt_rx_init(&rx, capture_callback, 0);

    static const uint8_t stream[] = {
        '+','M','Q','T','T','S','U','B','R','E','C','V',':','0',',','"','t','"',',','5',',',
        0x00u, 0x0Du, 0x0Au, 0xA5u, 0x5Au, '\r', '\n'
    };
    static const uint8_t expected[] = {0x00u, 0x0Du, 0x0Au, 0xA5u, 0x5Au};

    gw_mqtt_rx_feed(&rx, stream, (uint32_t)sizeof(stream));

    expect_u32("official inline payload message count", s_captured_count, 1u);
    expect_u32("official inline payload length", s_captured[0].payload_length, sizeof(expected));
    expect_bytes("official inline payload bytes", s_captured[0].payload, expected, sizeof(expected));

}

/* 13. 半包状态下 in_message 必须为真，便于上层判定链路卡住。 */
static void test_in_message_flag(void)
{
    static gw_mqtt_rx_t rx;

    capture_reset();
    gw_mqtt_rx_init(&rx, capture_callback, 0);

    expect_u32("idle not in message", gw_mqtt_rx_in_message(&rx), 0u);
    feed_text(&rx, "+MQTTSUBRECV:0,\"t\",10\r\nAB");
    expect_u32("half payload in message", gw_mqtt_rx_in_message(&rx), 1u);
    expect_u32("half payload no dispatch", s_captured_count, 0u);

    feed_text(&rx, "CDEFGHIJ");
    expect_u32("completed count", s_captured_count, 1u);
    expect_u32("completed payload length", s_captured[0].payload_length, 10u);
    expect_bytes("completed payload", s_captured[0].payload, (const uint8_t *)"ABCDEFGHIJ", 10u);
    expect_u32("completed not in message", gw_mqtt_rx_in_message(&rx), 0u);
}

/* 14. 最大合法帧长度边界：正好等于缓冲容量时不得被判为 truncated。 */
static void test_max_payload_boundary(void)
{
    static gw_mqtt_rx_t rx;
    static uint8_t wire[GW_MQTT_RX_PAYLOAD_MAX + 64u];
    static uint8_t payload[GW_MQTT_RX_PAYLOAD_MAX];
    uint32_t wire_length;

    capture_reset();
    gw_mqtt_rx_init(&rx, capture_callback, 0);
    for (uint32_t i = 0u; i < sizeof(payload); ++i) {
        payload[i] = (uint8_t)(i & 0xFFu);
    }

    wire_length = build_subrecv(wire, sizeof(wire), "t", payload, (uint32_t)sizeof(payload));
    expect_u32("max boundary wire built", (wire_length > 0u) ? 1u : 0u, 1u);
    feed_bytes(&rx, wire, wire_length);

    expect_u32("max boundary count", s_captured_count, 1u);
    expect_u32("max boundary truncated", s_captured[0].truncated, 0u);
    expect_u32("max boundary length", s_captured[0].payload_length, (uint32_t)sizeof(payload));
    expect_bytes("max boundary payload", s_captured[0].payload, payload, (uint32_t)sizeof(payload));

    /* 再超一个字节就必须判为 truncated。 */
    capture_reset();
    gw_mqtt_rx_reset(&rx);
    {
        static uint8_t bigger[GW_MQTT_RX_PAYLOAD_MAX + 1u];
        memset(bigger, 0x33u, sizeof(bigger));
        wire_length = build_subrecv(wire, sizeof(wire), "t", bigger, (uint32_t)sizeof(bigger));
        expect_u32("over boundary wire built", (wire_length > 0u) ? 1u : 0u, 1u);
        feed_bytes(&rx, wire, wire_length);
        expect_u32("over boundary truncated", s_captured[0].truncated, 1u);
    }
}

int main(void)
{
    test_single_message();
    test_byte_by_byte();
    test_binary_payload_not_truncated();
    test_zero_length();
    test_oversized_discard_then_resync();
    test_at_noise_ignored();
    test_back_to_back();
    test_ipd_channel();
    test_malformed_length_resync();
    test_declared_length_over_limit();
    test_topic_overflow_keeps_framing();
    test_official_inline_binary_payload();
    test_in_message_flag();
    test_max_payload_boundary();

    if (s_failures != 0) {
        (void)fprintf(stderr, "mqtt rx: %d failure(s)\n", s_failures);
        return 1;
    }

    (void)printf("mqtt rx length-driven parse: PASS\n");
    return 0;
}

