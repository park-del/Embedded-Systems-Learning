/**
 ******************************************************************************
 * @file    test_esp8266_at_parser.c
 * @brief   ESP AT 应答解析主机回归
 * @details 模拟 UART 和时间，检查令牌、二进制下行及超时处理。
 *          使用约束与原有说明：
 *          AT 应答解析的二进制安全契约测试（含 MQTT CONNACK）。
 *          现场故障复盘：设备串口稳定输出
 *          ESP MQTT ERR
 *          ,4:
 *          MQTT connect ERR status=-2 resp=
 *          `status=-2` 是 GW_ERR_TIMEOUT，`,4: ` 是最近一次 AT 应答的残片。
 *          根因是 MQTT over TCP 的 CONNACK 是 4 字节二进制 `20 02 00 00`，
 *          经 ESP8266 以 `+IPD,4:` 上报。旧实现把收到的字节拼成 C 字符串再用 strstr
 *          找令牌，**载荷里的 0x00 让字符串在此截断**，之后到达的 `>`、`SEND OK`、`OK`
 *          全都匹配不上，于是每一次 MQTT 交互都超时；发布失败又被写回 MQTT 状态，
 *          日志于是报成"连接失败"。
 *          本测试把该场景固化成回归：模块应答由脚本灌入接收环形缓冲，
 *          被测代码是真实的 `App/Core/gw_esp8266.c`（HAL 由 `host_stm32/` 的最小替身提供），
 *          因此断言的是设备上真正跑的那份解析逻辑。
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
#include "gw_esp8266.h"
#include "gw_mqtt_rx.h"
#include "gw_v3_protocol.h"

#include <stdio.h>
#include <string.h>



#define SCRIPT_MAX 12u
#define REPLY_MAX 64u

typedef struct
{
    /** 本次发送的字节里必须包含的子串；为空串表示不做校验。 */
    const char *expect;
    /** 模块随后返回的原始字节，可为 NULL（表示不回复，用于制造超时）。 */
    const uint8_t *reply;
    uint32_t reply_length;
} script_entry_t;

static UART_HandleTypeDef s_uart;
static gw_esp8266_t s_dev;
static uint32_t s_tick;
static uint32_t s_failures;

static const script_entry_t *s_script;
static uint32_t s_script_count;
static uint32_t s_script_index;
static uint32_t s_extra_transmits;

/* 应答字节常量。用字节数组而不是字符串字面量：这些内容含 0x00，
 * 写成字符串会被 C 语言提前截断，正好会掩盖本测试要抓的缺陷。 */
static const uint8_t k_ipd_connack_then_ok[] = {
    '+', 'I', 'P', 'D', ',', '4', ':', 0x20u, 0x02u, 0x00u, 0x00u, '\r', '\n', 'O', 'K', '\r', '\n'
};
static const uint8_t k_send_ok_connack_ok[] = {
    'S', 'E', 'N', 'D', ' ', 'O', 'K', '\r', '\n',
    '+', 'I', 'P', 'D', ',', '4', ':', 0x20u, 0x02u, 0x00u, 0x00u
};
static const uint8_t k_send_ok_connack_denied[] = {
    'S', 'E', 'N', 'D', ' ', 'O', 'K', '\r', '\n',
    '+', 'I', 'P', 'D', ',', '4', ':', 0x20u, 0x02u, 0x00u, 0x05u
};
static const uint8_t k_send_ok_only[] = { 'S', 'E', 'N', 'D', ' ', 'O', 'K', '\r', '\n' };
static const uint8_t k_cipsend_prompt[] = { 'O', 'K', '\r', '\n', '>', ' ' };

#define REPLY_LITERAL(text) (const uint8_t *)(text), (uint32_t)(sizeof(text) - 1u)

static void expect_int(const char *label, long actual, long expected)
{
    if (actual != expected) {
        (void)fprintf(stderr, "%-56s expected=%ld actual=%ld\n", label, expected, actual);
        s_failures++;
    }
}

static void expect_true(const char *label, int condition)
{
    if (condition == 0) {
        (void)fprintf(stderr, "%-56s condition failed\n", label);
        s_failures++;
    }
}

static void expect_str(const char *label, const char *actual, const char *expected)
{
    if (strcmp(actual, expected) != 0) {
        (void)fprintf(stderr, "%-56s expected=\"%s\" actual=\"%s\"\n", label, expected, actual);
        s_failures++;
    }
}

static void feed_byte(uint8_t byte)
{
    s_dev.rx_irq_byte = byte;
    HAL_UART_RxCpltCallback(&s_uart);
}

static void feed(const uint8_t *data, uint32_t length)
{
    for (uint32_t i = 0u; i < length; ++i) {
        feed_byte(data[i]);
    }
}

/** 长度驱动的子串查找：缓冲区不是 C 字符串，必须按明确长度比较。 */
static int buffer_contains(const uint8_t *haystack, uint32_t haystack_length, const char *needle)
{
    size_t needle_length = strlen(needle);

    if ((needle_length == 0u) || (needle_length > (size_t)haystack_length)) {
        return 0;
    }

    for (uint32_t i = 0u; (i + needle_length) <= (size_t)haystack_length; ++i) {
        if (memcmp(&haystack[i], needle, needle_length) == 0) {
            return 1;
        }
    }

    return 0;
}

static void script_begin(const script_entry_t *script, uint32_t count)
{
    s_script = script;
    s_script_count = count;
    s_script_index = 0u;
    s_extra_transmits = 0u;
    s_tick = 0u;

    (void)memset(&s_uart, 0, sizeof(s_uart));
    (void)gw_esp8266_init(&s_dev, &s_uart);
}

static uint32_t script_reply_count(void)
{
    uint32_t used = (s_script_index < s_script_count) ? s_script_index : s_script_count;

    return used;
}

/* ---------------- HAL 替身 ---------------- */

uint32_t SystemCoreClock = 0u;

uint32_t HAL_GetTick(void)
{
    /* 每次读取都前进 1 ms：等待循环因此会在有限步内走到超时，测试不会挂死。 */
    return ++s_tick;
}

HAL_StatusTypeDef HAL_UART_Transmit(UART_HandleTypeDef *huart,
                                    uint8_t *pData,
                                    uint16_t Size,
                                    uint32_t Timeout)
{
    (void)huart;
    (void)Timeout;

    if (s_script_index >= s_script_count) {
        s_extra_transmits++;
        return HAL_OK;
    }

    const script_entry_t *entry = &s_script[s_script_index];

    if (!buffer_contains(pData, Size, entry->expect)) {
        (void)fprintf(stderr, "%-56s unexpected command: %.40s\n",
                      "AT script step",
                      (const char *)pData);
        s_failures++;
    }

    s_script_index++;

    if (entry->reply != NULL) {
        feed(entry->reply, entry->reply_length);
    }

    return HAL_OK;
}

HAL_StatusTypeDef HAL_UART_Receive_IT(UART_HandleTypeDef *huart, uint8_t *pData, uint16_t Size)
{
    (void)huart;
    (void)pData;
    (void)Size;
    return HAL_OK;
}

HAL_StatusTypeDef HAL_UART_Init(UART_HandleTypeDef *huart)
{
    (void)huart;
    return HAL_OK;
}

HAL_StatusTypeDef HAL_UART_DeInit(UART_HandleTypeDef *huart)
{
    (void)huart;
    return HAL_OK;
}

/* ---------------- 用例 ---------------- */

/**
 * 核心回归：应答里出现二进制内容时，令牌匹配不能被 0x00 打断。
 *
 * 这条用例在修复前必然失败：`+IPD,4:` 的载荷含 0x00，旧实现的 strstr
 * 在 0x00 处截断，后面的 "OK" 永远匹配不到，函数只能超时。
 */
static void test_binary_payload_does_not_blind_matcher(void)
{
    static const script_entry_t script[] = {
        { "\r\n", NULL, 0u },
        { "AT\r\n", k_ipd_connack_then_ok, sizeof(k_ipd_connack_then_ok) },
    };

    script_begin(script, sizeof(script) / sizeof(script[0]));

    expect_int("probe with binary +IPD before OK",
               (long)gw_esp8266_probe_at(&s_dev, 200u),
               (long)GW_OK);
    expect_int("script consumed", (long)script_reply_count(), 2);
}

/** 正常文本应答不受影响：确认修复没有把原有路径改坏。 */
static void test_plain_text_reply_still_works(void)
{
    static const script_entry_t script[] = {
        { "\r\n", NULL, 0u },
        { "AT\r\n", REPLY_LITERAL("AT\r\nOK\r\n") },
    };

    script_begin(script, sizeof(script) / sizeof(script[0]));

    expect_int("probe plain AT", (long)gw_esp8266_probe_at(&s_dev, 200u), (long)GW_OK);
}

/**
 * TCP 自封装路径：必须真正解析 CONNACK。
 * 修复前这里只要看到 +IPD 就宣告成功，Broker 拒绝也发现不了。
 */
static void test_tcp_connack_accepted(void)
{
    static const script_entry_t script[] = {
        { "AT+MQTTCLEAN=0", REPLY_LITERAL("ERROR\r\n") },
        { "AT+MQTTUSERCFG", REPLY_LITERAL("ERROR\r\n") },
        { "AT+CIPMUX=0", REPLY_LITERAL("OK\r\n") },
        { "AT+CIPCLOSE", REPLY_LITERAL("OK\r\n") },
        { "AT+CIPSTART", REPLY_LITERAL("CONNECT\r\nOK\r\n") },
        { "AT+CIPSEND=", k_cipsend_prompt, sizeof(k_cipsend_prompt) },
        { "MQTT", k_send_ok_connack_ok, sizeof(k_send_ok_connack_ok) },
    };

    script_begin(script, sizeof(script) / sizeof(script[0]));

    expect_int("tcp mqtt connect accepted",
               (long)gw_esp8266_mqtt_connect(&s_dev, "gw-test", "192.168.1.100", 1883u, 60u),
               (long)GW_OK);
    expect_int("transport mode is tcp", (long)s_dev.mqtt_transport_mode, 2);
    expect_int("connack return code", (long)s_dev.last_connack_rc, 0x00);
    expect_int("at step failure recorded", (long)s_dev.mqtt_at_step_fail,
               (long)GW_ESP8266_MQTT_STEP_USERCFG);

    /* CONNACK 的 4 个字节必须被取干净，否则会污染下一条 AT 命令的应答匹配。 */
    expect_int("rx ring drained after connack", (long)(s_dev.rx_head - s_dev.rx_tail), 0);
}

/** Broker 拒绝连接时必须判失败，绝不能报成已连接。 */
static void test_tcp_connack_denied_is_failure(void)
{
    static const script_entry_t script[] = {
        { "AT+MQTTCLEAN=0", REPLY_LITERAL("ERROR\r\n") },
        { "AT+MQTTUSERCFG", REPLY_LITERAL("ERROR\r\n") },
        { "AT+CIPMUX=0", REPLY_LITERAL("OK\r\n") },
        { "AT+CIPCLOSE", REPLY_LITERAL("OK\r\n") },
        { "AT+CIPSTART", REPLY_LITERAL("CONNECT\r\nOK\r\n") },
        { "AT+CIPSEND=", k_cipsend_prompt, sizeof(k_cipsend_prompt) },
        { "MQTT", k_send_ok_connack_denied, sizeof(k_send_ok_connack_denied) },
    };

    script_begin(script, sizeof(script) / sizeof(script[0]));

    expect_int("tcp mqtt connect denied",
               (long)gw_esp8266_mqtt_connect(&s_dev, "gw-test", "192.168.1.100", 1883u, 60u),
               (long)GW_ERR_IO);
    expect_int("transport mode stays none", (long)s_dev.mqtt_transport_mode, 0);
    expect_int("connack return code 0x05", (long)s_dev.last_connack_rc, 0x05);
}

/** CONNACK 之后的第一条 AT 命令必须还能收到自己的应答。 */
static void test_command_after_connack_still_matches(void)
{
    static const uint8_t topic[] = "gateway/F407/status";

    static const script_entry_t script[] = {
        { "AT+MQTTCLEAN=0", REPLY_LITERAL("ERROR\r\n") },
        { "AT+MQTTUSERCFG", REPLY_LITERAL("ERROR\r\n") },
        { "AT+CIPMUX=0", REPLY_LITERAL("OK\r\n") },
        { "AT+CIPCLOSE", REPLY_LITERAL("OK\r\n") },
        { "AT+CIPSTART", REPLY_LITERAL("CONNECT\r\nOK\r\n") },
        { "AT+CIPSEND=", k_cipsend_prompt, sizeof(k_cipsend_prompt) },
        { "MQTT", k_send_ok_connack_ok, sizeof(k_send_ok_connack_ok) },
        { "AT+CIPSEND=", k_cipsend_prompt, sizeof(k_cipsend_prompt) },
        { "gateway/", k_send_ok_only, sizeof(k_send_ok_only) },
    };

    script_begin(script, sizeof(script) / sizeof(script[0]));

    expect_int("connect for publish test",
               (long)gw_esp8266_mqtt_connect(&s_dev, "gw-test", "192.168.1.100", 1883u, 60u),
               (long)GW_OK);
    expect_int("publish right after connack",
               (long)gw_esp8266_mqtt_publish(&s_dev,
                                             (const char *)topic,
                                             "{\"online\":true}",
                                             0u,
                                             0u,
                                             500u),
               (long)GW_OK);
    expect_int("all script steps consumed", (long)s_extra_transmits, 0);
}

/** AT-MQTT 命令集可用时走原生通道，不应退回 TCP 自封装。 */
static void test_at_mqtt_path_preferred(void)
{
    static const script_entry_t script[] = {
        { "AT+MQTTCLEAN=0", REPLY_LITERAL("OK\r\n") },
        { "AT+MQTTUSERCFG", REPLY_LITERAL("OK\r\n") },
        { "AT+MQTTCONNCFG", REPLY_LITERAL("OK\r\n") },
        { "AT+MQTTCONN=", REPLY_LITERAL("OK\r\n") },
    };

    script_begin(script, sizeof(script) / sizeof(script[0]));

    expect_int("at mqtt connect",
               (long)gw_esp8266_mqtt_connect(&s_dev, "gw-test", "192.168.1.100", 1883u, 60u),
               (long)GW_OK);
    expect_int("transport mode is at", (long)s_dev.mqtt_transport_mode, 1);
    expect_int("no at step failure", (long)s_dev.mqtt_at_step_fail,
               (long)GW_ESP8266_MQTT_STEP_NONE);
    expect_int("no connack seen in at mode", (long)s_dev.last_connack_rc, 0xFF);
}

/**
 * 模块对 CLEAN 完全沉默时只记录故障并返回超时，不能贸然新建 TCP 会话。
 * 沉默更可能是 UART 丢应答；混切 TCP 会让 Broker 同时保留两条 ESP 会话。
 */
static void test_at_silent_does_not_open_second_transport(void)
{
    static const script_entry_t script[] = {
        { "AT+MQTTCLEAN=0", NULL, 0u },
    };

    script_begin(script, sizeof(script) / sizeof(script[0]));

    expect_int("silent clean returns timeout",
               (long)gw_esp8266_mqtt_connect(&s_dev, "gw-test", "192.168.1.100", 1883u, 60u),
               (long)GW_ERR_TIMEOUT);
    expect_int("step recorded as clean", (long)s_dev.mqtt_at_step_fail,
               (long)GW_ESP8266_MQTT_STEP_CLEAN);
    expect_int("transport stays disconnected", (long)s_dev.mqtt_transport_mode, 0);
    expect_int("no fallback transmit", (long)s_extra_transmits, 0);
}

/** AT+MQTTCONN 应答丢失后也不能切换 TCP，避免留下已经成功的原生会话。 */
static void test_at_conn_timeout_does_not_fallback(void)
{
    static const script_entry_t script[] = {
        { "AT+MQTTCLEAN=0", REPLY_LITERAL("ERROR\r\n") },
        { "AT+MQTTUSERCFG", REPLY_LITERAL("OK\r\n") },
        { "AT+MQTTCONNCFG", REPLY_LITERAL("OK\r\n") },
        { "AT+MQTTCONN=", NULL, 0u },
    };

    script_begin(script, sizeof(script) / sizeof(script[0]));

    expect_int("AT connect timeout is returned",
               (long)gw_esp8266_mqtt_connect(&s_dev, "gw-test", "192.168.1.100", 1883u, 60u),
               (long)GW_ERR_TIMEOUT);
    expect_int("step recorded as conn", (long)s_dev.mqtt_at_step_fail,
               (long)GW_ESP8266_MQTT_STEP_CONN);
    expect_int("transport remains none", (long)s_dev.mqtt_transport_mode, 0);
    expect_int("no TCP fallback transmit", (long)s_extra_transmits, 0);
}

/** last_response 供现场看日志：不可打印字节要被替换，不能让日志静默截止。 */
static void test_last_response_is_printable(void)
{
    static const script_entry_t script[] = {
        { "\r\n", NULL, 0u },
        { "AT\r\n", k_ipd_connack_then_ok, sizeof(k_ipd_connack_then_ok) },
    };

    script_begin(script, sizeof(script) / sizeof(script[0]));

    expect_int("probe for log check", (long)gw_esp8266_probe_at(&s_dev, 200u), (long)GW_OK);
    expect_true("last_response starts with +IPD",
                strncmp(s_dev.last_response, "+IPD,4:", 7u) == 0);
    /*
     * CONNACK 首字节 0x20 是可打印空格，所以留在日志里是一个空格；
     * 其余不可打印字节（0x02 00 00 与 \r\n）各替换成一个 '.'。
     * 这正是现场看到的 `,4: ` 的来源：逗号、4、冒号之后跟一个空格，
     * 再后面几个字节在终端里看不见。
     * 令牌命中即返回，"OK" 之后的 \r\n 仍留在环里，因此日志副本到 OK 为止。
     */
    expect_str("binary bytes shown as dots", s_dev.last_response, "+IPD,4: .....OK");
    expect_int("last_response length", (long)s_dev.last_response_len, 15);
}

static uint8_t consume_reset_banner(void *context, uint8_t byte)
{
    uint32_t *count = context;
    (void)byte;
    (*count)++;
    return 1u;
}

static void test_reset_detaches_observer_and_reprobes(void)
{
    static const script_entry_t script[] = {
        { "AT+RST\r\n", REPLY_LITERAL("OK\r\nready\r\n") },
        { "\r\n", NULL, 0u },
        { "AT\r\n", REPLY_LITERAL("OK\r\n") },
    };
    uint32_t observed = 0u;

    script_begin(script, sizeof(script) / sizeof(script[0]));
    gw_esp8266_set_rx_observer(&s_dev, consume_reset_banner, &observed);
    expect_int("reset followed by AT probe", gw_esp8266_reset(&s_dev, 100u), GW_OK);
    expect_int("reset banner bypasses stale MQTT parser", observed, 0);
    expect_true("reset observer detached", s_dev.rx_observer == NULL);
    expect_int("reset script consumed", script_reply_count(), 3);
    expect_int("reset no extra sends", s_extra_transmits, 0);
}

static void test_reset_silence_is_not_success(void)
{
    static const script_entry_t script[] = {
        { "AT+RST\r\n", NULL, 0u },
    };

    script_begin(script, sizeof(script) / sizeof(script[0]));
    expect_int("silent software reset requires hardware recovery",
               gw_esp8266_reset(&s_dev, 20u), GW_ERR_TIMEOUT);
    expect_int("no AT probe before reset ready", script_reply_count(), 1);
    expect_int("no extra sends on reset silence", s_extra_transmits, 0);
}

static gw_mqtt_rx_t s_ack_parser;
static unsigned s_ack_messages;
static void accept_urc_ack(void *context, const gw_mqtt_rx_message_t *message)
{
    gw_v3_frame_t frame;
    gw_v3_ack_t ack;
    (void)context;
    expect_int("URC frame decode", gw_v3_frame_decode(message->payload, message->payload_length, &frame), GW_OK);
    expect_int("URC ACK decode", gw_v3_ack_decode(frame.payload, frame.payload_length, &ack), GW_OK);
    expect_int("URC ACK command", frame.command, GW_V3_CMD_ACK);
    expect_int("URC ACK packet order", ack.packet_seq, s_ack_messages);
    ++s_ack_messages;
}
static uint8_t observe_ack_urc(void *context, uint8_t byte)
{
    gw_mqtt_rx_stats_t before, after;
    uint8_t was_in_message = gw_mqtt_rx_in_message(&s_ack_parser);
    (void)context;
    gw_mqtt_rx_get_stats(&s_ack_parser, &before);
    gw_mqtt_rx_feed_byte(&s_ack_parser, byte);
    gw_mqtt_rx_get_stats(&s_ack_parser, &after);
    return was_in_message || gw_mqtt_rx_in_message(&s_ack_parser) || after.messages != before.messages;
}
static size_t append_ack_urc(uint8_t *out, uint32_t seq)
{
    uint8_t payload[GW_V3_ACK_SIZE], frame[GW_V3_MAX_FRAME];
    size_t length;
    int header;
    gw_v3_ack_t ack = {GW_V3_CMD_AUDIO_CHUNK, 0x3e4f4b00u + seq, 1u, 0u, 9u, seq};
    expect_int("ACK encode", gw_v3_ack_encode(&ack, payload, sizeof(payload)), GW_OK);
    expect_int("frame encode", gw_v3_frame_encode(GW_V3_FLAG_RESPONSE, 1u, seq, GW_V3_CMD_ACK,
        payload, sizeof(payload), frame, sizeof(frame), &length), GW_OK);
    header = snprintf((char *)out, 90, "+MQTTSUBRECV:0,\"gateway/F407_1/down\",%lu,", (unsigned long)length);
    memcpy(out + header, frame, length);
    memcpy(out + header + length, "\r\n", 2);
    return (size_t)header + length + 2;
}
static void test_multiple_acks_during_publish_handshake(void)
{
    uint8_t prompt[256], result[512];
    size_t first = append_ack_urc(prompt, 0), rest = append_ack_urc(result, 1);
    gw_audio_at_trace_t trace = {0};
    script_entry_t script[2];
    rest += append_ack_urc(result + rest, 2);
    memcpy(prompt + first, ">", 1); ++first;
    memcpy(result + rest, "\r\nOK\r\n", 6); rest += 6;
    script[0] = (script_entry_t){"AT+MQTTPUBRAW=", prompt, (uint32_t)first};
    script[1] = (script_entry_t){"raw", result, (uint32_t)rest};
    script_begin(script, 2);
    s_ack_messages = 0;
    gw_mqtt_rx_init(&s_ack_parser, accept_urc_ack, NULL);
    gw_esp8266_set_rx_observer(&s_dev, observe_ack_urc, NULL);
    s_dev.mqtt_transport_mode = 1;
    s_dev.audio_trace = &trace;
    expect_int("RAW publish with interleaved business ACKs", gw_esp8266_mqtt_publish_binary(
        &s_dev, "gateway/F407_1/up", (const uint8_t *)"raw", 3, 0, 0, 2000), GW_OK);
    expect_int("all three ACKs delivered", s_ack_messages, 3);
    expect_int("all AT trace phases present", trace.valid, 15);
    expect_int("no extra UART sends", s_extra_transmits, 0);
    s_dev.audio_trace = NULL;
}

int main(void)
{
    test_multiple_acks_during_publish_handshake();
    test_binary_payload_does_not_blind_matcher();
    test_plain_text_reply_still_works();
    test_tcp_connack_accepted();
    test_tcp_connack_denied_is_failure();
    test_command_after_connack_still_matches();
    test_at_mqtt_path_preferred();
    test_at_silent_does_not_open_second_transport();
    test_at_conn_timeout_does_not_fallback();
    test_last_response_is_printable();
    test_reset_detaches_observer_and_reprobes();
    test_reset_silence_is_not_success();

    if (s_failures != 0) {
        (void)fprintf(stderr, "esp8266 at parser: %lu failure(s)\n", (unsigned long)s_failures);
        return 1;
    }

    (void)printf("esp8266 at parser binary safety: PASS\n");
    return 0;
}
