/**
 ******************************************************************************
 * @file    gw_adxl345.c
 * @brief   ADXL345 加速度采集
 * @details 配置量程、采样率和 FIFO，读取原始 XYZ 样本并记录器件访问诊断。
 *          使用约束与原有说明：
 *          ADXL345 I2C 驱动实现。
 *          I2C1 接 PB8/PB9，7 位地址 0x53，DEVID 预期为 0xE5。
 *          HAL I2C 访问带超时；窗口 RMS/Peak 留给应用层计算。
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
#include "gw_adxl345.h"

#include <string.h>



#define ADXL345_REG_DEVID 0x00u
#define ADXL345_REG_BW_RATE 0x2Cu
#define ADXL345_REG_POWER_CTL 0x2Du
#define ADXL345_REG_DATA_FORMAT 0x31u
#define ADXL345_REG_DATAX0 0x32u
#define ADXL345_REG_FIFO_CTL 0x38u
#define ADXL345_REG_FIFO_STATUS 0x39u

#define ADXL345_I2C_TIMEOUT_MS 50u
#define ADXL345_POWER_CTL_STANDBY 0x00u
#define ADXL345_POWER_CTL_MEASURE 0x08u
#define ADXL345_DATA_FORMAT_FULL_RES 0x08u
#define ADXL345_DATA_FORMAT_RANGE_2G 0x00u
#define ADXL345_DATA_FORMAT_RANGE_16G 0x03u
#define ADXL345_FIFO_MODE_BYPASS 0x00u
#define ADXL345_FIFO_MODE_STREAM 0x80u
#define ADXL345_FIFO_ENTRIES_MASK 0x3Fu

/* 将 ADXL345 的 7 位地址转换为 STM32 HAL 形式。 */
static uint16_t adxl345_hal_i2c_addr(uint8_t i2c_addr_7bit)
{
    return (uint16_t)((uint16_t)i2c_addr_7bit << 1);
}

/* 经硬件 I²C 写入一个 ADXL345 寄存器。 */
static gw_status_t adxl345_write_reg(gw_adxl345_t *dev, uint8_t reg, uint8_t value)
{
    HAL_StatusTypeDef hal_status;

    if ((dev == 0) || (dev->i2c == 0)) {
        return GW_ERR_INVALID_ARG;
    }

    hal_status = HAL_I2C_Mem_Write(dev->i2c,
                                   adxl345_hal_i2c_addr(dev->i2c_addr_7bit),
                                   reg,
                                   I2C_MEMADD_SIZE_8BIT,
                                   &value,
                                   1u,
                                   ADXL345_I2C_TIMEOUT_MS);
    return (hal_status == HAL_OK) ? GW_OK : GW_ERR_IO;
}

/* 经硬件 I²C 读取一个 ADXL345 寄存器。 */
static gw_status_t adxl345_read_reg(gw_adxl345_t *dev, uint8_t reg, uint8_t *value)
{
    HAL_StatusTypeDef hal_status;

    if ((dev == 0) || (dev->i2c == 0) || (value == 0)) {
        return GW_ERR_INVALID_ARG;
    }

    *value = 0u;
    hal_status = HAL_I2C_Mem_Read(dev->i2c,
                                  adxl345_hal_i2c_addr(dev->i2c_addr_7bit),
                                  reg,
                                  I2C_MEMADD_SIZE_8BIT,
                                  value,
                                  1u,
                                  ADXL345_I2C_TIMEOUT_MS);
    return (hal_status == HAL_OK) ? GW_OK : GW_ERR_IO;
}

/* 从给定寄存器发起一次连续读取，供 FIFO 一组 XYZ 使用。 */
static gw_status_t adxl345_read_multi(gw_adxl345_t *dev, uint8_t reg, uint8_t *buffer, uint16_t length)
{
    HAL_StatusTypeDef hal_status;

    if ((dev == 0) || (dev->i2c == 0) || (buffer == 0) || (length == 0u)) {
        return GW_ERR_INVALID_ARG;
    }
    if (length > (uint16_t)(GW_ADXL345_FIFO_DEPTH * 6u)) {
        return GW_ERR_OVERFLOW;
    }

    (void)memset(buffer, 0, length);
    hal_status = HAL_I2C_Mem_Read(dev->i2c,
                                  adxl345_hal_i2c_addr(dev->i2c_addr_7bit),
                                  reg,
                                  I2C_MEMADD_SIZE_8BIT,
                                  buffer,
                                  length,
                                  ADXL345_I2C_TIMEOUT_MS);
    return (hal_status == HAL_OK) ? GW_OK : GW_ERR_IO;
}

/* 把配置的输出数据率转换为 BW_RATE 的寄存器值。 */
static gw_status_t adxl345_odr_to_bw_rate(uint16_t odr_hz, uint8_t *bw_rate)
{
    if (bw_rate == 0) {
        return GW_ERR_INVALID_ARG;
    }

    switch (odr_hz) {
    case 100u:
        *bw_rate = 0x0Au;
        return GW_OK;
    case 200u:
        *bw_rate = 0x0Bu;
        return GW_OK;
    case 400u:
        *bw_rate = 0x0Cu;
        return GW_OK;
    default:
        return GW_ERR_UNSUPPORTED;
    }
}

/* 读取器件 ID、配置和原始 XYZ，建立 I²C 诊断快照。 */
gw_status_t gw_adxl345_diag_run(gw_adxl345_t *dev,
                                I2C_HandleTypeDef *i2c,
                                uint8_t i2c_addr_7bit,
                                gw_adxl345_diag_t *diag)
{
    uint8_t raw[6] = {0u};
    gw_status_t status;

    if ((dev == 0) || (i2c == 0) || (diag == 0)) {
        return GW_ERR_INVALID_ARG;
    }

    (void)memset(diag, 0, sizeof(*diag));

    dev->i2c = i2c;
    dev->i2c_addr_7bit = i2c_addr_7bit;
    dev->odr_hz = 100u;
    dev->lsb_to_g = 0.0039f;
    dev->fifo_overrun_count = 0u;
    dev->last_devid = 0u;
    dev->last_fifo_entries = 0u;
    dev->initialized = 0u;

    diag->i2c_addr_7bit = i2c_addr_7bit;

    /*
     * 上电诊断先只读 DEVID 100 次。ADXL345 的 I2C 地址由 SDO/ALT ADDRESS 决定：
     * SDO 接 GND 为 0x53，接 3.3V 为 0x1D。本函数只验证调用方传入的地址。
     */
    HAL_Delay(10u);
    for (uint16_t i = 0u; i < GW_ADXL345_DIAG_READ_COUNT; ++i) {
        uint8_t id = 0u;

        status = adxl345_read_reg(dev, ADXL345_REG_DEVID, &id);
        diag->last_status = status;
        diag->last_id = id;
        dev->last_devid = id;
        if ((status == GW_OK) && (id == GW_ADXL345_DEVID_EXPECTED)) {
            diag->id_ok_count++;
        } else {
            diag->id_fail_count++;
        }
        HAL_Delay(1u);
    }

    if (diag->id_ok_count == 0u) {
        return GW_ERR_NOT_READY;
    }

    /*
     * ID 读通后，先旁路 FIFO 验证寄存器写入和 XYZ 连续读取；正式采集初始化仍会
     * 切回 FIFO stream 模式。诊断用 +/-2g FULL_RES，便于静置时观察约 1g 重力分量。
     */
    status = adxl345_write_reg(dev, ADXL345_REG_POWER_CTL, ADXL345_POWER_CTL_STANDBY);
    if (status != GW_OK) {
        diag->last_status = status;
        return status;
    }
    status = adxl345_write_reg(dev, ADXL345_REG_BW_RATE, 0x0Au);
    if (status != GW_OK) {
        diag->last_status = status;
        return status;
    }
    status = adxl345_write_reg(dev,
                               ADXL345_REG_DATA_FORMAT,
                               (uint8_t)(ADXL345_DATA_FORMAT_FULL_RES | ADXL345_DATA_FORMAT_RANGE_2G));
    if (status != GW_OK) {
        diag->last_status = status;
        return status;
    }
    status = adxl345_write_reg(dev, ADXL345_REG_FIFO_CTL, ADXL345_FIFO_MODE_BYPASS);
    if (status != GW_OK) {
        diag->last_status = status;
        return status;
    }

    (void)adxl345_read_reg(dev, ADXL345_REG_BW_RATE, &diag->bw_rate);
    (void)adxl345_read_reg(dev, ADXL345_REG_DATA_FORMAT, &diag->data_format);
    (void)adxl345_read_reg(dev, ADXL345_REG_FIFO_CTL, &diag->fifo_ctl);

    status = adxl345_write_reg(dev, ADXL345_REG_POWER_CTL, ADXL345_POWER_CTL_MEASURE);
    if (status != GW_OK) {
        diag->last_status = status;
        return status;
    }
    HAL_Delay(20u);
    (void)adxl345_read_reg(dev, ADXL345_REG_POWER_CTL, &diag->power_ctl);

    status = adxl345_read_multi(dev, ADXL345_REG_DATAX0, raw, sizeof(raw));
    diag->last_status = status;
    if (status != GW_OK) {
        return status;
    }

    diag->raw_x = (int16_t)((uint16_t)raw[0] | ((uint16_t)raw[1] << 8));
    diag->raw_y = (int16_t)((uint16_t)raw[2] | ((uint16_t)raw[3] << 8));
    diag->raw_z = (int16_t)((uint16_t)raw[4] | ((uint16_t)raw[5] << 8));
    return GW_OK;
}

/* 核对器件身份并配置采样率、量程和 FIFO。 */
gw_status_t gw_adxl345_init(gw_adxl345_t *dev,
                            I2C_HandleTypeDef *i2c,
                            uint8_t i2c_addr_7bit,
                            uint16_t odr_hz)
{
    uint8_t devid = 0u;
    uint8_t bw_rate;
    uint8_t verify_bw = 0u;
    uint8_t verify_format = 0u;
    uint8_t verify_fifo = 0u;
    uint8_t verify_power = 0u;
    gw_status_t status;

    if ((dev == 0) || (i2c == 0)) {
        return GW_ERR_INVALID_ARG;
    }

    status = adxl345_odr_to_bw_rate(odr_hz, &bw_rate);
    if (status != GW_OK) {
        return status;
    }

    dev->i2c = i2c;
    dev->i2c_addr_7bit = i2c_addr_7bit;
    dev->odr_hz = odr_hz;
    dev->lsb_to_g = 0.0039f;
    dev->fifo_overrun_count = 0u;
    dev->last_devid = 0u;
    dev->last_fifo_entries = 0u;
    dev->initialized = 0u;

    status = adxl345_read_reg(dev, ADXL345_REG_DEVID, &devid);
    dev->last_devid = devid;
    if ((status != GW_OK) || (devid != GW_ADXL345_DEVID_EXPECTED)) {
        return GW_ERR_NOT_READY;
    }

    status = adxl345_write_reg(dev, ADXL345_REG_POWER_CTL, ADXL345_POWER_CTL_STANDBY);
    if (status != GW_OK) {
        return status;
    }

    status = adxl345_write_reg(dev, ADXL345_REG_BW_RATE, bw_rate);
    if (status != GW_OK) {
        return status;
    }

    status = adxl345_write_reg(dev,
                               ADXL345_REG_DATA_FORMAT,
                               (uint8_t)(ADXL345_DATA_FORMAT_FULL_RES | ADXL345_DATA_FORMAT_RANGE_16G));
    if (status != GW_OK) {
        return status;
    }

    /* 先进入旁路模式清除旧 FIFO 状态，再切换到流模式。 */
    status = adxl345_write_reg(dev, ADXL345_REG_FIFO_CTL, ADXL345_FIFO_MODE_BYPASS);
    if (status != GW_OK) {
        return status;
    }
    status = adxl345_write_reg(dev,
                               ADXL345_REG_FIFO_CTL,
                               (uint8_t)(ADXL345_FIFO_MODE_STREAM | GW_ADXL345_FIFO_WATERMARK));
    if (status != GW_OK) {
        return status;
    }

    status = adxl345_write_reg(dev, ADXL345_REG_POWER_CTL, ADXL345_POWER_CTL_MEASURE);
    if (status != GW_OK) {
        return status;
    }

    HAL_Delay(5u);
    if ((adxl345_read_reg(dev, ADXL345_REG_BW_RATE, &verify_bw) != GW_OK) ||
        (adxl345_read_reg(dev, ADXL345_REG_DATA_FORMAT, &verify_format) != GW_OK) ||
        (adxl345_read_reg(dev, ADXL345_REG_FIFO_CTL, &verify_fifo) != GW_OK) ||
        (adxl345_read_reg(dev, ADXL345_REG_POWER_CTL, &verify_power) != GW_OK)) {
        return GW_ERR_IO;
    }
    if ((verify_bw != bw_rate) ||
        (verify_format != (uint8_t)(ADXL345_DATA_FORMAT_FULL_RES |
                                    ADXL345_DATA_FORMAT_RANGE_16G)) ||
        (verify_fifo != (uint8_t)(ADXL345_FIFO_MODE_STREAM |
                                  GW_ADXL345_FIFO_WATERMARK)) ||
        ((verify_power & ADXL345_POWER_CTL_MEASURE) == 0u)) {
        return GW_ERR_NOT_READY;
    }

    dev->initialized = 1u;
    return GW_OK;
}

/* 读取 FIFO 快照的可用组数，每组独立读取 6 B。 */
gw_status_t gw_adxl345_read_fifo(gw_adxl345_t *dev,
                                 gw_adxl345_raw_sample_t *samples,
                                 uint16_t max_samples,
                                 uint16_t *out_count)
{
    uint8_t fifo_status;
    uint8_t entries;
    uint16_t to_read;
    uint16_t count = 0u;
    gw_status_t status;

    if ((dev == 0) || (samples == 0) || (out_count == 0u) || (max_samples == 0u)) {
        return GW_ERR_INVALID_ARG;
    }
    if (dev->initialized == 0u) {
        *out_count = 0u;
        return GW_ERR_NOT_READY;
    }

    status = adxl345_read_reg(dev, ADXL345_REG_FIFO_STATUS, &fifo_status);
    if (status != GW_OK) {
        *out_count = 0u;
        return status;
    }

    dev->fifo_status_ms = HAL_GetTick();
    entries = fifo_status & ADXL345_FIFO_ENTRIES_MASK;
    dev->last_fifo_entries = entries;
    if (entries >= GW_ADXL345_FIFO_DEPTH) {
        dev->fifo_overrun_count++;
    }

    to_read = entries;
    if (to_read > max_samples) {
        to_read = max_samples;
        dev->fifo_overrun_count++;
    }

    /* 每组从 DATAX0 重新发起 6 B 事务。读完 DATAZ1 后下一组才会出现在同一窗口。 */
    for (uint16_t i = 0u; i < to_read; ++i) {
        uint8_t raw[6];

        status = adxl345_read_multi(dev, ADXL345_REG_DATAX0, raw, sizeof(raw));
        if (status != GW_OK) {
            break;
        }

        samples[count].x = (int16_t)((uint16_t)raw[0] | ((uint16_t)raw[1] << 8));
        samples[count].y = (int16_t)((uint16_t)raw[2] | ((uint16_t)raw[3] << 8));
        samples[count].z = (int16_t)((uint16_t)raw[4] | ((uint16_t)raw[5] << 8));
        count++;
    }

    *out_count = count;
    return (status == GW_OK) ? GW_OK : status;
}

/* 返回检测到的 FIFO 溢出次数。 */
uint32_t gw_adxl345_get_fifo_overrun_count(const gw_adxl345_t *dev)
{
    return (dev != 0) ? dev->fifo_overrun_count : 0u;
}

/* 返回最近一次保存的器件 ID。 */
uint8_t gw_adxl345_get_last_devid(const gw_adxl345_t *dev)
{
    return (dev != 0) ? dev->last_devid : 0u;
}

/* 返回最近一次读取的 FIFO 样本组数。 */
uint8_t gw_adxl345_get_last_fifo_entries(const gw_adxl345_t *dev)
{
    return (dev != 0) ? dev->last_fifo_entries : 0u;
}

/* 返回 ADXL345 原始值到 g 的换算系数。 */
float gw_adxl345_get_lsb_to_g(const gw_adxl345_t *dev)
{
    return (dev != 0) ? dev->lsb_to_g : 0.0f;
}
