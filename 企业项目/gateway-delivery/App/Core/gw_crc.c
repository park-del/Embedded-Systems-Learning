/**
 ******************************************************************************
 * @file    gw_crc.c
 * @brief   通信与存储 CRC 校验
 * @details 提供 CRC16 与 CRC32 的增量计算和完整数据校验接口。
 *          使用约束与原有说明：
 *          CRC16/MODBUS 与 IEEE CRC32 的流式计算实现。
 *          逐位计算，不占用查表 ROM；update 接口承接上一次 CRC 累加器。
 *          data 为 NULL 且 length 非 0 时原 CRC 不变，错误由调用方处理。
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
#include "gw_crc.h"



/* 按已有校验状态追加一段数据，供分块计算 CRC-16/MODBUS。 */
uint16_t gw_crc16_modbus_update(uint16_t crc, const void *data, size_t length)
{
    const uint8_t *bytes = (const uint8_t *)data;

    if ((bytes == 0) && (length != 0u)) {
        return crc;
    }

    for (size_t i = 0u; i < length; ++i) {
        crc ^= bytes[i];
        for (unsigned bit = 0u; bit < 8u; ++bit) {
            /* MODBUS CRC16 使用 reflected 多项式 0xA001，低位先移出。 */
            if ((crc & 0x0001u) != 0u) {
                crc = (uint16_t)((crc >> 1u) ^ 0xA001u);
            } else {
                crc = (uint16_t)(crc >> 1u);
            }
        }
    }

    return crc;
}

/* 按 CRC-16/MODBUS 的初值和收尾规则计算一段连续数据。 */
uint16_t gw_crc16_modbus(const void *data, size_t length)
{
    return gw_crc16_modbus_update(GW_CRC16_MODBUS_INIT, data, length);
}

/* 按已有校验状态追加一段数据，供分块计算 CRC-16/CCITT-FALSE。 */
uint16_t gw_crc16_ccitt_false_update(uint16_t crc, const void *data, size_t length)
{
    const uint8_t *bytes = (const uint8_t *)data;

    if ((bytes == 0) && (length != 0u)) {
        return crc;
    }
    for (size_t i = 0u; i < length; ++i) {
        crc ^= (uint16_t)((uint16_t)bytes[i] << 8u);
        for (unsigned bit = 0u; bit < 8u; ++bit) {
            crc = ((crc & 0x8000u) != 0u)
                      ? (uint16_t)((crc << 1u) ^ 0x1021u)
                      : (uint16_t)(crc << 1u);
        }
    }
    return crc;
}

/* 按 CRC-16/CCITT-FALSE 的初值和收尾规则计算一段连续数据。 */
uint16_t gw_crc16_ccitt_false(const void *data, size_t length)
{
    return gw_crc16_ccitt_false_update(GW_CRC16_CCITT_FALSE_INIT, data, length);
}

/* 按已有校验状态追加一段数据，供分块计算 CRC32。 */
uint32_t gw_crc32_update(uint32_t crc, const void *data, size_t length)
{
    const uint8_t *bytes = (const uint8_t *)data;

    if ((bytes == 0) && (length != 0u)) {
        return crc;
    }

    for (size_t i = 0u; i < length; ++i) {
        crc ^= bytes[i];
        for (unsigned bit = 0u; bit < 8u; ++bit) {
            /* IEEE CRC32 reflected 多项式 0xEDB88320，finalize 阶段再异或输出值。 */
            if ((crc & 1u) != 0u) {
                crc = (crc >> 1u) ^ 0xEDB88320u;
            } else {
                crc >>= 1u;
            }
        }
    }

    return crc;
}

/* 对增量状态执行 CRC32 的最终异或。 */
uint32_t gw_crc32_finalize(uint32_t crc)
{
    return crc ^ GW_CRC32_XOR_OUT;
}

/* 按 CRC32 的初值和收尾规则计算一段连续数据。 */
uint32_t gw_crc32(const void *data, size_t length)
{
    return gw_crc32_finalize(gw_crc32_update(GW_CRC32_INIT, data, length));
}

