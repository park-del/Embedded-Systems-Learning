/**
 ******************************************************************************
 * @file    test_esp8266_rx_wait.c
 * @brief   ESP 接收通知等待主机回归
 * @details 模拟通知、调度和 UART 到达时机，检查等待与唤醒竞争。
 *          使用约束与原有说明：
 *          The parser regressions and their HAL script run against the RTOS-enabled driver.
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

#define main parser_regression_main
#include "test_esp8266_at_parser.c"
#undef main

#include "FreeRTOS.h"
#include "task.h"

static BaseType_t s_scheduler = taskSCHEDULER_RUNNING;
static TaskHandle_t s_current_task = (TaskHandle_t)(uintptr_t)1u;
static unsigned s_critical_depth;
static unsigned s_wait_calls;
static unsigned s_notify_calls;
static unsigned s_yields;
static uint32_t s_pending;
static uint32_t s_max_wait;
static unsigned s_inject_at_exit;
static void (*s_on_wait)(unsigned call);

BaseType_t xTaskGetSchedulerState(void) { return s_scheduler; }
TaskHandle_t xTaskGetCurrentTaskHandle(void) { return s_current_task; }
void rx_test_enter_critical(void) { ++s_critical_depth; }
void rx_test_exit_critical(void)
{
    expect_true("balanced critical section", s_critical_depth != 0u);
    --s_critical_depth;
    if ((s_critical_depth == 0u) && (s_inject_at_exit != 0u)) {
        s_inject_at_exit = 0u;
        feed((const uint8_t *)"OK\r\n", 4u);
    }
}
void rx_test_yield(BaseType_t woken)
{
    if (woken != pdFALSE) ++s_yields;
}
void vTaskNotifyGiveFromISR(TaskHandle_t task, BaseType_t *woken)
{
    expect_true("ISR not inside masked test section", s_critical_depth == 0u);
    expect_true("notify bound owner", task == (TaskHandle_t)(uintptr_t)1u);
    ++s_notify_calls;
    ++s_pending;
    *woken = pdTRUE;
}
uint32_t ulTaskNotifyTake(BaseType_t clear, TickType_t ticks)
{
    uint32_t result;
    uint32_t start = s_tick;
    expect_int("Take clears coalesced wakeups", clear, pdTRUE);
    expect_true("Take outside critical section", s_critical_depth == 0u);
    expect_true("Take has finite positive timeout", ticks > 0u && ticks < 30000u);
    if (ticks > s_max_wait) s_max_wait = ticks;
    ++s_wait_calls;
    if ((s_pending == 0u) && (s_on_wait != NULL)) s_on_wait(s_wait_calls);
    if ((s_pending == 0u) && ((uint32_t)(s_tick - start) < ticks)) {
        s_tick = start + ticks;
    }
    result = s_pending;
    s_pending = 0u;
    return result;
}

static void begin_wait_test(void)
{
    s_scheduler = taskSCHEDULER_RUNNING;
    s_current_task = (TaskHandle_t)(uintptr_t)1u;
    s_pending = 0u;
    s_wait_calls = s_notify_calls = s_yields = s_max_wait = 0u;
    s_inject_at_exit = 0u;
    s_on_wait = NULL;
    script_begin(NULL, 0u);
    expect_int("bind network task", gw_esp8266_bind_rx_task(&s_dev), GW_OK);
}

static void delayed_ok(unsigned call)
{
    (void)call;
    s_tick += 12u;
    feed((const uint8_t *)"OK\r\n", 4u);
}
static void test_delayed_response_blocks_and_coalesces(void)
{
    begin_wait_test();
    s_on_wait = delayed_ok;
    expect_int("delayed AT response", gw_esp8266_query_at_version(&s_dev), GW_OK);
    expect_int("single blocking wait", s_wait_calls, 1);
    expect_int("burst gives one notification", s_notify_calls, 1);
    expect_int("one ISR scheduling request", s_yields, 1);
    expect_true("response parsed by task", strstr(s_dev.last_response, "OK") != NULL);
}

static void test_no_lost_wakeup_before_take(void)
{
    begin_wait_test();
    /* Feed at critical exit, after the empty test but before NotifyTake. */
    s_inject_at_exit = 1u;
    expect_int("response before Take retained", gw_esp8266_query_at_version(&s_dev), GW_OK);
    expect_int("pending notification consumed", s_wait_calls, 1);
    expect_int("race notification delivered", s_notify_calls, 1);
    expect_true("did not sleep full timeout", s_tick < 100u);
}

static void test_already_buffered_response_does_not_wait(void)
{
    static const script_entry_t script[] = {
        { "AT+GMR", REPLY_LITERAL("OK\r\n") }
    };
    begin_wait_test();
    script_begin(script, 1u);
    expect_int("rebind after init", gw_esp8266_bind_rx_task(&s_dev), GW_OK);
    expect_int("buffered response", gw_esp8266_query_at_version(&s_dev), GW_OK);
    expect_int("no unnecessary wait", s_wait_calls, 0);
    expect_int("no per-byte notification when not waiting", s_notify_calls, 0);
}

static void slow_noise(unsigned call)
{
    (void)call;
    s_tick += 5u;
    feed_byte('x');
}
static void test_noise_timeout_and_tick_wrap(void)
{
    begin_wait_test();
    s_tick = UINT32_MAX - 10u;
    s_on_wait = slow_noise;
    expect_int("noise cannot restart deadline", gw_esp8266_poll(&s_dev, 30u), GW_OK);
    expect_true("deadline crosses unsigned tick wrap", s_tick < 40u);
    expect_true("finite waits under noise", s_wait_calls > 1u && s_wait_calls < 10u);
    expect_true("remaining timeout bounded", s_max_wait <= 30u);

    begin_wait_test();
    s_tick = UINT32_MAX - 10u;
    s_on_wait = slow_noise;
    expect_int("noise cannot extend AT token deadline",
               gw_esp8266_query_at_version(&s_dev), GW_ERR_TIMEOUT);
    expect_true("AT deadline across wrap", s_tick < 2020u);
}

static void test_silent_timeout_and_stale_notification(void)
{
    begin_wait_test();
    s_pending = 1u;
    expect_int("notification without bytes is not success",
               gw_esp8266_query_at_version(&s_dev), GW_ERR_TIMEOUT);
    expect_int("stale wake followed by actual blocking timeout", s_wait_calls, 2);
    expect_true("deadline not extended", s_tick >= 2000u && s_tick < 2020u);
}

static void test_binding_context_and_init(void)
{
    begin_wait_test();
    expect_int("null owner rejected", gw_esp8266_bind_rx_task(NULL), GW_ERR_INVALID_ARG);
    s_current_task = (TaskHandle_t)(uintptr_t)2u;
    expect_int("second owner rejected", gw_esp8266_bind_rx_task(&s_dev), GW_ERR_BUSY);
    s_current_task = (TaskHandle_t)(uintptr_t)1u;
    s_scheduler = taskSCHEDULER_SUSPENDED;
    expect_int("suspended scheduler cannot bind", gw_esp8266_bind_rx_task(&s_dev), GW_ERR_NOT_READY);
    expect_int("suspended scheduler keeps polling fallback", gw_esp8266_poll(&s_dev, 8u), GW_ERR_TIMEOUT);
    expect_int("no RTOS blocking while suspended", s_wait_calls, 0);
    s_scheduler = taskSCHEDULER_RUNNING;
    expect_int("reinit device", gw_esp8266_init(&s_dev, &s_uart), GW_OK);
    expect_int("unbound fallback", gw_esp8266_poll(&s_dev, 8u), GW_ERR_TIMEOUT);
    expect_int("init drops task binding", s_wait_calls, 0);
    expect_int("rebind after reinit", gw_esp8266_bind_rx_task(&s_dev), GW_OK);
}

static void error_then_ok(unsigned call)
{
    if (call == 1u) {
        HAL_UART_ErrorCallback(&s_uart);
    } else {
        delayed_ok(call);
    }
}
static void test_uart_error_wakeup_does_not_fabricate_response(void)
{
    begin_wait_test();
    s_on_wait = error_then_ok;
    expect_int("UART error wake then real response", gw_esp8266_query_at_version(&s_dev), GW_OK);
    expect_int("error followed by separate wait", s_wait_calls, 2);
}

static void delayed_interleaved_acks(unsigned call)
{
    uint8_t bytes[512];
    size_t length;
    if (call == 1u) {
        length = append_ack_urc(bytes, 0u);
        bytes[length++] = '>';
    } else {
        length = append_ack_urc(bytes, 1u);
        length += append_ack_urc(bytes + length, 2u);
        memcpy(bytes + length, "OK\r\n", 4u);
        length += 4u;
    }
    s_tick += 15u;
    feed(bytes, (uint32_t)length);
}
static void test_blocking_publish_keeps_binary_ack_observer(void)
{
    begin_wait_test();
    s_ack_messages = 0u;
    gw_mqtt_rx_init(&s_ack_parser, accept_urc_ack, NULL);
    gw_esp8266_set_rx_observer(&s_dev, observe_ack_urc, NULL);
    s_dev.mqtt_transport_mode = 1u;
    s_on_wait = delayed_interleaved_acks;
    expect_int("publish with delayed ACK URCs", gw_esp8266_mqtt_publish_binary(
        &s_dev, "gateway/F407_1/up", (const uint8_t *)"raw", 3u, 0u, 0u, 2000u), GW_OK);
    expect_int("three binary business ACKs preserved", s_ack_messages, 3);
    expect_int("two phases block", s_wait_calls, 2);
    expect_int("one wake per burst", s_notify_calls, 2);
}

static void delayed_connack_parts(unsigned call)
{
    static const uint8_t connack[] = {0x20u, 0x02u, 0x00u, 0x00u};
    s_tick += 3u;
    if (call == 1u) {
        feed((const uint8_t *)"4:", 2u);
    } else {
        feed(connack, sizeof(connack));
    }
}
static void test_tcp_ipd_header_and_binary_body_wait(void)
{
    static const script_entry_t script[] = {
        { "AT+MQTTCLEAN=0", REPLY_LITERAL("ERROR\r\n") },
        { "AT+MQTTUSERCFG", REPLY_LITERAL("ERROR\r\n") },
        { "AT+CIPMUX=0", REPLY_LITERAL("OK\r\n") },
        { "AT+CIPCLOSE", REPLY_LITERAL("OK\r\n") },
        { "AT+CIPSTART", REPLY_LITERAL("CONNECT\r\nOK\r\n") },
        { "AT+CIPSEND=", k_cipsend_prompt, sizeof(k_cipsend_prompt) },
        { "MQTT", REPLY_LITERAL("SEND OK\r\n+IPD,") }
    };
    begin_wait_test();
    script_begin(script, sizeof(script) / sizeof(script[0]));
    expect_int("bind TCP script", gw_esp8266_bind_rx_task(&s_dev), GW_OK);
    s_on_wait = delayed_connack_parts;
    expect_int("split IPD header and binary CONNACK", gw_esp8266_mqtt_connect(
        &s_dev, "gw-test", "192.168.1.100", 1883u, 60u), GW_OK);
    expect_int("TCP mode retained", s_dev.mqtt_transport_mode, 2);
    expect_int("header and body each block", s_wait_calls, 2);
    expect_int("binary zero bytes preserved", s_dev.last_connack_rc, 0);
}

int main(void)
{
    if (parser_regression_main() != 0) return 1;
    test_delayed_response_blocks_and_coalesces();
    test_no_lost_wakeup_before_take();
    test_already_buffered_response_does_not_wait();
    test_noise_timeout_and_tick_wrap();
    test_silent_timeout_and_stale_notification();
    test_binding_context_and_init();
    test_uart_error_wakeup_does_not_fabricate_response();
    test_blocking_publish_keeps_binary_ack_observer();
    test_tcp_ipd_header_and_binary_body_wait();
    if (s_failures != 0u) {
        fprintf(stderr, "ESP RX wait: %lu failures\n", (unsigned long)s_failures);
        return 1;
    }
    puts("ESP RX notification wait: 9 scenarios PASS (host scheduler stub, not MCU timing)");
    return 0;
}
