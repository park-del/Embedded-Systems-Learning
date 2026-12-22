/**
 ******************************************************************************
 * @file    gw_esp8266.c
 * @brief   ESP8266 AT 通信
 * @details 管理 UART 接收环、AT 应答和 MQTT 收发；具体等待策略按编译配置选择。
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
#include "gw_config.h"

#if GW_ESP_RX_BLOCKING_WAIT
#include "FreeRTOS.h"
#include "task.h"
#endif

#include <stdio.h>
#include <string.h>

#define ESP8266_AT_STEP_TIMEOUT_MS 2000u
#define ESP8266_AT_MQTT_TIMEOUT_MS 5000u
#define ESP8266_MQTT_MODE_NONE 0u
#define ESP8266_MQTT_MODE_AT 1u
#define ESP8266_MQTT_MODE_TCP 2u
#define ESP8266_MQTT_TX_BUFFER_BYTES 512u
#define ESP8266_RX_RING_BYTES GW_ESP8266_RX_RING_BYTES

/**
 * 令牌匹配滑动窗口字节数。
 *
 * 最长令牌 "WIFI GOT IP" 为 11 B；24 B 窗口留有匹配余量。
 * 窗口只比较原始字节，不作为日志缓冲。
 */
#define ESP8266_AT_TOKEN_WINDOW_BYTES 24u

/** MQTT over TCP 的 CONNACK 固定 4 字节：20 02 <session> <return_code>。 */
#define ESP8266_MQTT_CONNACK_BYTES 4u

static gw_esp8266_t *s_esp8266_irq_dev;

#if GW_ESP_RX_BLOCKING_WAIT
/* USART2 的唯一消费者占用其任务通知；ISR 只在消费者准备阻塞时唤醒一次。 */
static TaskHandle_t volatile s_esp8266_rx_task;
static volatile uint8_t s_esp8266_rx_waiting;
#endif

/* start 始终沿用调用者的截止时间，零散字节和虚假唤醒不延长超时。 */
static void esp8266_wait_rx(gw_esp8266_t *dev, uint32_t start, uint32_t timeout_ms)
{
#if GW_ESP_RX_BLOCKING_WAIT
    uint32_t elapsed;
    TickType_t ticks;

    if ((dev != s_esp8266_irq_dev) || (s_esp8266_rx_task == NULL) ||
        (__get_IPSR() != 0u) || (__get_PRIMASK() != 0u) ||
        (xTaskGetSchedulerState() != taskSCHEDULER_RUNNING) ||
        (xTaskGetCurrentTaskHandle() != s_esp8266_rx_task)) {
        return;
    }
    elapsed = (uint32_t)(HAL_GetTick() - start);
    if (elapsed >= timeout_ms) {
        return;
    }
    ticks = pdMS_TO_TICKS(timeout_ms - elapsed);
    if (ticks == 0u) {
        ticks = 1u;
    }

    taskENTER_CRITICAL();
    if (dev->rx_head == dev->rx_tail) {
        /* 检查空环与设置等待标记同属临界区；退出后到达的通知可保留到 Take。 */
        s_esp8266_rx_waiting = 1u;
        taskEXIT_CRITICAL();
        (void)ulTaskNotifyTake(pdTRUE, ticks);
        taskENTER_CRITICAL();
        s_esp8266_rx_waiting = 0u;
    }
    taskEXIT_CRITICAL();
#else
    (void)dev;
    (void)start;
    (void)timeout_ms;
#endif
}

/* 从 UART ISR 通知绑定的接收任务按需切换。 */
static void esp8266_rx_wake_from_isr(void)
{
#if GW_ESP_RX_BLOCKING_WAIT
    if ((s_esp8266_rx_task != NULL) && (s_esp8266_rx_waiting != 0u)) {
        BaseType_t higher_priority_woken = pdFALSE;
        s_esp8266_rx_waiting = 0u;
        vTaskNotifyGiveFromISR(s_esp8266_rx_task, &higher_priority_woken);
        portYIELD_FROM_ISR(higher_priority_woken);
    }
#endif
}

/* 绑定接收通知的任务句柄。 */
gw_status_t gw_esp8266_bind_rx_task(gw_esp8266_t *dev)
{
    if ((dev == NULL) || (dev != s_esp8266_irq_dev)) {
        return GW_ERR_INVALID_ARG;
    }
#if GW_ESP_RX_BLOCKING_WAIT
    if ((__get_IPSR() != 0u) || (__get_PRIMASK() != 0u) ||
        (xTaskGetSchedulerState() != taskSCHEDULER_RUNNING)) {
        return GW_ERR_NOT_READY;
    }
    taskENTER_CRITICAL();
    if ((s_esp8266_rx_task != NULL) &&
        (s_esp8266_rx_task != xTaskGetCurrentTaskHandle())) {
        taskEXIT_CRITICAL();
        return GW_ERR_BUSY;
    }
    s_esp8266_rx_task = xTaskGetCurrentTaskHandle();
    s_esp8266_rx_waiting = 0u;
    taskEXIT_CRITICAL();
    return GW_OK;
#else
    return GW_ERR_UNSUPPORTED;
#endif
}


/** 日志副本用的可打印化：控制字符与 0x00 一律显示为 '.'。 */
static char esp8266_log_char(uint8_t byte)
{
    return ((byte >= 0x20u) && (byte < 0x7Fu)) ? (char)byte : '.';
}

/* 清空 UART 接收环状态。 */
static void esp8266_rx_reset(gw_esp8266_t *dev)
{
    uint32_t primask;

    if (dev == 0) {
        return;
    }

    /* 与 USART2 ISR 共享 head/tail；关中断仅覆盖三个赋值，不影响实时采集。 */
    primask = __get_PRIMASK();
    __disable_irq();
    dev->rx_head = 0u;
    dev->rx_tail = 0u;
    dev->rx_overflow_count = 0u;
    if (primask == 0u) {
        __enable_irq();
    }
}

/* 从 UART 接收环取出最早未消费的字节。 */
static uint8_t esp8266_rx_pop(gw_esp8266_t *dev, uint8_t *byte)
{
    uint16_t tail;

    if ((dev == 0) || (byte == 0)) {
        return 0u;
    }
    tail = dev->rx_tail;
    if (tail == dev->rx_head) {
        return 0u;
    }
    *byte = dev->rx_ring[tail];
    dev->rx_tail = (uint16_t)((tail + 1u) % ESP8266_RX_RING_BYTES);
    return 1u;
}

/* 重新挂接 UART 中断接收缓冲。 */
static void esp8266_rx_arm(gw_esp8266_t *dev)
{
    if ((dev != 0) && (dev->uart != 0)) {
        (void)HAL_UART_Receive_IT(dev->uart, &dev->rx_irq_byte, 1u);
    }
}

/**
 * @brief 将普通字符串转成 ESP-AT 双引号参数中可安全使用的内容。
 *
 * ESP8266 AT 的配置命令使用双引号包裹字符串参数。如果设备名、用户名等字段
 * 包含 `"` 或 `\`，必须先转义，否则 AT 解析器会把内容误判为命令参数边界。
 */
static gw_status_t esp8266_escape_at_string(const char *input, char *output, size_t output_size)
{
    size_t out_index = 0u;

    if ((input == 0) || (output == 0) || (output_size == 0u)) {
        return GW_ERR_INVALID_ARG;
    }

    for (size_t i = 0u; input[i] != '\0'; ++i) {
        const char ch = input[i];

        if ((ch == '"') || (ch == '\\')) {
            if ((out_index + 2u) >= output_size) {
                return GW_ERR_OVERFLOW;
            }
            output[out_index++] = '\\';
            output[out_index++] = ch;
        } else {
            if ((out_index + 1u) >= output_size) {
                return GW_ERR_OVERFLOW;
            }
            output[out_index++] = ch;
        }
    }

    output[out_index] = '\0';
    return GW_OK;
}

/* 为不走任务阻塞的路径提供短延时。 */
static void esp8266_busy_delay_ms(uint32_t ms)
{
    while (ms-- > 0u) {
        volatile uint32_t cycles = SystemCoreClock / 5000u;
        if (cycles == 0u) {
            cycles = 1u;
        }
        while (cycles-- > 0u) {
            __NOP();
        }
    }
}

/* 按字符串长度阻塞发送一条 AT 命令。 */
static gw_status_t esp8266_send_raw(gw_esp8266_t *dev, const char *command)
{
    size_t length;

    if ((dev == 0) || (dev->uart == 0) || (command == 0)) {
        return GW_ERR_INVALID_ARG;
    }

    length = strlen(command);
    if (HAL_UART_Transmit(dev->uart, (uint8_t *)command, (uint16_t)length, ESP8266_AT_STEP_TIMEOUT_MS) != HAL_OK) {
        return GW_ERR_IO;
    }

    return GW_OK;
}

/* 发送指定长度字节，不把二进制 0 当字符串终止符。 */
static gw_status_t esp8266_send_bytes(gw_esp8266_t *dev, const uint8_t *data, uint16_t length)
{
    if ((dev == 0) || (dev->uart == 0) || (data == 0) || (length == 0u)) {
        return GW_ERR_INVALID_ARG;
    }

    if (HAL_UART_Transmit(dev->uart, (uint8_t *)data, length, ESP8266_AT_STEP_TIMEOUT_MS) != HAL_OK) {
        return GW_ERR_IO;
    }

    return GW_OK;
}

/**
 * @brief 等待 AT 令牌并记录可打印的应答副本。
 * CONNACK `20 02 00 00` 经 `+IPD,4:` 上报，含 0x00。
 * 令牌匹配使用原始字节滑动窗口；C 字符串匹配会在 0x00 处截断。
 * last_response 仅供日志查看，不可打印字节映射为 '.'。
 */
static gw_status_t esp8266_wait_token(gw_esp8266_t *dev, const char *token, uint32_t timeout_ms)
{
    uint8_t window[ESP8266_AT_TOKEN_WINDOW_BYTES];
    uint16_t window_length = 0u;
    size_t token_length;
    uint32_t start;

    if ((dev == 0) || (dev->uart == 0) || (token == 0)) {
        return GW_ERR_INVALID_ARG;
    }

    token_length = strlen(token);
    if ((token_length == 0u) || (token_length > sizeof(window))) {
        return GW_ERR_INVALID_ARG;
    }

    memset(dev->last_response, 0, sizeof(dev->last_response));
    dev->last_response_len = 0u;
    start = HAL_GetTick();
    while ((uint32_t)(HAL_GetTick() - start) < timeout_ms) {
        uint8_t byte;

        if (esp8266_rx_pop(dev, &byte) == 0u) {
            esp8266_wait_rx(dev, start, timeout_ms);
            continue;
        }

        if (dev->last_response_len < (uint16_t)(sizeof(dev->last_response) - 1u)) {
            dev->last_response[dev->last_response_len++] = esp8266_log_char(byte);
            dev->last_response[dev->last_response_len] = '\0';
        }

        /*
         * MQTT 订阅 URC 与 AT 命令应答共用 USART2。发布遥测或 ACK 时仍可能收到
         * 下行命令，必须先交给上层长度解析器。若上层确认字节属于 URC，就清空
         * 命令令牌窗口，避免二进制 payload 里的 "OK" 被误判为命令成功。
         */
        if ((dev->rx_observer != 0) &&
            (dev->rx_observer(dev->rx_observer_context, byte) != 0u)) {
            window_length = 0u;
            continue;
        }

        if (window_length == sizeof(window)) {
            memmove(window, &window[1], sizeof(window) - 1u);
            window_length = (uint16_t)(sizeof(window) - 1u);
        }
        window[window_length++] = byte;

        if ((window_length >= (uint16_t)token_length) &&
            (memcmp(&window[window_length - (uint16_t)token_length], token, token_length) == 0)) {
            return GW_OK;
        }

        /*
         * "ERROR" 也要用同样的方式匹配：AT 固件用它报告命令语法或状态错误，
         * 与超时区分开才能让上层知道"设备明确拒绝"，而不是"设备没吭声"。
         */
        if ((window_length >= 5u) && (memcmp(&window[window_length - 5u], "ERROR", 5u) == 0)) {
            return GW_ERR_IO;
        }
    }

    return GW_ERR_TIMEOUT;
}

/**
 * @brief 在超时内取出 `length` 个原始字节。
 *
 * 供 `+IPD` 载荷这类二进制内容使用：不做任何字符串解释，也不因为 0x00 提前结束。
 * 超时按整体期限计算，避免逐字节重置导致总等待时间被无限拉长。
 */
static gw_status_t esp8266_read_bytes(gw_esp8266_t *dev,
                                      uint8_t *buffer,
                                      uint16_t length,
                                      uint32_t timeout_ms)
{
    uint32_t start;
    uint16_t got = 0u;

    if ((dev == 0) || (buffer == 0)) {
        return GW_ERR_INVALID_ARG;
    }

    start = HAL_GetTick();
    while (got < length) {
        if (esp8266_rx_pop(dev, &buffer[got]) != 0u) {
            got++;
            continue;
        }
        if ((uint32_t)(HAL_GetTick() - start) >= timeout_ms) {
            return GW_ERR_TIMEOUT;
        }
        esp8266_wait_rx(dev, start, timeout_ms);
    }

    return GW_OK;
}

/* 读取 +IPD 长度声明的完整载荷。
 * 调用前须已匹配 "+IPD,"；残留字节会干扰下一条 AT 应答匹配。
 */
static gw_status_t esp8266_take_ipd(gw_esp8266_t *dev,
                                    uint8_t *payload,
                                    uint16_t capacity,
                                    uint16_t *payload_length,
                                    uint32_t timeout_ms)
{
    uint32_t start;
    uint32_t value = 0u;
    uint8_t byte;
    uint8_t digits = 0u;
    gw_status_t status;

    if ((dev == 0) || (payload_length == 0)) {
        return GW_ERR_INVALID_ARG;
    }

    start = HAL_GetTick();
    for (;;) {
        if (esp8266_rx_pop(dev, &byte) == 0u) {
            if ((uint32_t)(HAL_GetTick() - start) >= timeout_ms) {
                return GW_ERR_TIMEOUT;
            }
            esp8266_wait_rx(dev, start, timeout_ms);
            continue;
        }

        if (byte == (uint8_t)':') {
            break;
        }
        if ((byte < (uint8_t)'0') || (byte > (uint8_t)'9')) {
            /* 不是 `+IPD,<len>:` 的格式，说明两端对 URC 形态的理解不一致。 */
            return GW_ERR_IO;
        }
        if (digits >= 5u) {
            return GW_ERR_OVERFLOW;
        }
        value = (value * 10u) + (uint32_t)(byte - (uint8_t)'0');
        digits++;
    }

    if (value > (uint32_t)capacity) {
        return GW_ERR_OVERFLOW;
    }
    if (value == 0u) {
        *payload_length = 0u;
        return GW_OK;
    }

    status = esp8266_read_bytes(dev, payload, (uint16_t)value, timeout_ms);
    if (status != GW_OK) {
        return status;
    }
    *payload_length = (uint16_t)value;

    return GW_OK;
}

/* 发送 AT 命令并等待终止应答，等待期间继续处理串口接收。 */
static gw_status_t esp8266_command(gw_esp8266_t *dev, const char *command, const char *ok_token, uint32_t timeout_ms)
{
    gw_status_t status;

    status = esp8266_send_raw(dev, command);
    if (status != GW_OK) {
        return status;
    }

    return esp8266_wait_token(dev, ok_token, timeout_ms);
}

/* 按 MQTT 基 128 变长格式编码 Remaining Length。 */
static uint16_t mqtt_encode_remaining_length(uint8_t *buffer, uint32_t value)
{
    uint16_t count = 0u;

    do {
        uint8_t encoded = (uint8_t)(value % 128u);
        value /= 128u;
        if (value > 0u) {
            encoded |= 0x80u;
        }
        buffer[count++] = encoded;
    } while ((value > 0u) && (count < 4u));

    return count;
}

/* 在 MQTT UTF-8 字节串前写入两字节大端长度。 */
static gw_status_t mqtt_write_utf8(uint8_t *buffer, uint16_t buffer_size, uint16_t *offset, const char *text)
{
    size_t length;

    if ((buffer == 0) || (offset == 0) || (text == 0)) {
        return GW_ERR_INVALID_ARG;
    }

    length = strlen(text);
    if ((length > 65535u) || (((uint32_t)*offset + 2u + (uint32_t)length) > buffer_size)) {
        return GW_ERR_OVERFLOW;
    }

    buffer[(*offset)++] = (uint8_t)((length >> 8u) & 0xFFu);
    buffer[(*offset)++] = (uint8_t)(length & 0xFFu);
    memcpy(&buffer[*offset], text, length);
    *offset = (uint16_t)((uint32_t)*offset + (uint32_t)length);

    return GW_OK;
}

/* 建立 MQTT 回退路径使用的 TCP 连接。 */
static gw_status_t esp8266_tcp_connect(gw_esp8266_t *dev, const char *host, uint16_t port)
{
    char command[96];
    int written;
    gw_status_t status;

    status = esp8266_command(dev, "AT+CIPMUX=0\r\n", "OK", ESP8266_AT_STEP_TIMEOUT_MS);
    if (status != GW_OK) {
        return status;
    }

    (void)esp8266_command(dev, "AT+CIPCLOSE\r\n", "OK", ESP8266_AT_STEP_TIMEOUT_MS);

    written = snprintf(command, sizeof(command), "AT+CIPSTART=\"TCP\",\"%s\",%u\r\n", host, (unsigned)port);
    if ((written <= 0) || ((size_t)written >= sizeof(command))) {
        return GW_ERR_OVERFLOW;
    }

    status = esp8266_send_raw(dev, command);
    if (status != GW_OK) {
        return status;
    }

    status = esp8266_wait_token(dev, "CONNECT", 10000u);
    if (status == GW_OK) {
        (void)esp8266_wait_token(dev, "OK", ESP8266_AT_STEP_TIMEOUT_MS);
    }

    return status;
}

/* 通过 AT 数据发送握手写入一份 MQTT 报文。 */
static gw_status_t esp8266_tcp_send_packet(gw_esp8266_t *dev, const uint8_t *packet, uint16_t length)
{
    char command[32];
    int written;
    gw_status_t status;

    if ((packet == 0) || (length == 0u)) {
        return GW_ERR_INVALID_ARG;
    }

    written = snprintf(command, sizeof(command), "AT+CIPSEND=%u\r\n", (unsigned)length);
    if ((written <= 0) || ((size_t)written >= sizeof(command))) {
        return GW_ERR_OVERFLOW;
    }

    status = esp8266_send_raw(dev, command);
    if (status != GW_OK) {
        return status;
    }

    status = esp8266_wait_token(dev, ">", ESP8266_AT_MQTT_TIMEOUT_MS);
    if (status != GW_OK) {
        return status;
    }

    status = esp8266_send_bytes(dev, packet, length);
    if (status != GW_OK) {
        return status;
    }

    return esp8266_wait_token(dev, "SEND OK", ESP8266_AT_MQTT_TIMEOUT_MS);
}

/* 建立 TCP 后发送 MQTT CONNECT，并等待 CONNACK。 */
static gw_status_t esp8266_mqtt_tcp_connect(gw_esp8266_t *dev,
                                            const char *client_id,
                                            const char *host,
                                            uint16_t port,
                                            uint16_t keepalive_sec)
{
    uint8_t packet[128];
    uint8_t connack[ESP8266_MQTT_CONNACK_BYTES];
    uint16_t connack_length = 0u;
    uint16_t offset = 0u;
    uint16_t remaining_len;
    uint16_t fixed_index = 0u;
    gw_status_t status;

    status = esp8266_tcp_connect(dev, host, port);
    if (status != GW_OK) {
        return status;
    }

    packet[fixed_index++] = 0x10u;
    remaining_len = (uint16_t)(10u + 2u + strlen(client_id));
    fixed_index = (uint16_t)(fixed_index + mqtt_encode_remaining_length(&packet[fixed_index], remaining_len));
    offset = fixed_index;

    status = mqtt_write_utf8(packet, sizeof(packet), &offset, "MQTT");
    if (status != GW_OK) {
        return status;
    }
    packet[offset++] = 0x04u;
    packet[offset++] = 0x02u;
    packet[offset++] = (uint8_t)((keepalive_sec >> 8u) & 0xFFu);
    packet[offset++] = (uint8_t)(keepalive_sec & 0xFFu);
    status = mqtt_write_utf8(packet, sizeof(packet), &offset, client_id);
    if (status != GW_OK) {
        return status;
    }

    status = esp8266_tcp_send_packet(dev, packet, offset);
    if (status != GW_OK) {
        return status;
    }

    /*
     * TCP 连通后还须读取完整 4 B CONNACK 并校验返回码。
     * +IPD 载荷必须按长度取尽，避免残留字节干扰下一条 AT 应答。
     */
    dev->last_connack_rc = 0xFFu;

    status = esp8266_wait_token(dev, "+IPD,", ESP8266_AT_MQTT_TIMEOUT_MS);
    if (status != GW_OK) {
        return (status == GW_ERR_IO) ? GW_ERR_IO : GW_ERR_TIMEOUT;
    }

    status = esp8266_take_ipd(dev,
                              connack,
                              (uint16_t)sizeof(connack),
                              &connack_length,
                              ESP8266_AT_MQTT_TIMEOUT_MS);
    if (status != GW_OK) {
        return status;
    }
    if ((connack_length != (uint16_t)ESP8266_MQTT_CONNACK_BYTES) ||
        (connack[0] != 0x20u) || (connack[1] != 0x02u)) {
        return GW_ERR_IO;
    }

    dev->last_connack_rc = connack[3];
    if (connack[3] != 0x00u) {
        /*
         * 0x01 协议版本不支持 / 0x02 客户端 ID 被拒 / 0x03 服务不可用 /
         * 0x04 用户名或密码错误 / 0x05 未授权。返回 GW_ERR_IO 让上层区分
         * "链路通但被拒绝" 与 "根本没连上"。
         */
        return GW_ERR_IO;
    }

    return GW_OK;
}

/**
 * @brief 按长度组装并发送一个 MQTT PUBLISH（3.1.1，QoS0）。
 *
 * 二进制安全：载荷长度由参数给出，内部不做 strlen，因此载荷内含 0x00/0x0D/0x0A
 * 都不会被截断或误判边界。缓冲不足时明确返回 GW_ERR_OVERFLOW。
 */
static gw_status_t esp8266_mqtt_tcp_publish_bytes(gw_esp8266_t *dev,
                                                  const char *topic,
                                                  const uint8_t *payload,
                                                  uint32_t payload_length)
{
    uint8_t packet[ESP8266_MQTT_TX_BUFFER_BYTES];
    uint16_t topic_len;
    uint32_t remaining_len;
    uint16_t offset = 0u;
    uint16_t fixed_index = 0u;
    uint16_t encoded_len;

    if ((dev == 0) || (topic == 0)) {
        return GW_ERR_INVALID_ARG;
    }
    if ((payload == 0) && (payload_length != 0u)) {
        return GW_ERR_INVALID_ARG;
    }

    topic_len = (uint16_t)strlen(topic);
    remaining_len = 2u + (uint32_t)topic_len + payload_length;
    if ((remaining_len + 5u) > (uint32_t)sizeof(packet)) {
        return GW_ERR_OVERFLOW;
    }

    packet[fixed_index++] = 0x30u;
    encoded_len = mqtt_encode_remaining_length(&packet[fixed_index], remaining_len);
    fixed_index = (uint16_t)(fixed_index + encoded_len);
    offset = fixed_index;

    packet[offset++] = (uint8_t)((topic_len >> 8u) & 0xFFu);
    packet[offset++] = (uint8_t)(topic_len & 0xFFu);
    memcpy(&packet[offset], topic, topic_len);
    offset = (uint16_t)(offset + topic_len);
    if (payload_length != 0u) {
        memcpy(&packet[offset], payload, payload_length);
        offset = (uint16_t)(offset + payload_length);
    }

    return esp8266_tcp_send_packet(dev, packet, offset);
}

/* 绑定 UART 和接收上下文，准备 ESP-AT 交互。 */
gw_status_t gw_esp8266_init(gw_esp8266_t *dev, UART_HandleTypeDef *uart)
{
    if ((dev == 0) || (uart == 0)) {
        return GW_ERR_INVALID_ARG;
    }

#if GW_ESP_RX_BLOCKING_WAIT
    /* 重新初始化使旧任务绑定失效；调用者在每次波特率探测前重新绑定。 */
    {
        uint32_t primask = __get_PRIMASK();
        __disable_irq();
        s_esp8266_rx_waiting = 0u;
        s_esp8266_rx_task = NULL;
        if (primask == 0u) {
            __enable_irq();
        }
    }
#endif
    dev->uart = uart;
    memset(dev->last_response, 0, sizeof(dev->last_response));
    dev->last_response_len = 0u;
    dev->mqtt_transport_mode = ESP8266_MQTT_MODE_NONE;
    dev->rx_observer = 0;
    dev->rx_observer_context = 0;
    dev->audio_trace = 0;
    esp8266_rx_reset(dev);
    s_esp8266_irq_dev = dev;

    return GW_OK;
}

/* 切换 STM32 UART 的接收和发送速率。 */
gw_status_t gw_esp8266_set_baudrate(gw_esp8266_t *dev, uint32_t baudrate)
{
    if ((dev == 0) || (dev->uart == 0) || (baudrate == 0u)) {
        return GW_ERR_INVALID_ARG;
    }

    if (HAL_UART_DeInit(dev->uart) != HAL_OK) {
        return GW_ERR_IO;
    }
    dev->uart->Init.BaudRate = baudrate;
    if (HAL_UART_Init(dev->uart) != HAL_OK) {
        return GW_ERR_IO;
    }

    /* 清除上电启动乱码可能留下的 FE/ORE，再启动持续单字节中断接收。 */
    __HAL_UART_CLEAR_OREFLAG(dev->uart);
    dev->uart->ErrorCode = HAL_UART_ERROR_NONE;
    esp8266_rx_reset(dev);
    esp8266_rx_arm(dev);
    memset(dev->last_response, 0, sizeof(dev->last_response));
    dev->last_response_len = 0u;
    return GW_OK;
}

#if GW_ESP_TARGET_BAUD > 115200
/* 协调 ESP 会话波特率和 MCU UART 切换，并验证新速率。 */
gw_status_t gw_esp8266_switch_baud_session(gw_esp8266_t *dev, uint32_t baudrate)
{
    char command[48];
    char *baud_line;
    unsigned long actual_baud = 0u;
    gw_status_t status;

    (void)snprintf(command, sizeof(command), "AT+UART_CUR=%lu,8,1,0,0\r\n",
                   (unsigned long)baudrate);
    status = esp8266_send_raw(dev, command);
    if (status != GW_OK) return status;
    esp8266_busy_delay_ms(150u);
    status = gw_esp8266_set_baudrate(dev, baudrate);
    if (status != GW_OK) return status;
    status = gw_esp8266_probe_at(dev, 1500u);
    if (status != GW_OK) return status;
    status = esp8266_command(dev, "AT+UART_CUR?\r\n", "OK", 1500u);
    if (status != GW_OK) return status;
    baud_line = strstr(dev->last_response, "+UART_CUR:");
    if (baud_line == NULL || sscanf(baud_line, "+UART_CUR:%lu", &actual_baud) != 1)
        return GW_ERR_IO;
    if (actual_baud * 100u < baudrate * 99u || actual_baud * 100u > baudrate * 101u)
        return GW_ERR_IO;
    return GW_OK;
}
#endif

/* 用 AT 应答判断当前 UART 速率下模块是否可通信。 */
gw_status_t gw_esp8266_probe_at(gw_esp8266_t *dev, uint32_t timeout_ms)
{
    if (dev == 0) {
        return GW_ERR_INVALID_ARG;
    }

    /*
     * 先发送空行清理 ESP8266 AT 命令解析器中可能残留的半行输入，再发送 AT。
     * 该函数只确认串口链路和 AT 固件响应，不改变 Wi-Fi 工作模式。
     */
    esp8266_rx_reset(dev);
    (void)esp8266_send_raw(dev, "\r\n");
    esp8266_busy_delay_ms(50u);
    esp8266_rx_reset(dev);
    return esp8266_command(dev, "AT\r\n", "OK", timeout_ms);
}

/* 发起 ESP-AT 软件复位并按驱动流程等待模块可用。 */
gw_status_t gw_esp8266_reset(gw_esp8266_t *dev, uint32_t timeout_ms)
{
    gw_status_t status;

    if ((dev == 0) || (dev->uart == 0) || (timeout_ms == 0u)) {
        return GW_ERR_INVALID_ARG;
    }

    /* Do not feed reboot text into the MQTT +MQTTSUBRECV stream parser. */
    dev->rx_observer = 0;
    dev->rx_observer_context = 0;
    dev->audio_trace = 0;
    esp8266_rx_reset(dev);
    status = esp8266_send_raw(dev, "AT+RST\r\n");
    if (status != GW_OK) {
        return status;
    }

    status = esp8266_wait_token(dev, "ready", timeout_ms);
    if (status != GW_OK) {
        return status;
    }

    /* The ready banner is emitted before every AT service has resumed. */
    esp8266_busy_delay_ms(250u);
    return gw_esp8266_probe_at(dev, ESP8266_AT_STEP_TIMEOUT_MS);
}

/* 在对应 UART 的 ISR 中收下字节、续挂接收并通知任务。 */
void HAL_UART_RxCpltCallback(UART_HandleTypeDef *huart)
{
    gw_esp8266_t *dev = s_esp8266_irq_dev;

    if ((dev != 0) && (dev->uart == huart)) {
        uint16_t head = dev->rx_head;
        uint16_t next = (uint16_t)((head + 1u) % ESP8266_RX_RING_BYTES);

        if (next != dev->rx_tail) {
            dev->rx_ring[head] = dev->rx_irq_byte;
            dev->rx_head = next;
        } else {
            dev->rx_overflow_count++;
        }
        esp8266_rx_arm(dev);
        esp8266_rx_wake_from_isr();
    }
}

/* 记录对应 UART 的错误并尝试恢复接收。 */
void HAL_UART_ErrorCallback(UART_HandleTypeDef *huart)
{
    gw_esp8266_t *dev = s_esp8266_irq_dev;

    if ((dev != 0) && (dev->uart == huart)) {
        __HAL_UART_CLEAR_OREFLAG(huart);
        esp8266_rx_arm(dev);
        esp8266_rx_wake_from_isr();
    }
}

/* 通过 AT 请求加入指定 Wi-Fi，返回入网结果。 */
gw_status_t gw_esp8266_connect_wifi(gw_esp8266_t *dev,
                                    const char *ssid,
                                    const char *password,
                                    uint32_t timeout_ms)
{
    char command[96];
    int written;
    gw_status_t status;

    if ((dev == 0) || (ssid == 0) || (password == 0)) {
        return GW_ERR_INVALID_ARG;
    }

    status = gw_esp8266_probe_at(dev, ESP8266_AT_STEP_TIMEOUT_MS);
    if (status != GW_OK) {
        return status;
    }

    status = esp8266_command(dev, "ATE0\r\n", "OK", ESP8266_AT_STEP_TIMEOUT_MS);
    if (status != GW_OK) {
        return status;
    }

    status = esp8266_command(dev, "AT+CWMODE=1\r\n", "OK", ESP8266_AT_STEP_TIMEOUT_MS);
    if (status != GW_OK) {
        return status;
    }

    written = snprintf(command, sizeof(command), "AT+CWJAP=\"%s\",\"%s\"\r\n", ssid, password);
    if ((written <= 0) || ((size_t)written >= sizeof(command))) {
        return GW_ERR_OVERFLOW;
    }

    status = esp8266_send_raw(dev, command);
    if (status != GW_OK) {
        return status;
    }

    status = esp8266_wait_token(dev, "WIFI GOT IP", timeout_ms);
    if (status == GW_OK) {
        return esp8266_wait_token(dev, "OK", ESP8266_AT_STEP_TIMEOUT_MS);
    }

    return status;
}

/* 建立 MQTT 会话，按配置选择 ESP-AT 模式或 TCP 路径。 */
gw_status_t gw_esp8266_mqtt_connect(gw_esp8266_t *dev,
                                    const char *client_id,
                                    const char *host,
                                    uint16_t port,
                                    uint16_t keepalive_sec)
{
    char command[192];
    char escaped_client_id[64];
    int written;
    gw_status_t status;

    if ((dev == 0) || (client_id == 0) || (host == 0) || (port == 0u) || (keepalive_sec == 0u)) {
        return GW_ERR_INVALID_ARG;
    }

    /*
     * ESP-AT MQTT 命令集由 AT 固件版本决定。如果模块返回 ERROR，本函数把它转换成
     * GW_ERR_IO，应用层只记录失败，不把 MQTT 链路伪装成已连接。
     */
    status = esp8266_escape_at_string(client_id, escaped_client_id, sizeof(escaped_client_id));
    if (status != GW_OK) {
        return status;
    }

    dev->mqtt_transport_mode = ESP8266_MQTT_MODE_NONE;
    dev->mqtt_at_step_fail = GW_ESP8266_MQTT_STEP_NONE;
    dev->last_connack_rc = 0xFFu;

    /* Broker 断开后 MQTTCLEAN 可能需数秒释放 TCP 控制块。
     * 使用 MQTT 命令超时，待清理完成再执行 USERCFG/CONN。
     */
    status = esp8266_command(dev, "AT+MQTTCLEAN=0\r\n", "OK", ESP8266_AT_MQTT_TIMEOUT_MS);
    if (status == GW_ERR_TIMEOUT) {
        /*
         * 模块沉默通常是 UART 应答丢失，不能据此切换到 TCP fallback。
         * 否则原生 MQTT 连接可能已经建立，只是 MCU 没看到 OK；此时再开 TCP
         * 会在 Broker 上留下两条来自同一 ESP 的会话并造成反复掉线。
         */
        dev->mqtt_at_step_fail = GW_ESP8266_MQTT_STEP_CLEAN;
        return status;
    }
    /* 没有活动 MQTT 配置时，部分官方 ESP-AT 版本会让 CLEAN 返回 ERROR，可继续配置。 */
    if ((status != GW_OK) && (status != GW_ERR_IO)) {
        dev->mqtt_at_step_fail = GW_ESP8266_MQTT_STEP_CLEAN;
        return status;
    }

    written = snprintf(command,
                       sizeof(command),
                       "AT+MQTTUSERCFG=0,1,\"%s\",\"\",\"\",0,0,\"\"\r\n",
                       escaped_client_id);
    if ((written <= 0) || ((size_t)written >= sizeof(command))) {
        return GW_ERR_OVERFLOW;
    }
    status = esp8266_command(dev, command, "OK", ESP8266_AT_MQTT_TIMEOUT_MS);
    if (status != GW_OK) {
        dev->mqtt_at_step_fail = GW_ESP8266_MQTT_STEP_USERCFG;
        if (status == GW_ERR_IO) {
            /* 明确 ERROR 才说明固件不支持 AT-MQTT，此时允许使用兼容 TCP 通道。 */
            status = esp8266_mqtt_tcp_connect(dev, client_id, host, port, keepalive_sec);
            if (status == GW_OK) {
                dev->mqtt_transport_mode = ESP8266_MQTT_MODE_TCP;
            }
        }
        return status;
    }

    written = snprintf(command,
                       sizeof(command),
                       "AT+MQTTCONNCFG=0,%u,0,\"\",\"\",0,0\r\n",
                       (unsigned)keepalive_sec);
    if ((written <= 0) || ((size_t)written >= sizeof(command))) {
        return GW_ERR_OVERFLOW;
    }
    status = esp8266_command(dev, command, "OK", ESP8266_AT_MQTT_TIMEOUT_MS);
    if (status != GW_OK) {
        dev->mqtt_at_step_fail = GW_ESP8266_MQTT_STEP_CONNCFG;
        return status;
    }

    written = snprintf(command,
                       sizeof(command),
                       "AT+MQTTCONN=0,\"%s\",%u,1\r\n",
                       host,
                       (unsigned)port);
    if ((written <= 0) || ((size_t)written >= sizeof(command))) {
        return GW_ERR_OVERFLOW;
    }

    status = esp8266_command(dev, command, "OK", 15000u);
    if (status == GW_OK) {
        dev->mqtt_transport_mode = ESP8266_MQTT_MODE_AT;
        return GW_OK;
    }

    dev->mqtt_at_step_fail = GW_ESP8266_MQTT_STEP_CONN;
    /*
     * Broker 可能已建立会话而 UART 丢失 OK；不切换 TCP 模式。
     * 上层重试前执行 MQTTCLEAN，释放可能残留的会话。
     */
    return status;
}

/* 按指定 Topic 和 QoS 发送文本载荷。 */
gw_status_t gw_esp8266_mqtt_publish(gw_esp8266_t *dev,
                                    const char *topic,
                                    const char *payload,
                                    uint8_t qos,
                                    uint8_t retain,
                                    uint32_t timeout_ms)
{
    if (payload == 0) {
        return GW_ERR_INVALID_ARG;
    }

    /* 文本发布只是二进制发布在"长度 = strlen"下的特例，避免两套发送逻辑漂移。 */
    return gw_esp8266_mqtt_publish_binary(dev,
                                          topic,
                                          (const uint8_t *)payload,
                                          (uint32_t)strlen(payload),
                                          qos,
                                          retain,
                                          timeout_ms);
}

/* 取串口发送阶段的周期计数，用于录音上传诊断。 */
static uint32_t esp8266_audio_cycles(void)
{
#ifdef GW_HOST_TEST
    return HAL_GetTick() * 168000u;
#else
    return DWT->CYCCNT;
#endif
}

/* 执行二进制发布握手，分别记录提示符、数据发送和结果等待耗时。 */
gw_status_t gw_esp8266_mqtt_publish_binary(gw_esp8266_t *dev,
                                           const char *topic,
                                           const uint8_t *payload,
                                           uint32_t payload_length,
                                           uint8_t qos,
                                           uint8_t retain,
                                           uint32_t timeout_ms)
{
    char command[128];
    int written;
    gw_status_t status;

    if ((dev == 0) || (topic == 0) || (qos > 1u) || (retain > 1u)) {
        return GW_ERR_INVALID_ARG;
    }
    if ((payload == 0) && (payload_length != 0u)) {
        return GW_ERR_INVALID_ARG;
    }
    /* AT+MQTTPUBRAW 的长度字段是十进制文本长度，实际受 AT 单包上限约束。 */
    if (payload_length > 0xFFFFu) {
        return GW_ERR_OVERFLOW;
    }

    if (dev->mqtt_transport_mode == ESP8266_MQTT_MODE_TCP) {
        (void)qos;
        (void)retain;
        return esp8266_mqtt_tcp_publish_bytes(dev, topic, payload, payload_length);
    }

    /* RAW 发布保留 0x00/0x0D/0x0A 和 JSON 引号，绕开 AT 单行长度限制。
     * 提示符 '>' 后按 payload_length 原样发送，不经过字符串处理。
     */
    written = snprintf(command,
                       sizeof(command),
                       "AT+MQTTPUBRAW=0,\"%s\",%lu,%u,%u\r\n",
                       topic,
                       (unsigned long)payload_length,
                       (unsigned)qos,
                       (unsigned)retain);
    if ((written <= 0) || ((size_t)written >= sizeof(command))) {
        return GW_ERR_OVERFLOW;
    }

    status = esp8266_send_raw(dev, command);
    if (status != GW_OK) {
        return status;
    }

    if (dev->audio_trace != 0) {
        dev->audio_trace->command = esp8266_audio_cycles();
        dev->audio_trace->valid = 1u;
    }
    status = esp8266_wait_token(dev, ">", timeout_ms);
    if (status != GW_OK) {
        return status;
    }

    if (dev->audio_trace != 0) {
        dev->audio_trace->prompt = esp8266_audio_cycles();
        dev->audio_trace->data_begin = esp8266_audio_cycles();
        dev->audio_trace->valid |= 2u;
    }
    if (payload_length != 0u) {
        if (HAL_UART_Transmit(dev->uart,
                              (uint8_t *)payload,
                              (uint16_t)payload_length,
                              ESP8266_AT_STEP_TIMEOUT_MS) != HAL_OK) {
            return GW_ERR_IO;
        }
    }

    if (dev->audio_trace != 0) {
        dev->audio_trace->data_end = esp8266_audio_cycles();
        dev->audio_trace->valid |= 4u;
    }
    status = esp8266_wait_token(dev, "OK", timeout_ms);
    if ((dev->audio_trace != 0) && (status == GW_OK)) {
        dev->audio_trace->response = esp8266_audio_cycles();
        dev->audio_trace->valid |= 8u;
    }
    return status;
}

/* 为当前 MQTT 会话订阅下行 Topic。 */
gw_status_t gw_esp8266_mqtt_subscribe(gw_esp8266_t *dev, const char *topic, uint8_t qos)
{
    char command[128];
    int written;

    if ((dev == 0) || (topic == 0) || (qos > 1u)) {
        return GW_ERR_INVALID_ARG;
    }
    if (dev->mqtt_transport_mode != ESP8266_MQTT_MODE_AT) {
        /*
         * 当前 TCP fallback 只实现 CONNECT/PUBLISH，尚未实现 SUBSCRIBE 包解析。
         * 明确返回不支持，避免网页命令看似已下发但 MCU 实际无法收到。
         */
        return GW_ERR_UNSUPPORTED;
    }

    written = snprintf(command, sizeof(command), "AT+MQTTSUB=0,\"%s\",%u\r\n", topic, (unsigned)qos);
    if ((written <= 0) || ((size_t)written >= sizeof(command))) {
        return GW_ERR_OVERFLOW;
    }

    return esp8266_command(dev, command, "OK", ESP8266_AT_MQTT_TIMEOUT_MS);
}

/* 从驱动接收缓冲读取已经到达的字节。 */
uint32_t gw_esp8266_rx_read(gw_esp8266_t *dev, uint8_t *buffer, uint32_t capacity)
{
    uint32_t count = 0u;

    if ((dev == 0) || (buffer == 0)) {
        return 0u;
    }

    while (count < capacity) {
        if (esp8266_rx_pop(dev, &buffer[count]) == 0u) {
            break;
        }
        count++;
    }

    return count;
}

/* 绑定接收观察回调，使命令等待期间收到的 URC 也能交给解析器。 */
void gw_esp8266_set_rx_observer(gw_esp8266_t *dev,
                                gw_esp8266_rx_observer_t observer,
                                void *context)
{
    if (dev == 0) {
        return;
    }
    dev->rx_observer = observer;
    dev->rx_observer_context = context;
}

/* 在任务上下文抽取接收字节并交给观察回调。 */
gw_status_t gw_esp8266_poll(gw_esp8266_t *dev, uint32_t timeout_ms)
{
    uint32_t start;
    uint16_t index = 0u;

    if ((dev == 0) || (dev->uart == 0)) {
        return GW_ERR_INVALID_ARG;
    }

    memset(dev->last_response, 0, sizeof(dev->last_response));
    dev->last_response_len = 0u;
    start = HAL_GetTick();
    while ((uint32_t)(HAL_GetTick() - start) < timeout_ms) {
        uint8_t byte;
        if (esp8266_rx_pop(dev, &byte) != 0u) {
            if (index < (uint16_t)(sizeof(dev->last_response) - 1u)) {
                /* 与 esp8266_wait_token 一致：可打印化，避免 0x00 让日志被静默截断。 */
                dev->last_response[index++] = esp8266_log_char(byte);
                dev->last_response[index] = '\0';
                dev->last_response_len = index;
            }
        } else {
            esp8266_wait_rx(dev, start, timeout_ms);
        }
    }

    return (index > 0u) ? GW_OK : GW_ERR_TIMEOUT;
}

/* 查询 AT+GMR，响应保存在 last_response，不修改模块状态。
 * ESP-AT MQTT 命令参数随固件版本变化，版本随启动日志记录。
 */
gw_status_t gw_esp8266_query_at_version(gw_esp8266_t *dev)
{
    if (dev == 0) {
        return GW_ERR_INVALID_ARG;
    }

    return esp8266_command(dev, "AT+GMR\r\n", "OK", ESP8266_AT_STEP_TIMEOUT_MS);
}
