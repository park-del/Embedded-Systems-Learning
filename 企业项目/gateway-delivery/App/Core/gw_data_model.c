/**
 ******************************************************************************
 * @file    gw_data_model.c
 * @brief   监测数据模型
 * @details 组织测量结果与状态字段，检查输入参数并转换为公共数据结构。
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
#include "gw_data_model.h"

/* 测量模型构造只校验类型非 0、质量分 0..100 及输出指针。
 * 量程和校准由设备适配层处理；持久化与 MQTT 显式序列化。
 */

gw_status_t gw_measurement_make(gw_sensor_kind_t sensor,
                                gw_value_kind_t kind,
                                int32_t value,
                                uint32_t sequence,
                                uint32_t timestamp_ms,
                                uint8_t quality,
                                gw_measurement_t *out)
{
    if (out == 0) {
        return GW_ERR_INVALID_ARG;
    }

    if ((sensor == 0) || (kind == 0) || (quality > 100u)) {
        return GW_ERR_INVALID_ARG;
    }

    /* 字段逐项赋值，避免依赖编译器填充字节或结构体二进制布局。 */
    out->sensor = sensor;
    out->kind = kind;
    out->value = value;
    out->sequence = sequence;
    out->timestamp_ms = timestamp_ms;
    out->quality = quality;
    return GW_OK;
}

