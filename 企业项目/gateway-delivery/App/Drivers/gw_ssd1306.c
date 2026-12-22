/**
 ******************************************************************************
 * @file    gw_ssd1306.c
 * @brief   SSD1306 显示驱动
 * @details 维护单色显存与文字绘制，提供 I2C 传输和当前版本支持的刷新接口。
 *          使用约束与原有说明：
 *          SSD1306 命令、显存缓存和文本绘制实现。
 *          128x64、1 bit framebuffer 由调用方绘图，刷屏时发往 OLED。
 *          I2C 数据按 16 B 分片；绘图前校验坐标边界。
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
#include "gw_ssd1306.h"

#include <string.h>



#define SSD1306_CMD_CONTROL 0x00u
#define SSD1306_DATA_CONTROL 0x40u
#define SSD1306_I2C_TIMEOUT_MS 100u
#define SSD1306_SW_I2C_DELAY_US 4u

#if GW_OLED_MEASURE
volatile uint32_t g_gateway_oled_pages_sent;
#endif

/*
 * 软件 I2C ACK 失败计数只在任务上下文读写，ISR 不修改。
 * 将其保留为 volatile，方便 Keil Watch 在线观察总线是否收到 OLED 应答。
 */
static volatile uint32_t s_sw_i2c_ack_fail_count;

typedef struct
{
    char ch;
    uint8_t col[5];
} font5x7_t;

/*
 * 诊断页面使用的精简 5x7 字库。未收录字符返回空白字形，避免越界读取字库。
 */
static const font5x7_t s_font[] = {
    {' ', {0x00, 0x00, 0x00, 0x00, 0x00}},
    {'%', {0x62, 0x64, 0x08, 0x13, 0x23}},
    {'-', {0x08, 0x08, 0x08, 0x08, 0x08}},
    {'_', {0x40, 0x40, 0x40, 0x40, 0x40}},
    {'.', {0x00, 0x60, 0x60, 0x00, 0x00}},
    {':', {0x00, 0x36, 0x36, 0x00, 0x00}},
    {'0', {0x3E, 0x51, 0x49, 0x45, 0x3E}},
    {'1', {0x00, 0x42, 0x7F, 0x40, 0x00}},
    {'2', {0x42, 0x61, 0x51, 0x49, 0x46}},
    {'3', {0x21, 0x41, 0x45, 0x4B, 0x31}},
    {'4', {0x18, 0x14, 0x12, 0x7F, 0x10}},
    {'5', {0x27, 0x45, 0x45, 0x45, 0x39}},
    {'6', {0x3C, 0x4A, 0x49, 0x49, 0x30}},
    {'7', {0x01, 0x71, 0x09, 0x05, 0x03}},
    {'8', {0x36, 0x49, 0x49, 0x49, 0x36}},
    {'9', {0x06, 0x49, 0x49, 0x29, 0x1E}},
    {'A', {0x7E, 0x11, 0x11, 0x11, 0x7E}},
    {'B', {0x7F, 0x49, 0x49, 0x49, 0x36}},
    {'C', {0x3E, 0x41, 0x41, 0x41, 0x22}},
    {'D', {0x7F, 0x41, 0x41, 0x22, 0x1C}},
    {'E', {0x7F, 0x49, 0x49, 0x49, 0x41}},
    {'F', {0x7F, 0x09, 0x09, 0x09, 0x01}},
    {'G', {0x3E, 0x41, 0x49, 0x49, 0x7A}},
    {'H', {0x7F, 0x08, 0x08, 0x08, 0x7F}},
    {'I', {0x00, 0x41, 0x7F, 0x41, 0x00}},
    {'J', {0x20, 0x40, 0x41, 0x3F, 0x01}},
    {'K', {0x7F, 0x08, 0x14, 0x22, 0x41}},
    {'L', {0x7F, 0x40, 0x40, 0x40, 0x40}},
    {'M', {0x7F, 0x02, 0x0C, 0x02, 0x7F}},
    {'N', {0x7F, 0x02, 0x04, 0x08, 0x7F}},
    {'O', {0x3E, 0x41, 0x41, 0x41, 0x3E}},
    {'P', {0x7F, 0x09, 0x09, 0x09, 0x06}},
    {'Q', {0x3E, 0x41, 0x51, 0x21, 0x5E}},
    {'R', {0x7F, 0x09, 0x19, 0x29, 0x46}},
    {'S', {0x46, 0x49, 0x49, 0x49, 0x31}},
    {'T', {0x01, 0x01, 0x7F, 0x01, 0x01}},
    {'U', {0x3F, 0x40, 0x40, 0x40, 0x3F}},
    {'V', {0x1F, 0x20, 0x40, 0x20, 0x1F}},
    {'W', {0x3F, 0x40, 0x38, 0x40, 0x3F}},
    {'X', {0x63, 0x14, 0x08, 0x14, 0x63}},
    {'Y', {0x07, 0x08, 0x70, 0x08, 0x07}},
    {'Z', {0x61, 0x51, 0x49, 0x45, 0x43}},
};

/* 通过当前传输回调发送 OLED 命令。 */
static gw_status_t ssd1306_write_command(gw_ssd1306_t *dev, uint8_t command)
{
    uint8_t data[2] = {SSD1306_CMD_CONTROL, command};

    if (dev == 0) {
        return GW_ERR_INVALID_ARG;
    }

    if (dev->use_software_i2c != 0u) {
        extern gw_status_t gw_ssd1306_sw_i2c_write(gw_ssd1306_t *dev, const uint8_t *data, uint16_t length);
        return gw_ssd1306_sw_i2c_write(dev, data, sizeof(data));
    }

    if (dev->i2c == 0) {
        return GW_ERR_INVALID_ARG;
    }

    /* SSD1306 的 I2C 地址在 HAL 中需要左移 1 位形成 8 位地址字段。 */
    if (HAL_I2C_Master_Transmit(dev->i2c, (uint16_t)(dev->address_7bit << 1u), data, sizeof(data), SSD1306_I2C_TIMEOUT_MS) != HAL_OK) {
        return GW_ERR_IO;
    }

    return GW_OK;
}

/* 通过当前传输回调发送 OLED 显存数据。 */
static gw_status_t ssd1306_write_data(gw_ssd1306_t *dev, const uint8_t *data, uint16_t length)
{
    uint8_t packet[17];
    uint16_t offset = 0u;

    if ((dev == 0) || ((data == 0) && (length != 0u))) {
        return GW_ERR_INVALID_ARG;
    }

    if (dev->use_software_i2c != 0u) {
        extern gw_status_t gw_ssd1306_sw_i2c_write(gw_ssd1306_t *dev, const uint8_t *data, uint16_t length);

        packet[0] = SSD1306_DATA_CONTROL;
        while (offset < length) {
            uint16_t chunk = (uint16_t)(length - offset);
            if (chunk > 16u) {
                chunk = 16u;
            }
            memcpy(&packet[1], &data[offset], chunk);
            if (gw_ssd1306_sw_i2c_write(dev, packet, (uint16_t)(chunk + 1u)) != GW_OK) {
                return GW_ERR_IO;
            }
            offset = (uint16_t)(offset + chunk);
        }
        return GW_OK;
    }

    if (dev->i2c == 0) {
        return GW_ERR_INVALID_ARG;
    }

    packet[0] = SSD1306_DATA_CONTROL;
    while (offset < length) {
        uint16_t chunk = (uint16_t)(length - offset);
        if (chunk > 16u) {
            chunk = 16u;
        }

        /* packet[0] 为数据控制字节，单包最多携带 16 B 显存数据。 */
        memcpy(&packet[1], &data[offset], chunk);
        if (HAL_I2C_Master_Transmit(dev->i2c, (uint16_t)(dev->address_7bit << 1u), packet, (uint16_t)(chunk + 1u), SSD1306_I2C_TIMEOUT_MS) != HAL_OK) {
            return GW_ERR_IO;
        }
        offset = (uint16_t)(offset + chunk);
    }

    return GW_OK;
}

/* 查找文本绘制使用的字形。 */
static const uint8_t *ssd1306_font_for(char ch)
{
    for (uint32_t i = 0u; i < (sizeof(s_font) / sizeof(s_font[0])); ++i) {
        if (s_font[i].ch == ch) {
            return s_font[i].col;
        }
    }

    /* 未收录字符映射为空格，不访问字体表范围外的字形。 */
    return s_font[0].col;
}

/* 初始化 SSD1306 驱动与传输回调。 */
gw_status_t gw_ssd1306_init(gw_ssd1306_t *dev, I2C_HandleTypeDef *i2c, uint8_t address_7bit)
{
    /* 标准 128x64 SSD1306 初始化序列：水平寻址、段重映射、内部 charge pump 上电。 */
    static const uint8_t init_commands[] = {
        0xAE, 0x20, 0x00, 0xB0, 0xC8, 0x00, 0x10, 0x40,
        0x81, 0x7F, 0xA1, 0xA6, 0xA8, 0x3F, 0xA4, 0xD3,
        0x00, 0xD5, 0x80, 0xD9, 0xF1, 0xDA, 0x12, 0xDB,
        0x40, 0x8D, 0x14, 0xAF
    };

    if ((dev == 0) || (i2c == 0) || (address_7bit == 0u)) {
        return GW_ERR_INVALID_ARG;
    }

    dev->i2c = i2c;
    dev->scl_port = 0;
    dev->sda_port = 0;
    dev->scl_pin = 0u;
    dev->sda_pin = 0u;
    dev->use_software_i2c = 0u;
    dev->ignore_ack = 0u;
    dev->address_7bit = address_7bit;
    memset(dev->buffer, 0, sizeof(dev->buffer));

    for (uint32_t i = 0u; i < sizeof(init_commands); ++i) {
        gw_status_t status = ssd1306_write_command(dev, init_commands[i]);
        if (status != GW_OK) {
            return status;
        }
    }

    return gw_ssd1306_flush(dev);
}

/* 按微秒等待软件 I²C 时序。 */
static void ssd1306_sw_delay_us(uint32_t us)
{
    volatile uint32_t cycles;

    /*
     * 软件 I2C 不依赖 DWT->CYCCNT：调试或低功耗状态下计数可能停滞。
     * 有界空循环满足 100 kHz 以下总线时序，不会无限等待。
     */
    cycles = us * (SystemCoreClock / 1000000u / 5u);
    if (cycles < us) {
        cycles = us;
    }
    while (cycles-- > 0u) {
        __NOP();
    }
}

/* 按毫秒等待 OLED 初始化时序。 */
static void ssd1306_sw_delay_ms(uint32_t ms)
{
    while (ms-- > 0u) {
        ssd1306_sw_delay_us(1000u);
    }
}

/* 控制软件 I²C 的 SCL 引脚。 */
static void ssd1306_sw_scl(gw_ssd1306_t *dev, GPIO_PinState level)
{
    HAL_GPIO_WritePin(dev->scl_port, dev->scl_pin, level);
}

/* 控制软件 I²C 的 SDA 引脚。 */
static void ssd1306_sw_sda(gw_ssd1306_t *dev, GPIO_PinState level)
{
    HAL_GPIO_WritePin(dev->sda_port, dev->sda_pin, level);
}

/* 生成软件 I²C 起始条件。 */
static void ssd1306_sw_start(gw_ssd1306_t *dev)
{
    ssd1306_sw_sda(dev, GPIO_PIN_SET);
    ssd1306_sw_scl(dev, GPIO_PIN_SET);
    ssd1306_sw_delay_us(SSD1306_SW_I2C_DELAY_US);
    ssd1306_sw_sda(dev, GPIO_PIN_RESET);
    ssd1306_sw_delay_us(SSD1306_SW_I2C_DELAY_US);
    ssd1306_sw_scl(dev, GPIO_PIN_RESET);
}

/* 生成软件 I²C 停止条件。 */
static void ssd1306_sw_stop(gw_ssd1306_t *dev)
{
    ssd1306_sw_sda(dev, GPIO_PIN_RESET);
    ssd1306_sw_scl(dev, GPIO_PIN_SET);
    ssd1306_sw_delay_us(SSD1306_SW_I2C_DELAY_US);
    ssd1306_sw_sda(dev, GPIO_PIN_SET);
    ssd1306_sw_delay_us(SSD1306_SW_I2C_DELAY_US);
}

/* 按 I²C 位序发送一个字节并采样 ACK。 */
static gw_status_t ssd1306_sw_write_byte(gw_ssd1306_t *dev, uint8_t byte)
{
    GPIO_PinState ack_level;

    for (uint8_t mask = 0x80u; mask != 0u; mask >>= 1u) {
        ssd1306_sw_sda(dev, ((byte & mask) != 0u) ? GPIO_PIN_SET : GPIO_PIN_RESET);
        ssd1306_sw_delay_us(SSD1306_SW_I2C_DELAY_US);
        ssd1306_sw_scl(dev, GPIO_PIN_SET);
        ssd1306_sw_delay_us(SSD1306_SW_I2C_DELAY_US);
        ssd1306_sw_scl(dev, GPIO_PIN_RESET);
    }

    /*
     * 当前 GPIO 初始化为开漏输出，上拉后写 1 等价于释放总线。SSD1306 应在第 9 个
     * 时钟把 SDA 拉低作为 ACK；若仍为高电平，说明地址或接线很可能不对。
     */
    ssd1306_sw_sda(dev, GPIO_PIN_SET);
    ssd1306_sw_delay_us(SSD1306_SW_I2C_DELAY_US);
    ssd1306_sw_scl(dev, GPIO_PIN_SET);
    ssd1306_sw_delay_us(SSD1306_SW_I2C_DELAY_US);
    ack_level = HAL_GPIO_ReadPin(dev->sda_port, dev->sda_pin);
    ssd1306_sw_scl(dev, GPIO_PIN_RESET);

    if (ack_level != GPIO_PIN_RESET) {
        ++s_sw_i2c_ack_fail_count;
        if (dev->ignore_ack != 0u) {
            return GW_OK;
        }
        return GW_ERR_IO;
    }

    return GW_OK;
}

/* 经软件 I²C 发送 OLED 控制字节和数据。 */
gw_status_t gw_ssd1306_sw_i2c_write(gw_ssd1306_t *dev, const uint8_t *data, uint16_t length)
{
    if ((dev == 0) || (dev->scl_port == 0) || (dev->sda_port == 0) || (data == 0)) {
        return GW_ERR_INVALID_ARG;
    }

    ssd1306_sw_start(dev);
    if (ssd1306_sw_write_byte(dev, (uint8_t)(dev->address_7bit << 1u)) != GW_OK) {
        ssd1306_sw_stop(dev);
        return GW_ERR_IO;
    }
    for (uint16_t i = 0u; i < length; ++i) {
        if (ssd1306_sw_write_byte(dev, data[i]) != GW_OK) {
            ssd1306_sw_stop(dev);
            return GW_ERR_IO;
        }
    }
    ssd1306_sw_stop(dev);

    return GW_OK;
}

/* 使用指定 GPIO 配置 OLED 的软件 I²C 路径。 */
gw_status_t gw_ssd1306_init_software_i2c(gw_ssd1306_t *dev,
                                         GPIO_TypeDef *scl_port,
                                         uint16_t scl_pin,
                                         GPIO_TypeDef *sda_port,
                                         uint16_t sda_pin,
                                         uint8_t address_7bit)
{
    static const uint8_t init_commands[] = {
        0xAE, 0x20, 0x00, 0xB0, 0xC8, 0x00, 0x10, 0x40,
        0x81, 0x7F, 0xA1, 0xA6, 0xA8, 0x3F, 0xA4, 0xD3,
        0x00, 0xD5, 0x80, 0xD9, 0xF1, 0xDA, 0x12, 0xDB,
        0x40, 0x8D, 0x14, 0xAF
    };

    if ((dev == 0) || (scl_port == 0) || (sda_port == 0) || (address_7bit == 0u)) {
        return GW_ERR_INVALID_ARG;
    }

    dev->i2c = 0;
    dev->scl_port = scl_port;
    dev->scl_pin = scl_pin;
    dev->sda_port = sda_port;
    dev->sda_pin = sda_pin;
    dev->address_7bit = address_7bit;
    dev->use_software_i2c = 1u;
    dev->ignore_ack = 0u;
    memset(dev->buffer, 0, sizeof(dev->buffer));
    s_sw_i2c_ack_fail_count = 0u;

    ssd1306_sw_scl(dev, GPIO_PIN_SET);
    ssd1306_sw_sda(dev, GPIO_PIN_SET);
    ssd1306_sw_delay_ms(20u);

    for (uint32_t i = 0u; i < sizeof(init_commands); ++i) {
        gw_status_t status = ssd1306_write_command(dev, init_commands[i]);
        if (status != GW_OK) {
            return status;
        }
    }

    return gw_ssd1306_flush(dev);
}

/* 读取 OLED 软件 I²C 的未应答计数。 */
uint32_t gw_ssd1306_get_sw_ack_fail_count(void)
{
    return s_sw_i2c_ack_fail_count;
}

/* 绑定工程已有的 OLED 板级软件 I²C 接口。 */
gw_status_t gw_ssd1306_init_vendor_software_i2c(gw_ssd1306_t *dev,
                                                GPIO_TypeDef *scl_port,
                                                uint16_t scl_pin,
                                                GPIO_TypeDef *sda_port,
                                                uint16_t sda_pin,
                                                uint8_t address_7bit)
{
    static const uint8_t init_commands[] = {
        /*
         * 厂家 SSD1315 STM32F407ZG IIC 例程 OLED_Init() 初始化序列。
         * 该序列使用 Page Addressing Mode(0x20, 0x02) 和较高对比度 0xCF，
         * 与用户当前 0.96 寸 4 针 OLED 模块匹配度高于通用 SSD1306 序列。
         */
        0xAE, 0x00, 0x10, 0x40, 0x81, 0xCF, 0xA1, 0xC8,
        0xA6, 0xA8, 0x3F, 0xD3, 0x00, 0xD5, 0x80, 0xD9,
        0xF1, 0xDA, 0x12, 0xDB, 0x40, 0x20, 0x02, 0x8D,
        0x14, 0xA4, 0xA6
    };

    if ((dev == 0) || (scl_port == 0) || (sda_port == 0) || (address_7bit == 0u)) {
        return GW_ERR_INVALID_ARG;
    }

    dev->i2c = 0;
    dev->scl_port = scl_port;
    dev->scl_pin = scl_pin;
    dev->sda_port = sda_port;
    dev->sda_pin = sda_pin;
    dev->address_7bit = address_7bit;
    dev->use_software_i2c = 1u;
    /*
     * 厂家例程的 I2C_WaitAck() 只产生 ACK 时钟，并未读取 SDA 判断从机应答。
     * 为了最大程度复现厂家行为，本兼容初始化路径不因 ACK 缺失中止传输；
     * ACK 失败次数仍会累计，供串口日志和 Keil Watch 判断真实总线状态。
     */
    dev->ignore_ack = 1u;
    memset(dev->buffer, 0, sizeof(dev->buffer));
    s_sw_i2c_ack_fail_count = 0u;

    ssd1306_sw_scl(dev, GPIO_PIN_SET);
    ssd1306_sw_sda(dev, GPIO_PIN_SET);
    ssd1306_sw_delay_ms(200u);

    for (uint32_t i = 0u; i < sizeof(init_commands); ++i) {
        gw_status_t status = ssd1306_write_command(dev, init_commands[i]);
        if (status != GW_OK) {
            return status;
        }
    }

    (void)gw_ssd1306_clear(dev);
    if (gw_ssd1306_flush(dev) != GW_OK) {
        return GW_ERR_IO;
    }

    return ssd1306_write_command(dev, 0xAFu);
}

/* 清空 MCU 侧 OLED 显存缓冲。 */
gw_status_t gw_ssd1306_clear(gw_ssd1306_t *dev)
{
    if (dev == 0) {
        return GW_ERR_INVALID_ARG;
    }

    memset(dev->buffer, 0, sizeof(dev->buffer));
    return GW_OK;
}

/* 把整屏显存缓冲发送到 OLED。 */
gw_status_t gw_ssd1306_flush(gw_ssd1306_t *dev)
{
    return gw_ssd1306_flush_pages(dev, 0xFFu);
}

/* 仅发送调用者指定的显存页。 */
gw_status_t gw_ssd1306_flush_pages(gw_ssd1306_t *dev, uint8_t page_mask)
{
    if (dev == 0) {
        return GW_ERR_INVALID_ARG;
    }

    /*
     * SSD1306 显存按 8 个 page 组织，每个 page 覆盖 8 行像素。
     * 选中页先设置 page/列地址，再连续发送 128 B 页面数据。
     */
    for (uint8_t page = 0u; page < 8u; ++page) {
        gw_status_t status;
        if ((page_mask & (uint8_t)(1u << page)) == 0u) {
            continue;
        }
        status = ssd1306_write_command(dev, (uint8_t)(0xB0u + page));
        if (status != GW_OK) {
            return status;
        }
        status = ssd1306_write_command(dev, 0x00u);
        if (status != GW_OK) {
            return status;
        }
        status = ssd1306_write_command(dev, 0x10u);
        if (status != GW_OK) {
            return status;
        }
        status = ssd1306_write_data(dev, &dev->buffer[GW_SSD1306_WIDTH * page], GW_SSD1306_WIDTH);
        if (status != GW_OK) {
            return status;
        }
#if GW_OLED_MEASURE
        g_gateway_oled_pages_sent++;
#endif
    }

    return GW_OK;
}

/* 把文本行渲染到缓冲，按变化页或全刷请求更新 OLED。 */
gw_status_t gw_ssd1306_present_text(gw_ssd1306_t *dev, gw_ssd1306_text_cache_t *cache,
    const char rows[GW_SSD1306_TEXT_ROWS][GW_SSD1306_TEXT_CHARS + 1u],
    uint32_t now_ms, uint32_t full_refresh_ms)
{
    uint8_t changed = 0u;
    uint8_t full;
    gw_status_t status;

    if ((dev == NULL) || (cache == NULL) || (rows == NULL)) {
        return GW_ERR_INVALID_ARG;
    }
    /* 在改 framebuffer 前检查所有行，避免半张图被非法输入覆盖。 */
    for (uint8_t row = 0u; row < GW_SSD1306_TEXT_ROWS; ++row) {
        if (memchr(rows[row], 0, GW_SSD1306_TEXT_CHARS + 1u) == NULL) {
            return GW_ERR_INVALID_ARG;
        }
    }
    full = (uint8_t)((cache->valid_pages != 0xFFu) ||
        ((uint32_t)(now_ms - cache->full_refresh_ms) >= full_refresh_ms));
    for (uint8_t row = 0u; row < GW_SSD1306_TEXT_ROWS; ++row) {
        if ((full != 0u) || (strcmp(rows[row], cache->rows[row]) != 0)) {
            uint8_t bit = (uint8_t)(1u << row);
            /* 整行清零后重画，短字符串不会留下上一帧的尾部。 */
            memset(&dev->buffer[row * GW_SSD1306_WIDTH], 0, GW_SSD1306_WIDTH);
            status = gw_ssd1306_draw_text(dev, 0u, (uint8_t)(row * 8u), rows[row]);
            if (status != GW_OK) {
                cache->valid_pages = 0u;
                return status;
            }
            changed |= bit;
        }
    }
    if (changed == 0u) {
        return GW_OK;
    }
    status = gw_ssd1306_flush_pages(dev, changed);
    if (status != GW_OK) {
        cache->valid_pages = 0u;
        return status;
    }
    /* 传输全部成功后提交行缓存；失败不把未显示的文字记为已显示。 */
    memcpy(cache->rows, rows, sizeof(cache->rows));
    cache->valid_pages = 0xFFu;
    if (full != 0u) {
        cache->full_refresh_ms = now_ms;
    }
    return GW_OK;
}

/* 将逻辑坐标映射为显存页中的单个像素位。 */
gw_status_t gw_ssd1306_draw_pixel(gw_ssd1306_t *dev, uint8_t x, uint8_t y, uint8_t on)
{
    uint16_t index;
    uint8_t mask;

    if (dev == 0) {
        return GW_ERR_INVALID_ARG;
    }

    if ((x >= GW_SSD1306_WIDTH) || (y >= GW_SSD1306_HEIGHT)) {
        return GW_ERR_OVERFLOW;
    }

    /* y 的低 3 位决定 page 内 bit 位置，高位决定 framebuffer page。 */
    index = (uint16_t)x + (uint16_t)((y / 8u) * GW_SSD1306_WIDTH);
    mask = (uint8_t)(1u << (y & 7u));
    if (on != 0u) {
        dev->buffer[index] |= mask;
    } else {
        dev->buffer[index] &= (uint8_t)~mask;
    }

    return GW_OK;
}

/* 将字符串按内置字形写入 MCU 显存缓冲。 */
gw_status_t gw_ssd1306_draw_text(gw_ssd1306_t *dev, uint8_t x, uint8_t y, const char *text)
{
    uint8_t cursor_x = x;
    uint16_t required_width = 0u;
    const char *scan;

    if ((dev == 0) || (text == 0)) {
        return GW_ERR_INVALID_ARG;
    }

    /*
     * 先完整校验文本区域，再修改 framebuffer。
     * 这样可以避免 y + row 在转换为 uint8_t 时回绕，也避免字符串过长时只画出半截。
     */
    if ((x >= GW_SSD1306_WIDTH) || (y >= GW_SSD1306_HEIGHT) || (((uint16_t)y + 7u) > GW_SSD1306_HEIGHT)) {
        return GW_ERR_OVERFLOW;
    }
    for (scan = text; *scan != '\0'; ++scan) {
        if (required_width > (uint16_t)(UINT16_MAX - 6u)) {
            return GW_ERR_OVERFLOW;
        }
        required_width = (uint16_t)(required_width + 6u);
    }
    if ((required_width != 0u) && (((uint16_t)x + required_width - 1u) >= GW_SSD1306_WIDTH)) {
        return GW_ERR_OVERFLOW;
    }

    while (*text != '\0') {
        const uint8_t *glyph;

        glyph = ssd1306_font_for(*text);
        for (uint8_t col = 0u; col < 5u; ++col) {
            for (uint8_t row = 0u; row < 7u; ++row) {
                gw_status_t status = gw_ssd1306_draw_pixel(dev, (uint8_t)(cursor_x + col), (uint8_t)(y + row), (uint8_t)((glyph[col] >> row) & 1u));
                if (status != GW_OK) {
                    return status;
                }
            }
        }

        cursor_x = (uint8_t)(cursor_x + 6u);
        ++text;
    }

    return GW_OK;
}

