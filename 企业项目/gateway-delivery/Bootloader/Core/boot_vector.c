/**
 ******************************************************************************
 * @file    boot_vector.c
 * @brief   Application 向量检查
 * @details 核对初始栈指针、复位入口和镜像地址范围，拒绝不合法的启动向量。
 *          使用约束与原有说明：
 *          App 向量表合法性判定的纯逻辑实现（无 HAL 依赖）。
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
#include "boot_vector.h"



#define BOOT_SRAM_BASE 0x20000000UL
#define BOOT_SRAM_END  0x20020000UL
#define BOOT_CCM_BASE  0x10000000UL
#define BOOT_CCM_END   0x10010000UL

/** 初始 MSP 必须落在 SRAM/CCMRAM 内并保持 8 字节对齐（AAPCS 栈对齐要求）。 */
static uint8_t boot_stack_pointer_valid(uint32_t sp)
{
    if ((sp >= BOOT_SRAM_BASE) && (sp < BOOT_SRAM_END) && ((sp & 0x7u) == 0u)) {
        return 1u;
    }
    if ((sp >= BOOT_CCM_BASE) && (sp < BOOT_CCM_END) && ((sp & 0x7u) == 0u)) {
        return 1u;
    }
    return 0u;
}

/* 核对初始 MSP、Thumb 入口和允许执行的镜像范围。 */
boot_status_t boot_vector_check(uint32_t app_base,
                               uint32_t app_size,
                               uint32_t initial_sp,
                               uint32_t reset_vector)
{
    uint32_t reset_address;

    if ((app_base < OTA_INTERNAL_FLASH_BASE) || (app_size == 0u)) {
        return BOOT_ERR_BAD_ARG;
    }
    if ((app_base + app_size) > OTA_INTERNAL_FLASH_END) {
        return BOOT_ERR_BAD_ARG;
    }

    reset_address = reset_vector & ~1UL;

    if (boot_stack_pointer_valid(initial_sp) == 0u) {
        return BOOT_ERR_BAD_VECTOR;
    }
    if ((reset_vector & 1u) == 0u) {
        return BOOT_ERR_BAD_VECTOR;
    }
    if ((reset_address < app_base) || (reset_address >= (app_base + app_size))) {
        return BOOT_ERR_BAD_VECTOR;
    }
    return BOOT_OK;
}
