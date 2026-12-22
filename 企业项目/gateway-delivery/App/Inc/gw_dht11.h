/**
 ******************************************************************************
 * @file    gw_dht11.h
 * @brief   DHT11 单总线采集接口
 * @details 声明类型、参数及调用接口。按 GPIO 脉宽解码温湿度，使用 DWT 定时并对电平等待设置超时。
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
#ifndef GW_DHT11_H
#define GW_DHT11_H

/* DHT11 单总线驱动；GPIO 时钟由调用方开启。
 * 数据脚初始为上拉输入，事务开始时切为开漏输出，发送起始脉冲后恢复输入。
 */

#include "gw_error.h"
#include "stm32f4xx_hal.h"

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief DHT11 微秒级数据窗口前后的平台钩子。
 *
 * 驱动层不直接依赖 FreeRTOS。应用层可通过该钩子短暂暂停任务调度，避免
 * 高优先级任务在约 4 ms 的 40 bit 接收窗口内打断单总线时序。
 */
typedef void (*gw_dht11_timing_hook_t)(void *context);

typedef struct
{
    /** DHT11 DATA 信号所在 HAL GPIO 端口。 */
    GPIO_TypeDef *port;
    /** DHT11 DATA 信号对应的 HAL GPIO pin mask。 */
    uint16_t pin;
    /** 进入微秒级数据接收窗口；可为空。 */
    gw_dht11_timing_hook_t timing_enter;
    /** 离开微秒级数据接收窗口；可为空。 */
    gw_dht11_timing_hook_t timing_exit;
    /** 原样传递给时序钩子的应用层上下文。 */
    void *timing_context;
} gw_dht11_t;

/**
 * @brief 解码后的 DHT11 样本。
 *
 * DHT11 输出整数温湿度；当前接口不暴露小数字节。
 */
typedef struct
{
    uint8_t humidity_percent;
    uint8_t temperature_c;
    uint32_t sampled_at_ms;
} gw_dht11_sample_t;

/**
 * @brief 绑定 DHT11 与 GPIO。
 * @param dev 调用方持有的驱动实例。
 * @param port HAL GPIO 端口。
 * @param pin HAL GPIO pin mask。
 * @return GW_OK 或 GW_ERR_INVALID_ARG。
 */
gw_status_t gw_dht11_init(gw_dht11_t *dev, GPIO_TypeDef *port, uint16_t pin);

/**
 * @brief 配置数据窗口钩子。
 * @param dev 已初始化实例。
 * @param enter 进入窗口回调，可空。
 * @param exit 离开窗口回调；enter 非空时必须提供。
 * @param context 回调上下文。
 * @return GW_OK 或 GW_ERR_INVALID_ARG。
 */
gw_status_t gw_dht11_set_timing_hooks(gw_dht11_t *dev,
                                      gw_dht11_timing_hook_t enter,
                                      gw_dht11_timing_hook_t exit,
                                      void *context);

/**
 * @brief 读取并校验 DHT11 帧；只在任务上下文调用。
 * @param dev 已初始化实例。
 * @param sample 调用方持有的输出缓冲。
 * @param now_ms 系统时间戳 ms，通常为 HAL_GetTick()。
 * @return GW_OK、GW_ERR_TIMEOUT 或 GW_ERR_CRC。
 * @note 微秒级接收窗口不适合 ISR 调用；遵守 DHT11 刷新周期。
 */
gw_status_t gw_dht11_read(gw_dht11_t *dev, gw_dht11_sample_t *sample, uint32_t now_ms);

#ifdef __cplusplus
}
#endif

#endif

