/**
 ******************************************************************************
 * @file    gw_dht11.c
 * @brief   DHT11 单总线采集
 * @details 按 GPIO 脉宽解码温湿度，使用 DWT 定时并对电平等待设置超时。
 *          使用约束与原有说明：
 *          DHT11 单总线 GPIO 时序实现。
 *          用 Cortex-M DWT 计数器测量 us 级脉宽，不占用硬件定时器。
 *          所有电平等待均有超时；读取仅限任务上下文，不可在 ISR 中调用。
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
#include "gw_dht11.h"



#define DHT11_START_LOW_MS 18u
#define DHT11_RESPONSE_TIMEOUT_US 120u
#define DHT11_BIT_TIMEOUT_US 160u
#define DHT11_ONE_THRESHOLD_US 40u

static uint8_t s_dwt_ready;

/**
 * @brief DHT11 微秒级短延时。
 *
 * 该函数只用于 DHT11 协议中几十微秒级窗口；毫秒级起始脉冲使用 HAL_Delay，
 * 让 FreeRTOS tick 和更高优先级中断仍有机会运行。
 */
static void dht11_delay_us(uint32_t us)
{
    uint32_t start = DWT->CYCCNT;
    uint32_t ticks = us * (HAL_RCC_GetHCLKFreq() / 1000000u);

    while ((uint32_t)(DWT->CYCCNT - start) < ticks) {
        __NOP();
    }
}

/* 打开 Cortex-M DWT 周期计数，供微秒级脉宽测量。 */
static void dht11_enable_dwt(void)
{
    if (s_dwt_ready != 0u) {
        return;
    }

    /* 打开 trace 单元后 DWT->CYCCNT 才会计数；重复初始化会直接返回。 */
    CoreDebug->DEMCR |= CoreDebug_DEMCR_TRCENA_Msk;
    DWT->CYCCNT = 0u;
    DWT->CTRL |= DWT_CTRL_CYCCNTENA_Msk;
    s_dwt_ready = 1u;
}

/** @brief 将 DATA 线切换为开漏输出，用于主机拉低起始脉冲。 */
static void dht11_pin_output(gw_dht11_t *dev)
{
    GPIO_InitTypeDef gpio = {0};

    gpio.Pin = dev->pin;
    gpio.Mode = GPIO_MODE_OUTPUT_OD;
    gpio.Pull = GPIO_PULLUP;
    gpio.Speed = GPIO_SPEED_FREQ_LOW;
    HAL_GPIO_Init(dev->port, &gpio);
}

/** @brief 将 DATA 线恢复为上拉输入，由 DHT11 驱动响应和数据位。 */
static void dht11_pin_input(gw_dht11_t *dev)
{
    GPIO_InitTypeDef gpio = {0};

    gpio.Pin = dev->pin;
    gpio.Mode = GPIO_MODE_INPUT;
    gpio.Pull = GPIO_PULLUP;
    gpio.Speed = GPIO_SPEED_FREQ_LOW;
    HAL_GPIO_Init(dev->port, &gpio);
}

/**
 * @brief 等待 GPIO 进入指定电平，并带微秒级超时。
 *
 * DHT11 的每个边沿等待都必须可退出；否则传感器断开或总线被拉死时会阻塞
 * FreeRTOS 采集任务。
 */
static gw_status_t dht11_wait_level(gw_dht11_t *dev, GPIO_PinState level, uint32_t timeout_us)
{
    uint32_t start = DWT->CYCCNT;
    uint32_t ticks = timeout_us * (HAL_RCC_GetHCLKFreq() / 1000000u);

    while (HAL_GPIO_ReadPin(dev->port, dev->pin) != level) {
        if ((uint32_t)(DWT->CYCCNT - start) >= ticks) {
            return GW_ERR_TIMEOUT;
        }
    }

    return GW_OK;
}

/**
 * @brief 测量一个 DHT11 数据位的高电平宽度。
 *
 * DHT11 通过高电平持续时间区分 0/1：短高电平表示 0，长高电平表示 1。
 * 0/1 判决阈值集中定义，避免各读取路径出现不同判定。
 */
static gw_status_t dht11_measure_high_us(gw_dht11_t *dev, uint32_t *high_us)
{
    uint32_t start;
    uint32_t elapsed_ticks;
    uint32_t ticks_per_us = HAL_RCC_GetHCLKFreq() / 1000000u;
    uint32_t timeout_ticks = DHT11_BIT_TIMEOUT_US * ticks_per_us;

    if (dht11_wait_level(dev, GPIO_PIN_SET, DHT11_BIT_TIMEOUT_US) != GW_OK) {
        return GW_ERR_TIMEOUT;
    }

    start = DWT->CYCCNT;
    while (HAL_GPIO_ReadPin(dev->port, dev->pin) == GPIO_PIN_SET) {
        if ((uint32_t)(DWT->CYCCNT - start) >= timeout_ticks) {
            return GW_ERR_TIMEOUT;
        }
    }

    elapsed_ticks = (uint32_t)(DWT->CYCCNT - start);
    *high_us = elapsed_ticks / ticks_per_us;
    return GW_OK;
}

/* 绑定单线引脚和时钟参数，准备 DHT11 采样。 */
gw_status_t gw_dht11_init(gw_dht11_t *dev, GPIO_TypeDef *port, uint16_t pin)
{
    if ((dev == 0) || (port == 0) || (pin == 0u)) {
        return GW_ERR_INVALID_ARG;
    }

    /* 驱动不负责打开 GPIO 时钟；时钟和初始引脚模式由 CubeMX 生成代码维护。 */
    dev->port = port;
    dev->pin = pin;
    dev->timing_enter = 0;
    dev->timing_exit = 0;
    dev->timing_context = 0;
    dht11_enable_dwt();
    dht11_pin_input(dev);
    return GW_OK;
}

/* 设置 DHT11 测量期间进入和退出时序保护的钩子。 */
gw_status_t gw_dht11_set_timing_hooks(gw_dht11_t *dev,
                                      gw_dht11_timing_hook_t enter,
                                      gw_dht11_timing_hook_t exit,
                                      void *context)
{
    if ((dev == 0) || ((enter != 0) && (exit == 0))) {
        return GW_ERR_INVALID_ARG;
    }

    dev->timing_enter = enter;
    dev->timing_exit = exit;
    dev->timing_context = context;
    return GW_OK;
}

/* 发起单线读数，按脉宽解码数据并校验校验和。 */
gw_status_t gw_dht11_read(gw_dht11_t *dev, gw_dht11_sample_t *sample, uint32_t now_ms)
{
    uint8_t bytes[5] = {0};
    gw_status_t status = GW_OK;
    uint8_t timing_window_entered = 0u;

    if ((dev == 0) || (sample == 0) || (dev->port == 0) || (dev->pin == 0u)) {
        return GW_ERR_INVALID_ARG;
    }

    dht11_enable_dwt();

    /*
     * DHT11 一次事务流程：
     * 1. 主机将 DATA 拉低至少 18 ms，通知传感器开始转换/发送。
     * 2. 主机释放总线并切回输入。
     * 3. 传感器输出 low-high-low 响应前导，随后发送 40 个数据位。
     */
    dht11_pin_output(dev);
    HAL_GPIO_WritePin(dev->port, dev->pin, GPIO_PIN_RESET);
    HAL_Delay(DHT11_START_LOW_MS);

    /*
     * 18 ms 起始低脉冲允许正常任务调度；只在释放总线到接收完 40 bit 的约
     * 4 ms 窗口调用平台钩子，兼顾 DHT11 时序与 I2S DMA 连续采集。
     */
    if (dev->timing_enter != 0) {
        dev->timing_enter(dev->timing_context);
        timing_window_entered = 1u;
    }
    HAL_GPIO_WritePin(dev->port, dev->pin, GPIO_PIN_SET);
    dht11_delay_us(30u);
    dht11_pin_input(dev);

    if (dht11_wait_level(dev, GPIO_PIN_RESET, DHT11_RESPONSE_TIMEOUT_US) != GW_OK) {
        status = GW_ERR_TIMEOUT;
        goto read_done;
    }
    if (dht11_wait_level(dev, GPIO_PIN_SET, DHT11_RESPONSE_TIMEOUT_US) != GW_OK) {
        status = GW_ERR_TIMEOUT;
        goto read_done;
    }
    if (dht11_wait_level(dev, GPIO_PIN_RESET, DHT11_RESPONSE_TIMEOUT_US) != GW_OK) {
        status = GW_ERR_TIMEOUT;
        goto read_done;
    }

    /* DHT11 共发送 5 字节：湿度整数、湿度小数、温度整数、温度小数、校验和。 */
    for (uint32_t bit = 0u; bit < 40u; ++bit) {
        uint32_t high_us = 0u;
        status = dht11_measure_high_us(dev, &high_us);
        if (status != GW_OK) {
            goto read_done;
        }
        bytes[bit / 8u] <<= 1u;
        if (high_us > DHT11_ONE_THRESHOLD_US) {
            bytes[bit / 8u] |= 1u;
        }
    }

    if ((uint8_t)(bytes[0] + bytes[1] + bytes[2] + bytes[3]) != bytes[4]) {
        status = GW_ERR_CRC;
        goto read_done;
    }

    /* 正品 DHT11 的小数字节通常为 0；本阶段统一输出整数温湿度。 */
    sample->humidity_percent = bytes[0];
    sample->temperature_c = bytes[2];
    sample->sampled_at_ms = now_ms;
    status = GW_OK;

read_done:
    if ((timing_window_entered != 0u) && (dev->timing_exit != 0)) {
        dev->timing_exit(dev->timing_context);
    }
    return status;
}

