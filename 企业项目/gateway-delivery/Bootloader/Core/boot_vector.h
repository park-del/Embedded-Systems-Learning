/**
 ******************************************************************************
 * @file    boot_vector.h
 * @brief   Application 向量检查接口
 * @details 声明类型、参数及调用接口。核对初始栈指针、复位入口和镜像地址范围，拒绝不合法的启动向量。
 *          使用约束与原有说明：
 *          App 向量表地址和 Thumb 状态校验。
 *          boot_app.c 跳转前及 boot_ota.c 写后校验共用同一规则。
 *          纯逻辑实现不依赖 HAL / RTOS，可由主机测试调用。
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
#ifndef BOOT_VECTOR_H
#define BOOT_VECTOR_H



#include "ota_layout.h"
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum
{
    BOOT_OK = 0,
    BOOT_ERR_BAD_ARG = -1,
    BOOT_ERR_BAD_VECTOR = -2
} boot_status_t;

/**
 * @brief 检查 App 向量表入口，不读取目标指令。
 * @param app_base 内部 Flash 可执行区起始地址。
 * @param app_size 可执行区长度；安装后传镜像长度，跳转前传 App 分区长度。
 * @param initial_sp 向量表第 0 个字，初始 MSP。
 * @param reset_vector 向量表第 1 个字；地址须在分区内且 Thumb 位为 1。
 */
boot_status_t boot_vector_check(uint32_t app_base,
                               uint32_t app_size,
                               uint32_t initial_sp,
                               uint32_t reset_vector);

#ifdef __cplusplus
}
#endif

#endif
