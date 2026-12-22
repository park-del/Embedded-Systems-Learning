/**
 ******************************************************************************
 * @file    gw_esp8266.h
 * @brief   ESP8266 AT 通信接口
 * @details 声明类型、参数及调用接口。管理 UART 接收环、AT 应答和 MQTT 收发；具体等待策略按编译配置选择。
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
#ifndef GW_ESP8266_H
#define GW_ESP8266_H

/* ESP8266 AT 与 MQTT 接口。
 * USART2 ISR 将字节写入接收环；阻塞式 AT 交互在任务上下文执行。
 * MQTT 使用 ESP-AT，失败时可回退到 TCP 自封装报文。
 */

#include "gw_error.h"
#include "gw_audio_upload_metrics.h"
#include "stm32f4xx_hal.h"

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * AT 命令等待期间的异步接收观察器。
 *
 * 返回非 0 表示该字节属于异步 URC，驱动不会再拿它匹配当前命令的 OK/ERROR。
 * 回调运行在调用 AT 接口的任务上下文，不在 UART ISR 中执行。
 */
typedef uint8_t (*gw_esp8266_rx_observer_t)(void *context, uint8_t byte);

/** OTA 二进制帧与 MQTT URC 共用接收环，512 B 无法容纳最大下行帧。 */
#define GW_ESP8266_RX_RING_BYTES 2048u

/**
 * AT-MQTT 初始化过程的步骤编号，对应 gw_esp8266_t.mqtt_at_step_fail。
 *
 * 串口日志 `MQTT connect ERR ... step=N` 中的 N 与下列 AT 命令阶段对应。
 */
#define GW_ESP8266_MQTT_STEP_NONE 0u
#define GW_ESP8266_MQTT_STEP_CLEAN 1u
#define GW_ESP8266_MQTT_STEP_USERCFG 2u
#define GW_ESP8266_MQTT_STEP_CONNCFG 3u
#define GW_ESP8266_MQTT_STEP_CONN 4u

typedef struct
{
    /** ESP8266 AT 通道使用的 HAL UART 句柄，本项目为 USART2 PA2/PA3。 */
    UART_HandleTypeDef *uart;
    /** 最近一次 AT 交互原始接收缓存，供 Keil Watch 或串口日志定位问题。 */
    char last_response[384];
    /** 最近一次 AT 交互收到的字节数。 */
    uint16_t last_response_len;
    /** MQTT 发送通道：0=未连接，1=ESP-AT MQTT 指令，2=TCP+CIPSEND 自封 MQTT。 */
    uint8_t mqtt_transport_mode;
    /**
     * MQTT over TCP 时最近一次 CONNACK 的返回码，0x00 表示 Broker 接受。
     * 0xFF 表示本轮没有收到 CONNACK（连 TCP 都没通或应答超时）。
     */
    uint8_t last_connack_rc;
    /**
     * AT-MQTT 初始化过程中的失败步骤编号（GW_ESP8266_MQTT_STEP_*）。
     * GW_ESP8266_MQTT_STEP_NONE 表示 AT-MQTT 路径没有失败；非 0 说明退回了 TCP 自封装，
     * 需要据此核对 AT 固件版本与命令参数。
     */
    uint8_t mqtt_at_step_fail;
    /** USART2 中断接收的单字节暂存。 */
    uint8_t rx_irq_byte;
    /** AT 异步接收环形缓冲，防止任务被抢占时 USART 数据寄存器溢出。 */
    uint8_t rx_ring[GW_ESP8266_RX_RING_BYTES];
    volatile uint16_t rx_head;
    volatile uint16_t rx_tail;
    volatile uint32_t rx_overflow_count;
    gw_esp8266_rx_observer_t rx_observer;
    void *rx_observer_context;
    gw_audio_at_trace_t *audio_trace; /* NetworkTask-owned, non-NULL only during audio RAW publish. */
} gw_esp8266_t;

/* 绑定 UART 和接收上下文，准备 ESP-AT 交互。 */
gw_status_t gw_esp8266_init(gw_esp8266_t *dev, UART_HandleTypeDef *uart);
/**
 * @brief 当前任务的 USART2 接收通知绑定。
 * @return GW_OK 成功；GW_ERR_NOT_READY 调度器未运行；GW_ERR_BUSY 已被其他任务绑定。
 * @note 仅 NetworkTask 调用；独占其任务通知。init 后须重新绑定，关闭开关返回 GW_ERR_UNSUPPORTED。
 */
gw_status_t gw_esp8266_bind_rx_task(gw_esp8266_t *dev);
/* 切换 STM32 UART 的接收和发送速率。 */
gw_status_t gw_esp8266_set_baudrate(gw_esp8266_t *dev, uint32_t baudrate);
/* 用 AT 应答判断当前 UART 速率下模块是否可通信。 */
gw_status_t gw_esp8266_probe_at(gw_esp8266_t *dev, uint32_t timeout_ms);
/** 软件复位 AT 固件并等待模块重新响应；不改变当前 UART 波特率。 */
gw_status_t gw_esp8266_reset(gw_esp8266_t *dev, uint32_t timeout_ms);
/* 通过 AT 请求加入指定 Wi-Fi，返回入网结果。 */
gw_status_t gw_esp8266_connect_wifi(gw_esp8266_t *dev,
                                    const char *ssid,
                                    const char *password,
                                    uint32_t timeout_ms);
/* 建立 MQTT 会话，按配置选择 ESP-AT 模式或 TCP 路径。 */
gw_status_t gw_esp8266_mqtt_connect(gw_esp8266_t *dev,
                                    const char *client_id,
                                    const char *host,
                                    uint16_t port,
                                    uint16_t keepalive_sec);
/* 按指定 Topic 和 QoS 发送文本载荷。 */
gw_status_t gw_esp8266_mqtt_publish(gw_esp8266_t *dev,
                                    const char *topic,
                                    const char *payload,
                                    uint8_t qos,
                                    uint8_t retain,
                                    uint32_t timeout_ms);

/**
 * @brief 发布长度明确的二进制 MQTT 载荷。
 * @param payload,payload_length 内容可含 0x00/0x0D/0x0A；长度为 0 时指针可空。
 * @note AT 模式使用 AT+MQTTPUBRAW；TCP fallback 按长度组装。
 *       组装缓冲不足时返回 GW_ERR_OVERFLOW。
 */
gw_status_t gw_esp8266_mqtt_publish_binary(gw_esp8266_t *dev,
                                           const char *topic,
                                           const uint8_t *payload,
                                           uint32_t payload_length,
                                           uint8_t qos,
                                           uint8_t retain,
                                           uint32_t timeout_ms);

/* 为当前 MQTT 会话订阅下行 Topic。 */
gw_status_t gw_esp8266_mqtt_subscribe(gw_esp8266_t *dev, const char *topic, uint8_t qos);
/* 在任务上下文抽取接收字节并交给观察回调。 */
gw_status_t gw_esp8266_poll(gw_esp8266_t *dev, uint32_t timeout_ms);

/**
 * @brief 查询 AT+GMR，原始应答保留在 dev->last_response。
 * @return GW_OK 表示收到 OK；失败时仍保留原始应答。
 */
gw_status_t gw_esp8266_query_at_version(gw_esp8266_t *dev);

/**
 * @brief 从接收环取出原始字节，供 gw_mqtt_rx 按长度解析。
 * @return 实际读取字节数；空缓冲返回 0。
 * @note gw_esp8266_poll 只适合文本应答，遇 0x00 会截断。
 */
uint32_t gw_esp8266_rx_read(gw_esp8266_t *dev, uint8_t *buffer, uint32_t capacity);

/**
 * @brief 注册 AT 等待期间的异步 URC 字节观察器；observer=NULL 表示关闭。
 */
void gw_esp8266_set_rx_observer(gw_esp8266_t *dev,
                                gw_esp8266_rx_observer_t observer,
                                void *context);

#ifdef __cplusplus
}
#endif

#endif
