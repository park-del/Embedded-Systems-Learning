/**
 ******************************************************************************
 * @file    gw_crc.h
 * @brief   通信与存储 CRC 校验接口
 * @details 声明类型、参数及调用接口。提供 CRC16 与 CRC32 的增量计算和完整数据校验接口。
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
#ifndef GW_CRC_H
#define GW_CRC_H

/* CRC16/MODBUS 与 CRC32 流式计算，供协议、持久化记录及 OTA 使用。
 * 纯 C 实现；update/finalize 支持分段输入。
 */

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define GW_CRC16_MODBUS_INIT 0xFFFFu
#define GW_CRC16_CCITT_FALSE_INIT 0xFFFFu
#define GW_CRC32_INIT 0xFFFFFFFFu
#define GW_CRC32_XOR_OUT 0xFFFFFFFFu

/** @brief CRC16/MODBUS 分段累加。
 * @param crc 上段结果；首段用 GW_CRC16_MODBUS_INIT。
 * @param data 输入缓冲；length=0 时可为 NULL。
 * @param length 输入 B 数。
 * @return wire-compatible reflected CRC。
 */
uint16_t gw_crc16_modbus_update(uint16_t crc, const void *data, size_t length);

/**
 * @brief 计算一段连续缓冲区的 CRC16/MODBUS。
 * @param data 输入字节；仅当 length 为 0 时允许为 NULL。
 * @param length 待处理字节数。
 * @return CRC16/MODBUS 结果。
 */
uint16_t gw_crc16_modbus(const void *data, size_t length);

/** CRC16/CCITT-FALSE: poly=0x1021, init=0xFFFF, refin=false, xorout=0. */
uint16_t gw_crc16_ccitt_false_update(uint16_t crc, const void *data, size_t length);
/* 按 CRC-16/CCITT-FALSE 的初值和收尾规则计算一段连续数据。 */
uint16_t gw_crc16_ccitt_false(const void *data, size_t length);

/** @brief IEEE CRC32 分段累加，不执行 final XOR。
 * @param crc 上段结果；首段用 GW_CRC32_INIT。
 * @param data 输入缓冲；length=0 时可为 NULL。
 * @param length 输入 B 数。
 * @return 未 finalize 的累加器。
 */
uint32_t gw_crc32_update(uint32_t crc, const void *data, size_t length);

/**
 * @brief 对 CRC32 累加器执行 IEEE final XOR。
 */
uint32_t gw_crc32_finalize(uint32_t crc);

/**
 * @brief 计算一段连续缓冲区的 IEEE CRC32。
 * @param data 输入字节；仅当 length 为 0 时允许为 NULL。
 * @param length 待处理字节数。
 * @return finalize 后的 CRC32 值。
 */
uint32_t gw_crc32(const void *data, size_t length);

#ifdef __cplusplus
}
#endif

#endif

