/**
 ******************************************************************************
 * @file    boot_console.c
 * @brief   Bootloader 调试串口
 * @details 初始化启动日志端口，输出文本和十六进制、十进制数值。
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
#include "boot_console.h"

#include "stm32f4xx_hal.h"
#include <stddef.h>

/* Bootloader 独立配置 USART1 PB6/PB7，阻塞输出启动日志。
 * 不依赖 App 串口对象或 FreeRTOS。
 */

static size_t boot_console_strlen(const char *text)
{
    size_t len = 0u;

    if (text == NULL) {
        return 0u;
    }
    while (text[len] != '\0') {
        ++len;
    }
    return len;
}

/* 配置引导阶段日志使用的串口。 */
void boot_console_init(void)
{
    GPIO_InitTypeDef gpio = {0};
    uint32_t pclk;

    __HAL_RCC_GPIOB_CLK_ENABLE();
    __HAL_RCC_USART1_CLK_ENABLE();

    gpio.Pin = GPIO_PIN_6 | GPIO_PIN_7;
    gpio.Mode = GPIO_MODE_AF_PP;
    gpio.Pull = GPIO_PULLUP;
    gpio.Speed = GPIO_SPEED_FREQ_VERY_HIGH;
    gpio.Alternate = GPIO_AF7_USART1;
    HAL_GPIO_Init(GPIOB, &gpio);

    /*
     * Bootloader 只需要 115200-8-N-1 的短日志输出，直接配置 USART1 寄存器可避免
     * 引入 HAL UART 对 DMA 的链接依赖。USART1 位于 APB2，BRR 按 16 倍过采样配置。
     */
    USART1->CR1 = 0u;
    USART1->CR2 = 0u;
    USART1->CR3 = 0u;
    pclk = HAL_RCC_GetPCLK2Freq();
    USART1->BRR = (pclk + (115200u / 2u)) / 115200u;
    USART1->CR1 = USART_CR1_TE | USART_CR1_RE | USART_CR1_UE;
}

/* 通过引导串口输出字符串。 */
void boot_console_write(const char *text)
{
    size_t len = boot_console_strlen(text);

    if (len == 0u) {
        return;
    }
    for (size_t i = 0u; i < len; ++i) {
        while ((USART1->SR & USART_SR_TXE) == 0u) {
        }
        USART1->DR = (uint8_t)text[i];
    }
    while ((USART1->SR & USART_SR_TC) == 0u) {
    }
}

/* 以十六进制输出一个 32 位引导诊断值。 */
void boot_console_write_hex32(const char *prefix, uint32_t value)
{
    static const char hex[] = "0123456789ABCDEF";
    char line[32];
    size_t pos = 0u;

    if (prefix != NULL) {
        while ((prefix[pos] != '\0') && (pos < (sizeof(line) - 14u))) {
            line[pos] = prefix[pos];
            ++pos;
        }
    }

    line[pos++] = '0';
    line[pos++] = 'x';
    for (int shift = 28; shift >= 0; shift -= 4) {
        line[pos++] = hex[(value >> (uint32_t)shift) & 0x0Fu];
    }
    line[pos++] = '\r';
    line[pos++] = '\n';
    line[pos] = '\0';
    boot_console_write(line);
}

/* 以十进制输出一个无符号引导诊断值。 */
void boot_console_write_dec(const char *prefix, uint32_t value)
{
    char digits[10];
    char line[48];
    size_t pos = 0u;
    size_t digit_count = 0u;

    if (prefix != NULL) {
        while ((prefix[pos] != '\0') && (pos < (sizeof(line) - 12u))) {
            line[pos] = prefix[pos];
            ++pos;
        }
    }

    /* 十进制格式化不依赖额外运行库。 */
    do {
        digits[digit_count++] = (char)('0' + (value % 10u));
        value /= 10u;
    } while ((value != 0u) && (digit_count < sizeof(digits)));

    while (digit_count > 0u) {
        line[pos++] = digits[--digit_count];
    }

    line[pos++] = '\r';
    line[pos++] = '\n';
    line[pos] = '\0';
    boot_console_write(line);
}
