/**
 ******************************************************************************
 * @file    gw_data_model.h
 * @brief   监测数据模型接口
 * @details 声明类型、参数及调用接口。组织测量结果与状态字段，检查输入参数并转换为公共数据结构。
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
#ifndef GW_DATA_MODEL_H
#define GW_DATA_MODEL_H

/* 传感器测量模型；设备适配层先转换原始读数再交给处理和上传服务。
 * 单位由 value kind 声明，存储和 MQTT 不依赖 C 结构体布局。
 */

#include "gw_error.h"

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum
{
    /** 连接到单总线 GPIO 的 DHT11 温湿度传感器。 */
    GW_SENSOR_KIND_DHT11 = 1,
    /** I2C 模式 ADXL345 三轴加速度计，用于振动特征提取。 */
    GW_SENSOR_KIND_ADXL345 = 2
} gw_sensor_kind_t;

typedef enum
{
    /** 摄氏温度，单位 0.01 C，例如 2534 表示 25.34 C。 */
    GW_VALUE_TEMPERATURE_CENTI_C = 1,
    /** 相对湿度，单位 0.01 %RH，例如 6530 表示 65.30 %。 */
    GW_VALUE_RELATIVE_HUMIDITY_CENTI_PERCENT = 2
} gw_value_kind_t;

/**
 * @brief 一条带序号和时间戳的归一化标量测量。
 *
 * 该结构体只用于内存态表达。持久化记录和 MQTT payload 必须逐字段显式序列化，
 * 不允许直接把结构体原始字节写入外部介质。
 */
typedef struct
{
    gw_sensor_kind_t sensor;
    gw_value_kind_t kind;
    int32_t value;
    uint32_t sequence;
    uint32_t timestamp_ms;
    uint8_t quality;
} gw_measurement_t;

/**
 * @brief ADXL345 振动窗口特征的内存态模型。
 *
 * 该结构仅用于 MCU RAM 内部传递。MQTT、Flash 或 PC 工具导出时必须逐字段显式序列化，
 * 并记录版本、长度、端序、单位和 CRC，不能直接写出结构体原始字节。
 */
typedef struct
{
    uint32_t timestamp_ms;
    uint16_t odr_hz;
    uint16_t sample_count;
    float rms_x_g;
    float rms_y_g;
    float rms_z_g;
    float rms_total_g;
    float peak_total_g;
    uint32_t fifo_overrun_count;
    uint8_t valid;
} GwVibrationFeature;

/**
 * @brief 归一化测量记录构造。
 * @param sensor 传感器类型，非 0。
 * @param kind 数值单位类型，非 0。
 * @param value 按 kind 单位解释的标量值。
 * @param sequence 调用方分配的序号。
 * @param timestamp_ms 系统时间戳 ms。
 * @param quality 质量分 0..100。
 * @param out 调用方持有的输出记录。
 * @return GW_OK 或 GW_ERR_INVALID_ARG。
 */
gw_status_t gw_measurement_make(gw_sensor_kind_t sensor,
                                gw_value_kind_t kind,
                                int32_t value,
                                uint32_t sequence,
                                uint32_t timestamp_ms,
                                uint8_t quality,
                                gw_measurement_t *out);

#ifdef __cplusplus
}
#endif

#endif

