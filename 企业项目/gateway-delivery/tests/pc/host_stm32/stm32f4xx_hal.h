/**
 ******************************************************************************
 * @file    stm32f4xx_hal.h
 * @brief   STM32 HAL 主机测试替身接口
 * @details 声明类型、参数及调用接口。声明被测驱动所需的句柄、寄存器和外设接口，由测试端模拟交互。
 *          使用约束与原有说明：
 *          Minimal STM32 HAL surface used by the ESP8266 parser PC tests.
 *          The firmware build uses the real HAL headers. The PC test runner prepends this
 *          directory so protocol parsing can be tested without pulling CMSIS target-only
 *          definitions into a 64-bit host compiler.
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
#ifndef HOST_STM32F4XX_HAL_H
#define HOST_STM32F4XX_HAL_H



#include <stddef.h>
#include <stdint.h>

typedef enum
{
    HAL_OK = 0x00u,
    HAL_ERROR = 0x01u,
    HAL_BUSY = 0x02u,
    HAL_TIMEOUT = 0x03u
} HAL_StatusTypeDef;

#define HAL_UART_ERROR_NONE 0x00000000u

typedef struct
{
    uint32_t BaudRate;
} UART_InitTypeDef;

typedef struct
{
    UART_InitTypeDef Init;
    uint32_t ErrorCode;
} UART_HandleTypeDef;

extern uint32_t SystemCoreClock;

uint32_t HAL_GetTick(void);
HAL_StatusTypeDef HAL_UART_Transmit(UART_HandleTypeDef *huart,
                                    uint8_t *pData,
                                    uint16_t Size,
                                    uint32_t Timeout);
HAL_StatusTypeDef HAL_UART_Receive_IT(UART_HandleTypeDef *huart,
                                     uint8_t *pData,
                                     uint16_t Size);
HAL_StatusTypeDef HAL_UART_Init(UART_HandleTypeDef *huart);
HAL_StatusTypeDef HAL_UART_DeInit(UART_HandleTypeDef *huart);

void HAL_UART_RxCpltCallback(UART_HandleTypeDef *huart);
void HAL_UART_ErrorCallback(UART_HandleTypeDef *huart);

#define __HAL_UART_CLEAR_OREFLAG(huart) ((void)(huart))
#define __disable_irq() ((void)0)
#define __enable_irq() ((void)0)
#define __get_PRIMASK() (0u)
#define __get_IPSR() (0u)
#define __NOP() ((void)0)

#endif
