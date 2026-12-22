/**
 ******************************************************************************
 * @file    gw_adxl345.h
 * @brief   ADXL345 加速度采集接口
 * @details 声明类型、参数及调用接口。配置量程、采样率和 FIFO，读取原始 XYZ 样本并记录器件访问诊断。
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
#ifndef GW_ADXL345_H
#define GW_ADXL345_H

/* ADXL345 I2C 驱动：I2C1 PB8/PB9，CS 接 3.3V。
 * SDO/ALT ADDRESS 接 GND 时地址 0x53，接 3.3V 时地址 0x1D。
 * 驱动读取寄存器和 FIFO 原始 XYZ；RMS/Peak 在应用层计算。
 */

#include "gw_error.h"
#include "stm32f4xx_hal.h"

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define GW_ADXL345_DEVID_EXPECTED 0xE5u
#define GW_ADXL345_FIFO_DEPTH 32u
#define GW_ADXL345_FIFO_WATERMARK 16u
#define GW_ADXL345_DEFAULT_ODR_HZ 100u
#define GW_ADXL345_DIAG_READ_COUNT 100u
#define GW_ADXL345_I2C_ADDR_LOW 0x53u
#define GW_ADXL345_I2C_ADDR_HIGH 0x1Du

typedef struct
{
    int16_t x;
    int16_t y;
    int16_t z;
} gw_adxl345_raw_sample_t;

typedef struct
{
    I2C_HandleTypeDef *i2c;
    uint8_t i2c_addr_7bit;
    uint16_t odr_hz;
    float lsb_to_g;
    uint32_t fifo_overrun_count;
    uint32_t fifo_status_ms;  /* FIFO_STATUS 成功返回时的 HAL tick */
    uint8_t last_devid;
    uint8_t last_fifo_entries;
    uint8_t initialized;
} gw_adxl345_t;

/* ADXL345 上电诊断快照，只保存在内存，不作 MQTT/Flash 裸写。
 * 启动时 I2C 连读 DEVID 100 次，期望 0xE5；进入 FIFO 前旁路读取寄存器与 XYZ。
 */
typedef struct
{
    uint16_t id_ok_count;
    uint16_t id_fail_count;
    uint8_t last_id;
    uint8_t i2c_addr_7bit;
    uint8_t bw_rate;
    uint8_t data_format;
    uint8_t fifo_ctl;
    uint8_t power_ctl;
    int16_t raw_x;
    int16_t raw_y;
    int16_t raw_z;
    gw_status_t last_status;
} gw_adxl345_diag_t;

/* 核对器件身份并配置采样率、量程和 FIFO。 */
gw_status_t gw_adxl345_init(gw_adxl345_t *dev,
                            I2C_HandleTypeDef *i2c,
                            uint8_t i2c_addr_7bit,
                            uint16_t odr_hz);

/* 读取 FIFO 快照的可用组数，每组独立读取 6 B。 */
gw_status_t gw_adxl345_read_fifo(gw_adxl345_t *dev,
                                 gw_adxl345_raw_sample_t *samples,
                                 uint16_t max_samples,
                                 uint16_t *out_count);

/* 读取器件 ID、配置和原始 XYZ，建立 I²C 诊断快照。 */
gw_status_t gw_adxl345_diag_run(gw_adxl345_t *dev,
                                I2C_HandleTypeDef *i2c,
                                uint8_t i2c_addr_7bit,
                                gw_adxl345_diag_t *diag);

/* 返回检测到的 FIFO 溢出次数。 */
uint32_t gw_adxl345_get_fifo_overrun_count(const gw_adxl345_t *dev);
/* 返回最近一次保存的器件 ID。 */
uint8_t gw_adxl345_get_last_devid(const gw_adxl345_t *dev);
/* 返回最近一次读取的 FIFO 样本组数。 */
uint8_t gw_adxl345_get_last_fifo_entries(const gw_adxl345_t *dev);
/* 返回 ADXL345 原始值到 g 的换算系数。 */
float gw_adxl345_get_lsb_to_g(const gw_adxl345_t *dev);

#ifdef __cplusplus
}
#endif

#endif
