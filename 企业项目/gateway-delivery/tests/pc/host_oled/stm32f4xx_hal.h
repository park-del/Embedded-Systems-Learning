/**
 ******************************************************************************
 * @file    stm32f4xx_hal.h
 * @brief   STM32 HAL 主机测试替身接口
 * @details 声明类型、参数及调用接口。声明被测驱动所需的句柄、寄存器和外设接口，由测试端模拟交互。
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
#ifndef HOST_OLED_HAL_H
#define HOST_OLED_HAL_H
#include <stdint.h>
typedef struct { uint32_t unused; } I2C_HandleTypeDef;
typedef struct { uint32_t unused; } GPIO_TypeDef;
typedef enum { HAL_OK = 0, HAL_ERROR = 1 } HAL_StatusTypeDef;
typedef enum { GPIO_PIN_RESET = 0, GPIO_PIN_SET = 1 } GPIO_PinState;
extern uint32_t SystemCoreClock;
HAL_StatusTypeDef HAL_I2C_Master_Transmit(I2C_HandleTypeDef *dev, uint16_t address,
    uint8_t *data, uint16_t count, uint32_t timeout);
void HAL_GPIO_WritePin(GPIO_TypeDef *port, uint16_t pin, GPIO_PinState state);
GPIO_PinState HAL_GPIO_ReadPin(GPIO_TypeDef *port, uint16_t pin);
#define __NOP() ((void)0)
#endif
