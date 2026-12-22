/**
 ******************************************************************************
 * @file    gw_gateway_app.h
 * @brief   网关任务与业务组织接口
 * @details 声明类型、参数及调用接口。建立任务和消息对象，协调采集、遥测、录音、存储、联网及运行监督。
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
#ifndef GW_GATEWAY_APP_H
#define GW_GATEWAY_APP_H

/* CubeMX 启动代码进入网关应用的入口。
 * 创建采集、处理、存储、MQTT、监控及监督任务。
 */

#include "stm32f4xx_hal.h"

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 启动网关任务，正常运行时不返回。
 * @param board_i2c I2C1 PB8/PB9，接 ADXL345；OLED 使用 PD6/PD7 软件 I2C。
 * @param console_uart USART1 PB6/PB7 调试串口。
 * @param esp_uart USART2 PA2/PA3 ESP8266 AT 串口。
 * @param audio_i2s I2S2：PB12=WS、PB10=BCLK、PB15=SD。
 * @note 只从 FreeRTOS 任务调用，不在 main 初始化路径或 ISR 中调用。
 */
void gw_gateway_app_run(I2C_HandleTypeDef *board_i2c,
                        UART_HandleTypeDef *console_uart,
                        UART_HandleTypeDef *esp_uart,
                        I2S_HandleTypeDef *audio_i2s);

/** Fault/Assert 上下文使用的 USART1 有限轮询输出，不依赖 HAL 超时或调度器。 */
void gw_gateway_emergency_write(const char *text);
/** FreeRTOS configASSERT 的项目级故障出口。 */
void gw_freertos_assert_failed(const char *file, uint32_t line);

/**
 * 在任务上下文排队一条 CAN/CAN-FD 载荷，供 V3 0x800F 上传。
 * 当前 CubeMX 工程尚未接入 CAN 外设和收发器，本接口不代表已有板级采集能力。
 */
int32_t gw_gateway_can_submit(uint32_t timestamp_ms, uint32_t can_id,
                              uint8_t flags, const uint8_t *data,
                              uint8_t data_length);

/* 当前由网关创建成功的应用任务数；正常启动时为 8。 */
extern volatile uint32_t g_gateway_rtos_task_count;
/** 静态任务或通信对象创建失败次数。非零时不启动业务任务。 */
extern volatile uint32_t g_gateway_rtos_create_failures;
/** Supervisor 检出的超时任务位图，0 表示所有关键任务均有进展。 */
extern volatile uint32_t g_gateway_rtos_stale_mask;
/** 系统事件组镜像：bit0 启动，bit1 传感器，bit2 音频，bit3 Wi-Fi，bit4 MQTT，bit5 Flash，bit7 SRAM。 */
extern volatile uint32_t g_gateway_system_event_bits;
/** 日志队列满时被丢弃的日志条数。 */
extern volatile uint32_t g_gateway_log_drop_count;
/** ADXL 原始样本队列满时丢弃的样本数。 */
extern volatile uint32_t g_gateway_sensor_queue_drop_count;
/** 八个应用任务的历史最小剩余栈，单位为 StackType_t words。 */
extern volatile uint32_t g_gateway_task_stack_min_words[8];
/** 运行期间日志队列达到过的最大消息数。 */
extern volatile uint32_t g_gateway_log_queue_peak;
/* 本次启动期间 PC13 输出的低有效 ESP8266 复位脉冲次数。 */
extern volatile uint32_t g_gateway_esp_hw_reset_count;
/** 运行期间 ADXL 原始样本队列达到过的最大消息数。 */
extern volatile uint32_t g_gateway_sensor_queue_peak;

/** 启动早期对 INMP441 SD/PB15 的无上下拉输入读数，运行日志会带出这些值。 */
extern volatile uint32_t g_gateway_inmp441_sd_gpio_np;
/** 启动早期对 INMP441 SD/PB15 的内部上拉输入读数。 */
extern volatile uint32_t g_gateway_inmp441_sd_gpio_pu;
/** 启动早期对 INMP441 SD/PB15 的内部下拉输入读数。 */
extern volatile uint32_t g_gateway_inmp441_sd_gpio_pd;

#ifdef __cplusplus
}
#endif

#endif

