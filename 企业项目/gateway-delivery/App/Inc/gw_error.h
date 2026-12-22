/**
 ******************************************************************************
 * @file    gw_error.h
 * @brief   公共状态与错误码接口
 * @details 声明类型、参数及调用接口。定义模块间共用的成功、参数、资源、通信和存储错误返回值。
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
#ifndef GW_ERROR_H
#define GW_ERROR_H

/* 项目状态码；可移植模块返回 gw_status_t。
 * HAL 调用方在接口边缘将 HAL_StatusTypeDef 转成项目状态码。
 */

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 所有网关层共享的稳定错误词汇表。
 *
 * 除 GW_OK 外全部使用负值，便于诊断时与字节计数、协议正返回值区分。
 */
typedef enum
{
    GW_OK = 0,
    GW_ERR_INVALID_ARG = -1,
    GW_ERR_TIMEOUT = -2,
    GW_ERR_NO_MEMORY = -3,
    GW_ERR_OVERFLOW = -4,
    GW_ERR_CRC = -5,
    GW_ERR_IO = -6,
    GW_ERR_BUSY = -7,
    GW_ERR_NOT_READY = -8,
    GW_ERR_UNSUPPORTED = -9,
    GW_ERR_DATA_LOST = -10
} gw_status_t;

#ifdef __cplusplus
}
#endif

#endif

