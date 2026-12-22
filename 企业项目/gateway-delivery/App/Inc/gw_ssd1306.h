/**
 ******************************************************************************
 * @file    gw_ssd1306.h
 * @brief   SSD1306 显示驱动接口
 * @details 声明类型、参数及调用接口。维护单色显存与文字绘制，提供 I2C 传输和当前版本支持的刷新接口。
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
#ifndef GW_SSD1306_H
#define GW_SSD1306_H

/* SSD1306 128x64 OLED 驱动，在 RAM 中维护 framebuffer，按 page 刷新。
 * 支持 HAL 硬件 I2C 和 GPIO 软件 I2C；板上软件 I2C 引脚为 PD6/PD7。
 * 限制: 软件 I2C 未提供多设备共线互斥。
 */

#include "gw_error.h"
#include "stm32f4xx_hal.h"

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define GW_SSD1306_WIDTH 128u
#define GW_SSD1306_HEIGHT 64u
#define GW_SSD1306_BUFFER_BYTES (GW_SSD1306_WIDTH * GW_SSD1306_HEIGHT / 8u)
#define GW_SSD1306_I2C_ADDR_7BIT 0x3Cu

#define GW_SSD1306_TEXT_ROWS 8u
#define GW_SSD1306_TEXT_CHARS 21u

/* UiMonitor 独占；初始化为全 0，OLED 重新初始化后也须清零。 */
typedef struct {
    char rows[GW_SSD1306_TEXT_ROWS][GW_SSD1306_TEXT_CHARS + 1u];
    uint32_t full_refresh_ms;
    uint8_t valid_pages;
} gw_ssd1306_text_cache_t;

typedef struct
{
    /** CubeMX 初始化后的 HAL I2C 句柄。 */
    I2C_HandleTypeDef *i2c;
    /** 软件 I2C SCL 所在 GPIO 端口；为 NULL 时使用硬件 I2C 后端。 */
    GPIO_TypeDef *scl_port;
    /** 软件 I2C SDA 所在 GPIO 端口；为 NULL 时使用硬件 I2C 后端。 */
    GPIO_TypeDef *sda_port;
    /** 软件 I2C SCL pin mask。 */
    uint16_t scl_pin;
    /** 软件 I2C SDA pin mask。 */
    uint16_t sda_pin;
    /** SSD1306 7 位 I2C 地址，常见模块为 0x3C 或 0x3D。 */
    uint8_t address_7bit;
    /** 0 表示 HAL 硬件 I2C，1 表示 GPIO 软件 I2C。 */
    uint8_t use_software_i2c;
    /** 1 表示软件 I2C 写入时兼容厂家例程，不因 ACK 缺失中止传输。 */
    uint8_t ignore_ack;
    /** 1 bit framebuffer，按 8 个 page、每页 128 字节组织。 */
    uint8_t buffer[GW_SSD1306_BUFFER_BYTES];
} gw_ssd1306_t;

/**
 * @brief 初始化 OLED 控制器并清空显示。
 */
gw_status_t gw_ssd1306_init(gw_ssd1306_t *dev, I2C_HandleTypeDef *i2c, uint8_t address_7bit);

/**
 * @brief 使用 GPIO 软件 I2C 初始化 OLED。
 *
 * 适用于 OLED 已经接到非硬件 I2C 复用脚的场景。调用前需由 CubeMX 或板级初始化
 * 将 SCL/SDA 配置为开漏输出并上拉，空闲电平为高。
 */
gw_status_t gw_ssd1306_init_software_i2c(gw_ssd1306_t *dev,
                                         GPIO_TypeDef *scl_port,
                                         uint16_t scl_pin,
                                         GPIO_TypeDef *sda_port,
                                         uint16_t sda_pin,
                                         uint8_t address_7bit);

/* SSD1315 厂家 4 针 OLED 初始化序列：软件 I2C，设备地址 0x78。
 * WaitAck() 只产生第 9 个时钟，不读取 SDA ACK；本接口沿用此兼容行为。
 */
gw_status_t gw_ssd1306_init_vendor_software_i2c(gw_ssd1306_t *dev,
                                                GPIO_TypeDef *scl_port,
                                                uint16_t scl_pin,
                                                GPIO_TypeDef *sda_port,
                                                uint16_t sda_pin,
                                                uint8_t address_7bit);

/**
 * @brief 获取软件 I2C 最近一次初始化/刷新期间累计的 ACK 失败次数。
 *
 * 每次软件 I2C 初始化清零；记录初始化和刷新期间的 ACK 失败。
 */
uint32_t gw_ssd1306_get_sw_ack_fail_count(void);

/** @brief 清空本地 framebuffer；需要调用 flush 后才会更新面板。 */
gw_status_t gw_ssd1306_clear(gw_ssd1306_t *dev);

/** @brief 通过 I2C 将完整 framebuffer 写入 OLED。 */
gw_status_t gw_ssd1306_flush(gw_ssd1306_t *dev);

/** @brief page_mask 的 bit0..bit7 指定要刷新的页；0 不访问总线。 */
gw_status_t gw_ssd1306_flush_pages(gw_ssd1306_t *dev, uint8_t page_mask);

/**
 * @brief 八行文本的变化页刷新。
 * @param rows 每行最多 21 个 ASCII 字符，22 B 内须有结尾 0；指针不保存。
 * @param now_ms HAL tick；full_refresh_ms 为完整刷新间隔，单位 ms，0 表示每次完整刷新。
 * @note 仅同一显示所有者调用；失败使缓存失效，下次重写全部页。不申请堆。
 */
gw_status_t gw_ssd1306_present_text(gw_ssd1306_t *dev, gw_ssd1306_text_cache_t *cache,
    const char rows[GW_SSD1306_TEXT_ROWS][GW_SSD1306_TEXT_CHARS + 1u],
    uint32_t now_ms, uint32_t full_refresh_ms);

/**
 * @brief 在本地 framebuffer 中设置或清除一个像素。
 * @return 当 x/y 超出 128x64 面板范围时返回 GW_ERR_OVERFLOW。
 */
gw_status_t gw_ssd1306_draw_pixel(gw_ssd1306_t *dev, uint8_t x, uint8_t y, uint8_t on);

/**
 * @brief 使用内置 5x7 字体绘制 ASCII 文本。
 *
 * 未支持字符按空格显示。文本只写入本地 framebuffer；需要调用 gw_ssd1306_flush()
 * 后才会显示到屏幕。
 */
gw_status_t gw_ssd1306_draw_text(gw_ssd1306_t *dev, uint8_t x, uint8_t y, const char *text);

#ifdef __cplusplus
}
#endif

#endif

