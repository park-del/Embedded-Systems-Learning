/* USER CODE BEGIN Header */
/**
  ******************************************************************************
  * @file           : main.h
  * @brief          : Header for main.c file.
  *                   This file contains the common defines of the application.
  ******************************************************************************
  * @attention
  *
  * Copyright (c) 2026 STMicroelectronics.
  * All rights reserved.
  *
  * This software is licensed under terms that can be found in the LICENSE file
  * in the root directory of this software component.
  * If no LICENSE file comes with this software, it is provided AS-IS.
  *
  ******************************************************************************
  */
/* USER CODE END Header */

/* Define to prevent recursive inclusion -------------------------------------*/
#ifndef __MAIN_H
#define __MAIN_H

#ifdef __cplusplus
extern "C" {
#endif

/* Includes ------------------------------------------------------------------*/
#include "stm32f4xx_hal.h"

/* Private includes ----------------------------------------------------------*/
/* USER CODE BEGIN Includes */

/* USER CODE END Includes */

/* Exported types ------------------------------------------------------------*/
/* USER CODE BEGIN ET */

/* USER CODE END ET */

/* Exported constants --------------------------------------------------------*/
/* USER CODE BEGIN EC */

/* USER CODE END EC */

/* Exported macro ------------------------------------------------------------*/
/* USER CODE BEGIN EM */

/* USER CODE END EM */

/* Exported functions prototypes ---------------------------------------------*/
void Error_Handler(void);

/* USER CODE BEGIN EFP */

/* USER CODE END EFP */

/* Private defines -----------------------------------------------------------*/
#define DHT11_DQ_Pin GPIO_PIN_1
#define DHT11_DQ_GPIO_Port GPIOB
#define ESP8266_TX_Pin GPIO_PIN_2
#define ESP8266_TX_GPIO_Port GPIOA
#define ESP8266_RX_Pin GPIO_PIN_3
#define ESP8266_RX_GPIO_Port GPIOA
#define ESP8266_RST_Pin GPIO_PIN_13
#define ESP8266_RST_GPIO_Port GPIOC
#define INMP441_WS_Pin GPIO_PIN_12
#define INMP441_WS_GPIO_Port GPIOB
#define ADXL345_CS_Pin GPIO_PIN_4
#define ADXL345_CS_GPIO_Port GPIOC
#define INMP441_CK_Pin GPIO_PIN_10
#define INMP441_CK_GPIO_Port GPIOB
#define INMP441_LR_Pin GPIO_PIN_11
#define INMP441_LR_GPIO_Port GPIOB
#define INMP441_SD_Pin GPIO_PIN_15
#define INMP441_SD_GPIO_Port GPIOB
#define NOR_FLASH_CS_Pin GPIO_PIN_14
#define NOR_FLASH_CS_GPIO_Port GPIOB
#define USART1_CONSOLE_TX_Pin GPIO_PIN_6
#define USART1_CONSOLE_TX_GPIO_Port GPIOB
#define USART1_CONSOLE_RX_Pin GPIO_PIN_7
#define USART1_CONSOLE_RX_GPIO_Port GPIOB
#define OLED_SCL_Pin GPIO_PIN_6
#define OLED_SCL_GPIO_Port GPIOD
#define OLED_SDA_Pin GPIO_PIN_7
#define OLED_SDA_GPIO_Port GPIOD
/* USER CODE BEGIN Private defines */

/* USER CODE END Private defines */

#ifdef __cplusplus
}
#endif

#endif /* __MAIN_H */
