/**
 ******************************************************************************
 * @file    test_oled_dirty.c
 * @brief   OLED 变化页刷新主机回归
 * @details 模拟显示显存和总线错误，核对刷新结果与失败恢复。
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
#include <assert.h>
#include <stdio.h>
#include <string.h>

uint32_t SystemCoreClock = 0u;
static I2C_HandleTypeDef bus;
static gw_ssd1306_t display;
static gw_ssd1306_text_cache_t cache;
static char rows[8][22];
static uint8_t panel[1024];
static uint8_t page, column;
static unsigned calls, data_bytes, fail_on_call, page_bytes[8];

HAL_StatusTypeDef HAL_I2C_Master_Transmit(I2C_HandleTypeDef *dev, uint16_t address,
    uint8_t *data, uint16_t count, uint32_t timeout)
{
    assert(dev == &bus && address == 0x78u && timeout > 0u);
    ++calls;
    if (fail_on_call != 0u && calls == fail_on_call) return HAL_ERROR;
    if (data[0] == 0u) {
        assert(count == 2u);
        if ((data[1] & 0xF0u) == 0xB0u) page = data[1] & 7u;
        else if ((data[1] & 0xF0u) == 0x00u) column = (column & 0xF0u) | (data[1] & 15u);
        else if ((data[1] & 0xF0u) == 0x10u) column = (column & 15u) | ((data[1] & 15u) << 4u);
    } else {
        assert(data[0] == 0x40u && column + count - 1u <= 128u);
        memcpy(panel + page * 128u + column, data + 1u, count - 1u);
        column = (uint8_t)(column + count - 1u);
        data_bytes += count - 1u;
        page_bytes[page] += count - 1u;
    }
    return HAL_OK;
}
void HAL_GPIO_WritePin(GPIO_TypeDef *port, uint16_t pin, GPIO_PinState state)
{ (void)port; (void)pin; (void)state; }
GPIO_PinState HAL_GPIO_ReadPin(GPIO_TypeDef *port, uint16_t pin)
{ (void)port; (void)pin; return GPIO_PIN_RESET; }

static void reset_bus_counts(void)
{
    calls = data_bytes = fail_on_call = 0u;
    memset(page_bytes, 0, sizeof(page_bytes));
}
static void setup(void)
{
    memset(&display, 0, sizeof(display));
    memset(&cache, 0, sizeof(cache));
    memset(rows, 0, sizeof(rows));
    memset(panel, 0x55, sizeof(panel));
    display.i2c = &bus;
    display.address_7bit = 0x3Cu;
    for (unsigned i = 0; i < 8u; ++i) snprintf(rows[i], sizeof(rows[i]), "ROW %u ORIGINAL", i);
    reset_bus_counts();
}
static void expect_full_reference(void)
{
    gw_ssd1306_t reference;
    memset(&reference, 0, sizeof(reference));
    assert(gw_ssd1306_clear(&reference) == GW_OK);
    for (uint8_t i = 0u; i < 8u; ++i)
        assert(gw_ssd1306_draw_text(&reference, 0u, i * 8u, rows[i]) == GW_OK);
    assert(memcmp(reference.buffer, display.buffer, 1024u) == 0);
    assert(memcmp(reference.buffer, panel, 1024u) == 0);
}
static void present(uint32_t now)
{ assert(gw_ssd1306_present_text(&display, &cache, rows, now, 15000u) == GW_OK); }

static void first_and_unchanged(void)
{
    setup(); present(100u);
    assert(data_bytes == 1024u && calls == 88u && cache.valid_pages == 0xFFu);
    expect_full_reference();
    reset_bus_counts(); present(1100u);
    assert(calls == 0u && data_bytes == 0u);
    expect_full_reference();
}
static void changed_row_and_shorter_text(void)
{
    setup(); present(0u);
    reset_bus_counts(); strcpy(rows[5], "REC UP 400:400"); present(1000u);
    assert(data_bytes == 128u && calls == 11u && page_bytes[5] == 128u);
    expect_full_reference();
    reset_bus_counts(); strcpy(rows[5], "REC IDLE"); present(2000u);
    assert(data_bytes == 128u && calls == 11u);
    expect_full_reference();
}
static void sparse_and_full_pages(void)
{
    setup(); present(0u);
    reset_bus_counts();
    assert(gw_ssd1306_flush_pages(&display, 0u) == GW_OK && calls == 0u);
    assert(gw_ssd1306_flush_pages(&display, 0x81u) == GW_OK);
    assert(data_bytes == 256u && page_bytes[0] == 128u && page_bytes[7] == 128u);
    reset_bus_counts();
    assert(gw_ssd1306_flush(&display) == GW_OK && data_bytes == 1024u);
}
static void periodic_and_tick_wrap(void)
{
    setup(); present(100u); reset_bus_counts();
    present(15099u); assert(calls == 0u);
    present(15100u); assert(data_bytes == 1024u);
    setup(); present(UINT32_MAX - 1000u); reset_bus_counts();
    present(500u); assert(calls == 0u);
    present(14000u); assert(data_bytes == 1024u);
    expect_full_reference();
}
static void failure_retries_full_frame(void)
{
    const unsigned failures[] = {1u, 15u}; /* First command; second page's first data chunk. */
    for (unsigned i = 0u; i < 2u; ++i) {
        setup(); present(0u); reset_bus_counts();
        strcpy(rows[1], "CHANGED 1"); strcpy(rows[6], "CHANGED 6");
        fail_on_call = failures[i];
        assert(gw_ssd1306_present_text(&display, &cache, rows, 1000u, 15000u) == GW_ERR_IO);
        assert(cache.valid_pages == 0u && strcmp(cache.rows[1], "ROW 1 ORIGINAL") == 0);
        reset_bus_counts(); present(2000u);
        assert(data_bytes == 1024u);
        expect_full_reference();
    }
}
static void bounds_and_page_switch(void)
{
    setup(); present(0u); reset_bus_counts();
    memset(rows[3], 'A', 22u);
    assert(gw_ssd1306_present_text(&display, &cache, rows, 1000u, 15000u) == GW_ERR_INVALID_ARG);
    assert(calls == 0u);
    rows[3][21] = 0;
    present(1000u); expect_full_reference();
    reset_bus_counts();
    for (unsigned i = 0u; i < 8u; ++i) snprintf(rows[i], sizeof(rows[i]), "DIAG PAGE %u", i);
    present(2000u); assert(data_bytes == 1024u); expect_full_reference();
    assert(gw_ssd1306_present_text(NULL, &cache, rows, 0, 1) == GW_ERR_INVALID_ARG);
    assert(gw_ssd1306_present_text(&display, NULL, rows, 0, 1) == GW_ERR_INVALID_ARG);
    assert(gw_ssd1306_present_text(&display, &cache, NULL, 0, 1) == GW_ERR_INVALID_ARG);
    assert(gw_ssd1306_flush_pages(NULL, 0) == GW_ERR_INVALID_ARG);
}
int main(void)
{
    first_and_unchanged();
    changed_row_and_shorter_text();
    sparse_and_full_pages();
    periodic_and_tick_wrap();
    failure_retries_full_frame();
    bounds_and_page_switch();
    puts("OLED dirty pages: full-reference pixels, unchanged/short rows, page mask, deadline/wrap, failed-write retry PASS");
    return 0;
}
