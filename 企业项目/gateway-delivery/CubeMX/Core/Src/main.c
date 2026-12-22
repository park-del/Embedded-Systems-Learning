/* USER CODE BEGIN Header */
/**
  ******************************************************************************
  * @file           : main.c
  * @brief          : Main program body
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
/* Includes ------------------------------------------------------------------*/
#include "main.h"
#include "cmsis_os.h"
#include "fsmc.h"

/* Private includes ----------------------------------------------------------*/
/* USER CODE BEGIN Includes */
#include "gw_gateway_app.h"
#include "gw_watchdog.h"
#include <stdio.h>
#include <string.h>

/* USER CODE END Includes */

/* Private typedef -----------------------------------------------------------*/
/* USER CODE BEGIN PTD */

/* USER CODE END PTD */

/* Private define ------------------------------------------------------------*/
/* USER CODE BEGIN PD */
/* USER CODE END PD */

/* Private macro -------------------------------------------------------------*/
/* USER CODE BEGIN PM */

/* USER CODE END PM */

/* Private variables ---------------------------------------------------------*/
I2C_HandleTypeDef hi2c1;

I2S_HandleTypeDef hi2s2;
DMA_HandleTypeDef hdma_spi2_rx;

SPI_HandleTypeDef hspi1;

UART_HandleTypeDef huart1;
UART_HandleTypeDef huart2;

osThreadId defaultTaskHandle;
/* USER CODE BEGIN PV */

/* USER CODE END PV */

/* Private function prototypes -----------------------------------------------*/
void SystemClock_Config(void);
static void MX_GPIO_Init(void);
static void MX_I2C1_Init(void);
static void MX_I2S2_Init(void);
static void MX_SPI1_Init(void);
static void MX_USART1_UART_Init(void);
static void MX_USART2_UART_Init(void);
void StartDefaultTask(void const * argument);

/* USER CODE BEGIN PFP */

/* USER CODE END PFP */

/* Private user code ---------------------------------------------------------*/
/* USER CODE BEGIN 0 */
static void BootConsole_Write(const char *line)
{
  if (line != NULL)
  {
    size_t len = strlen(line);
    (void)HAL_UART_Transmit(&huart1, (uint8_t *)line, (uint16_t)len, 200u);
  }
}

/* 在调度器启动前提供诊断用延时。 */
static void BootDiag_BusyDelayMs(uint32_t ms)
{
  while (ms-- > 0u)
  {
    volatile uint32_t cycles = SystemCoreClock / 5000u;
    if (cycles == 0u)
    {
      cycles = 1u;
    }
    while (cycles-- > 0u)
    {
      __NOP();
    }
  }
}

/* 用指定上下拉读取诊断引脚电平。 */
static uint8_t BootDiag_ReadGpioWithPull(GPIO_TypeDef *port, uint16_t pin, uint32_t pull)
{
  GPIO_InitTypeDef gpio = {0};

  gpio.Pin = pin;
  gpio.Mode = GPIO_MODE_INPUT;
  gpio.Pull = pull;
  gpio.Speed = GPIO_SPEED_FREQ_LOW;
  HAL_GPIO_Init(port, &gpio);
  BootDiag_BusyDelayMs(2u);
  return (uint8_t)HAL_GPIO_ReadPin(port, pin);
}

/* 记录 I²S SD 引脚在不同上下拉条件下的读值。 */
static void BootDiag_ProbeInmp441SdPin(void)
{
  char line[96];
  uint8_t no_pull;
  uint8_t pull_up;
  uint8_t pull_down;

  /*
   * I2S 初始化前暂将 PB15 配为 GPIO 输入，记录无上下拉、上拉、下拉电平。
   * MX_I2S2_Init() 随后将其恢复为 AF5/I2S2_SD；DMA 采集使用复用功能。
   */
  __HAL_RCC_GPIOB_CLK_ENABLE();
  no_pull = BootDiag_ReadGpioWithPull(INMP441_SD_GPIO_Port, INMP441_SD_Pin, GPIO_NOPULL);
  pull_up = BootDiag_ReadGpioWithPull(INMP441_SD_GPIO_Port, INMP441_SD_Pin, GPIO_PULLUP);
  pull_down = BootDiag_ReadGpioWithPull(INMP441_SD_GPIO_Port, INMP441_SD_Pin, GPIO_PULLDOWN);
  g_gateway_inmp441_sd_gpio_np = no_pull;
  g_gateway_inmp441_sd_gpio_pu = pull_up;
  g_gateway_inmp441_sd_gpio_pd = pull_down;

  (void)snprintf(line,
                 sizeof(line),
                 "INMP441 SD GPIO PB15 NP=%u PU=%u PD=%u\r\n",
                 (unsigned)no_pull,
                 (unsigned)pull_up,
                 (unsigned)pull_down);
  BootConsole_Write(line);
}

/* 在启动阶段记录 I²C1 电平及可应答地址。 */
static void BootDiag_PrintI2c1BusAndScan(void)
{
  char line[192];
  char found[80];
  size_t used = 0u;
  GPIO_PinState scl_level;
  GPIO_PinState sda_level;

  /*
   * I2C1 的 PB8=SCL、PB9=SDA 空闲电平由现有 AF_OD 配置直接读取。
   * 不重配引脚，避免改变 I2C 初始化后的总线状态。
   */
  scl_level = HAL_GPIO_ReadPin(GPIOB, GPIO_PIN_8);
  sda_level = HAL_GPIO_ReadPin(GPIOB, GPIO_PIN_9);
  found[0] = '\0';

  for (uint8_t addr = 1u; addr < 0x7Fu; ++addr)
  {
    if (HAL_I2C_IsDeviceReady(&hi2c1, (uint16_t)((uint16_t)addr << 1), 1u, 2u) == HAL_OK)
    {
      int written = snprintf(&found[used], sizeof(found) - used, "%s0x%02X", (used == 0u) ? "" : ",", (unsigned)addr);
      if ((written > 0) && ((size_t)written < (sizeof(found) - used)))
      {
        used += (size_t)written;
      }
    }
  }

  if (used == 0u)
  {
    (void)snprintf(found, sizeof(found), "none");
  }

  (void)snprintf(line,
                 sizeof(line),
                 "I2C1 BUS PB8_SCL=%u PB9_SDA=%u ERR=0x%lX SCAN=%s\r\n",
                 (unsigned)scl_level,
                 (unsigned)sda_level,
                 (unsigned long)HAL_I2C_GetError(&hi2c1),
                 found);
  BootConsole_Write(line);
}

/* 输出 ESP USART2 引脚和 UART 错误状态。 */
static void BootDiag_PrintEspUsart2Pins(void)
{
  char line[112];
  GPIO_PinState tx_level;
  GPIO_PinState rx_level;

  /*
   * USART2 连接 ESP8266：PA2 为 STM32 TX，PA3 为 STM32 RX/ESP TX。
   * UART 空闲态应为高电平。若 PA3 长期为低，说明 ESP8266 TX 线被拉低、
   * 交叉接线错误或模块未正确上电/复位，AT 探测通常会超时。
   */
  tx_level = HAL_GPIO_ReadPin(ESP8266_TX_GPIO_Port, ESP8266_TX_Pin);
  rx_level = HAL_GPIO_ReadPin(ESP8266_RX_GPIO_Port, ESP8266_RX_Pin);

  (void)snprintf(line,
                 sizeof(line),
                 "ESP USART2 GPIO PA2_TX=%u PA3_RX=%u UART_ERR=0x%lX\r\n",
                 (unsigned)tx_level,
                 (unsigned)rx_level,
                 (unsigned long)HAL_UART_GetError(&huart2));
  BootConsole_Write(line);
}

/* 输出 I²S2 格式及寄存器快照，供现场核对。 */
static void BootDiag_PrintI2s2Config(void)
{
  char line[128];
  const char *format = "UNKNOWN";

  if (hi2s2.Init.DataFormat == I2S_DATAFORMAT_16B)
  {
    format = "16B";
  }
  else if (hi2s2.Init.DataFormat == I2S_DATAFORMAT_16B_EXTENDED)
  {
    format = "16B_EXT";
  }
  else if (hi2s2.Init.DataFormat == I2S_DATAFORMAT_24B)
  {
    format = "24B";
  }
  else if (hi2s2.Init.DataFormat == I2S_DATAFORMAT_32B)
  {
    format = "32B";
  }

  /*
   * 打印 I2S2 实际初始化参数和关键寄存器，便于现场确认当前运行的固件
   * 已经切换到 INMP441 常用 HAL 配置：PB12=WS、PB10=BCLK、PB15=SD，
   * 16 kHz 采样、32-bit 声道槽。若串口仍显示旧 FORMAT，说明板上不是最新固件。
   */
  (void)snprintf(line,
                 sizeof(line),
                 "INMP441 I2S2 FORMAT=%s CFGR=0x%04lX I2SPR=0x%04lX\r\n",
                 format,
                 (unsigned long)SPI2->I2SCFGR,
                 (unsigned long)SPI2->I2SPR);
  BootConsole_Write(line);
}

/* USER CODE END 0 */

/**
  * @brief  The application entry point.
  * @retval int
  */
int main(void)
{
  /* USER CODE BEGIN 1 */

  /* USER CODE END 1 */

  /* MCU Configuration--------------------------------------------------------*/

  /* Reset of all peripherals, Initializes the Flash interface and the Systick. */
  HAL_Init();

  /* USER CODE BEGIN Init */
  gw_watchdog_capture_reset_flags();

  /* USER CODE END Init */

  /* Configure the system clock */
  SystemClock_Config();

  /* USER CODE BEGIN SysInit */

  /* USER CODE END SysInit */

  /* Initialize all configured peripherals */
  MX_GPIO_Init();
  MX_I2C1_Init();
  MX_SPI1_Init();
  MX_USART1_UART_Init();
  BootConsole_Write("BOOT AFTER USART1\r\n");
  BootDiag_PrintI2c1BusAndScan();
  MX_USART2_UART_Init();
  BootConsole_Write("BOOT AFTER USART2\r\n");
  BootDiag_PrintEspUsart2Pins();
  BootDiag_ProbeInmp441SdPin();
  BootConsole_Write("BOOT BEFORE I2S2\r\n");
  MX_I2S2_Init();
  BootConsole_Write("BOOT AFTER I2S2\r\n");
  BootDiag_PrintI2s2Config();
  MX_FSMC_Init();
  BootConsole_Write("BOOT AFTER FSMC SRAM\r\n");
  /* USER CODE BEGIN 2 */
  /*
   * 上电早期自检：在启动 FreeRTOS 前连续输出串口日志并闪烁探索者板载
   * PF9/PF10 指示灯。该诊断点不依赖任务调度、OLED 或 ESP8266，用于区分
   * “固件未运行”和“USART1 调试链路异常”。
   */
  __HAL_RCC_GPIOF_CLK_ENABLE();
  GPIO_InitTypeDef boot_led_gpio = {0};
  boot_led_gpio.Pin = GPIO_PIN_9 | GPIO_PIN_10;
  boot_led_gpio.Mode = GPIO_MODE_OUTPUT_PP;
  boot_led_gpio.Pull = GPIO_NOPULL;
  boot_led_gpio.Speed = GPIO_SPEED_FREQ_LOW;
  HAL_GPIO_Init(GPIOF, &boot_led_gpio);
  for (uint32_t boot_diag_index = 0u; boot_diag_index < 5u; ++boot_diag_index)
  {
    char boot_line[32];
    HAL_GPIO_WritePin(GPIOF, GPIO_PIN_9 | GPIO_PIN_10, GPIO_PIN_RESET);
    (void)snprintf(boot_line, sizeof(boot_line), "MAIN BEFORE RTOS %lu\r\n", (unsigned long)boot_diag_index);
    BootConsole_Write(boot_line);
    BootDiag_BusyDelayMs(120u);
    HAL_GPIO_WritePin(GPIOF, GPIO_PIN_9 | GPIO_PIN_10, GPIO_PIN_SET);
    BootDiag_BusyDelayMs(120u);
  }
  BootConsole_Write("BOOT CREATE RTOS TASK\r\n");

  /* USER CODE END 2 */

  /* USER CODE BEGIN RTOS_MUTEX */
  /* add mutexes, ... */
  /* USER CODE END RTOS_MUTEX */

  /* USER CODE BEGIN RTOS_SEMAPHORES */
  /* add semaphores, ... */
  /* USER CODE END RTOS_SEMAPHORES */

  /* USER CODE BEGIN RTOS_TIMERS */
  /* start timers, add new ones, ... */
  /* USER CODE END RTOS_TIMERS */

  /* USER CODE BEGIN RTOS_QUEUES */
  /* add queues, ... */
  /* USER CODE END RTOS_QUEUES */

  /* Create the thread(s) */
  /* definition and creation of defaultTask */
  osThreadDef(defaultTask, StartDefaultTask, osPriorityNormal, 0, 1024);
  defaultTaskHandle = osThreadCreate(osThread(defaultTask), NULL);
  /* USER CODE BEGIN RTOS_THREADS_POST */
  BootConsole_Write((defaultTaskHandle != NULL) ? "BOOT TASK CREATED\r\n" : "BOOT TASK CREATE FAIL\r\n");
  /* USER CODE END RTOS_THREADS_POST */

  /* USER CODE BEGIN RTOS_THREADS */
  /* add threads, ... */
  /* USER CODE END RTOS_THREADS */

  /* Start scheduler */
  osKernelStart();

  /* We should never get here as control is now taken by the scheduler */
  /* Infinite loop */
  /* USER CODE BEGIN WHILE */
  while (1)
  {
    /* USER CODE END WHILE */

    /* USER CODE BEGIN 3 */
  }
  /* USER CODE END 3 */
}

/**
  * @brief System Clock Configuration
  * @retval None
  */
void SystemClock_Config(void)
{
  RCC_OscInitTypeDef RCC_OscInitStruct = {0};
  RCC_ClkInitTypeDef RCC_ClkInitStruct = {0};

  /** Configure the main internal regulator output voltage
  */
  __HAL_RCC_PWR_CLK_ENABLE();
  __HAL_PWR_VOLTAGESCALING_CONFIG(PWR_REGULATOR_VOLTAGE_SCALE1);

  /** Initializes the RCC Oscillators according to the specified parameters
  * in the RCC_OscInitTypeDef structure.
  */
  RCC_OscInitStruct.OscillatorType = RCC_OSCILLATORTYPE_HSE;
  RCC_OscInitStruct.HSEState = RCC_HSE_ON;
  RCC_OscInitStruct.PLL.PLLState = RCC_PLL_ON;
  RCC_OscInitStruct.PLL.PLLSource = RCC_PLLSOURCE_HSE;
  RCC_OscInitStruct.PLL.PLLM = 8;
  RCC_OscInitStruct.PLL.PLLN = 336;
  RCC_OscInitStruct.PLL.PLLP = RCC_PLLP_DIV2;
  RCC_OscInitStruct.PLL.PLLQ = 7;
  if (HAL_RCC_OscConfig(&RCC_OscInitStruct) != HAL_OK)
  {
    Error_Handler();
  }

  /** Initializes the CPU, AHB and APB buses clocks
  */
  RCC_ClkInitStruct.ClockType = RCC_CLOCKTYPE_HCLK|RCC_CLOCKTYPE_SYSCLK
                              |RCC_CLOCKTYPE_PCLK1|RCC_CLOCKTYPE_PCLK2;
  RCC_ClkInitStruct.SYSCLKSource = RCC_SYSCLKSOURCE_PLLCLK;
  RCC_ClkInitStruct.AHBCLKDivider = RCC_SYSCLK_DIV1;
  RCC_ClkInitStruct.APB1CLKDivider = RCC_HCLK_DIV4;
  RCC_ClkInitStruct.APB2CLKDivider = RCC_HCLK_DIV2;

  if (HAL_RCC_ClockConfig(&RCC_ClkInitStruct, FLASH_LATENCY_5) != HAL_OK)
  {
    Error_Handler();
  }
}

/**
  * @brief I2S2 Initialization Function
  * @param None
  * @retval None
  */
static void MX_I2S2_Init(void)
{
  RCC_PeriphCLKInitTypeDef PeriphClkInitStruct = {0};

  /* USER CODE BEGIN I2S2_Init 0 */

  /* USER CODE END I2S2_Init 0 */

  /* USER CODE BEGIN I2S2_Init 1 */

  /* USER CODE END I2S2_Init 1 */
  /*
   * I2S2 使用 PLLI2S 作为音频时钟。INMP441 第一版目标采样率为 16 kHz，
   * 配合 32-bit 左右声道槽时 BCLK 约为 16k * 32 * 2 = 1.024 MHz。
   * 这里设置 VCOI2S=256 MHz、I2S clock=51.2 MHz，即 HSE/PLLM(8)=1 MHz，
   * PLLI2SN=256、PLLI2SR=5。若后续在 CubeMX 中调整时钟树，这里必须同步。
   */
  PeriphClkInitStruct.PeriphClockSelection = RCC_PERIPHCLK_I2S;
  PeriphClkInitStruct.PLLI2S.PLLI2SN = 256;
  PeriphClkInitStruct.PLLI2S.PLLI2SR = 5;
  if (HAL_RCCEx_PeriphCLKConfig(&PeriphClkInitStruct) != HAL_OK)
  {
    Error_Handler();
  }

  /*
   * INMP441 使用标准 Philips I2S：MCU 作为主机输出 BCLK/WS，麦克风在 SD
   * 返回音频数据。INMP441 的有效音频为 24-bit，通常放在 32-bit 声道槽内；
   * 因此这里使用 I2S_DATAFORMAT_32B，而不是把 24-bit 数据截成 16-bit
   * 扩展模式。驱动层会按两个 16-bit halfword 合成 32-bit 原始槽并提取
   * 高 24-bit 数据，最后换算为 PCM16 RMS 供 Web 显示 dBFS。
   *
   * L/R 由 PB11 输出低电平，选择左声道，避免 L/R 悬空导致声道槽不确定。
   * 当前固定 16 kHz 采样率；若后续提高采样率，需要同步核算 DMA 缓冲、
   * 串口/MQTT 带宽和 PC 保存速率。
   */
  hi2s2.Instance = SPI2;
  hi2s2.Init.Mode = I2S_MODE_MASTER_RX;
  hi2s2.Init.Standard = I2S_STANDARD_PHILIPS;
  hi2s2.Init.DataFormat = I2S_DATAFORMAT_32B;
  hi2s2.Init.MCLKOutput = I2S_MCLKOUTPUT_DISABLE;
  hi2s2.Init.AudioFreq = I2S_AUDIOFREQ_16K;
  hi2s2.Init.CPOL = I2S_CPOL_LOW;
  hi2s2.Init.ClockSource = I2S_CLOCK_PLL;
  hi2s2.Init.FullDuplexMode = I2S_FULLDUPLEXMODE_DISABLE;
  if (HAL_I2S_Init(&hi2s2) != HAL_OK)
  {
    Error_Handler();
  }
  /* USER CODE BEGIN I2S2_Init 2 */

  /* USER CODE END I2S2_Init 2 */

}

/**
  * @brief SPI1 Initialization Function
  * @param None
  * @retval None
  */
static void MX_SPI1_Init(void)
{

  /* USER CODE BEGIN SPI1_Init 0 */

  /* USER CODE END SPI1_Init 0 */

  /* USER CODE BEGIN SPI1_Init 1 */

  /* USER CODE END SPI1_Init 1 */
  hspi1.Instance = SPI1;
  hspi1.Init.Mode = SPI_MODE_MASTER;
  hspi1.Init.Direction = SPI_DIRECTION_2LINES;
  hspi1.Init.DataSize = SPI_DATASIZE_8BIT;
  hspi1.Init.CLKPolarity = SPI_POLARITY_HIGH;
  hspi1.Init.CLKPhase = SPI_PHASE_2EDGE;
  hspi1.Init.NSS = SPI_NSS_SOFT;
  hspi1.Init.BaudRatePrescaler = SPI_BAUDRATEPRESCALER_32;
  hspi1.Init.FirstBit = SPI_FIRSTBIT_MSB;
  hspi1.Init.TIMode = SPI_TIMODE_DISABLE;
  hspi1.Init.CRCCalculation = SPI_CRCCALCULATION_DISABLE;
  hspi1.Init.CRCPolynomial = 10;
  if (HAL_SPI_Init(&hspi1) != HAL_OK)
  {
    Error_Handler();
  }
  /* USER CODE BEGIN SPI1_Init 2 */

  /* USER CODE END SPI1_Init 2 */

}

/**
  * @brief I2C1 Initialization Function
  * @param None
  * @retval None
  */
static void MX_I2C1_Init(void)
{

  /* USER CODE BEGIN I2C1_Init 0 */

  /* USER CODE END I2C1_Init 0 */

  /* USER CODE BEGIN I2C1_Init 1 */

  /* USER CODE END I2C1_Init 1 */
  hi2c1.Instance = I2C1;
  hi2c1.Init.ClockSpeed = 100000;
  hi2c1.Init.DutyCycle = I2C_DUTYCYCLE_2;
  hi2c1.Init.OwnAddress1 = 0;
  hi2c1.Init.AddressingMode = I2C_ADDRESSINGMODE_7BIT;
  hi2c1.Init.DualAddressMode = I2C_DUALADDRESS_DISABLE;
  hi2c1.Init.OwnAddress2 = 0;
  hi2c1.Init.GeneralCallMode = I2C_GENERALCALL_DISABLE;
  hi2c1.Init.NoStretchMode = I2C_NOSTRETCH_DISABLE;
  if (HAL_I2C_Init(&hi2c1) != HAL_OK)
  {
    Error_Handler();
  }
  /* USER CODE BEGIN I2C1_Init 2 */

  /* USER CODE END I2C1_Init 2 */

}

/**
  * @brief USART1 Initialization Function
  * @param None
  * @retval None
  */
static void MX_USART1_UART_Init(void)
{

  /* USER CODE BEGIN USART1_Init 0 */

  /* USER CODE END USART1_Init 0 */

  /* USER CODE BEGIN USART1_Init 1 */

  /* USER CODE END USART1_Init 1 */
  huart1.Instance = USART1;
  huart1.Init.BaudRate = 115200;
  huart1.Init.WordLength = UART_WORDLENGTH_8B;
  huart1.Init.StopBits = UART_STOPBITS_1;
  huart1.Init.Parity = UART_PARITY_NONE;
  huart1.Init.Mode = UART_MODE_TX_RX;
  huart1.Init.HwFlowCtl = UART_HWCONTROL_NONE;
  huart1.Init.OverSampling = UART_OVERSAMPLING_16;
  if (HAL_UART_Init(&huart1) != HAL_OK)
  {
    Error_Handler();
  }
  /* USER CODE BEGIN USART1_Init 2 */

  /* USER CODE END USART1_Init 2 */

}

/**
  * @brief USART2 Initialization Function
  * @param None
  * @retval None
  */
static void MX_USART2_UART_Init(void)
{

  /* USER CODE BEGIN USART2_Init 0 */

  /* USER CODE END USART2_Init 0 */

  /* USER CODE BEGIN USART2_Init 1 */

  /* USER CODE END USART2_Init 1 */
  huart2.Instance = USART2;
  huart2.Init.BaudRate = 115200;
  huart2.Init.WordLength = UART_WORDLENGTH_8B;
  huart2.Init.StopBits = UART_STOPBITS_1;
  huart2.Init.Parity = UART_PARITY_NONE;
  huart2.Init.Mode = UART_MODE_TX_RX;
  huart2.Init.HwFlowCtl = UART_HWCONTROL_NONE;
  huart2.Init.OverSampling = UART_OVERSAMPLING_16;
  if (HAL_UART_Init(&huart2) != HAL_OK)
  {
    Error_Handler();
  }
  /* USER CODE BEGIN USART2_Init 2 */

  /* USER CODE END USART2_Init 2 */

}

/**
  * @brief GPIO Initialization Function
  * @param None
  * @retval None
  */
static void MX_GPIO_Init(void)
{
  GPIO_InitTypeDef GPIO_InitStruct = {0};

  /* GPIO Ports Clock Enable */
  __HAL_RCC_GPIOH_CLK_ENABLE();
  __HAL_RCC_GPIOA_CLK_ENABLE();
  __HAL_RCC_GPIOC_CLK_ENABLE();
  __HAL_RCC_GPIOG_CLK_ENABLE();
  __HAL_RCC_GPIOB_CLK_ENABLE();
  __HAL_RCC_GPIOD_CLK_ENABLE();

  /*Configure GPIO pin Output Level */
  HAL_GPIO_WritePin(ADXL345_CS_GPIO_Port, ADXL345_CS_Pin, GPIO_PIN_SET);

  /* Release the active-low ESP reset before enabling its open-drain output. */
  HAL_GPIO_WritePin(ESP8266_RST_GPIO_Port, ESP8266_RST_Pin, GPIO_PIN_SET);
  GPIO_InitStruct.Pin = ESP8266_RST_Pin;
  GPIO_InitStruct.Mode = GPIO_MODE_OUTPUT_OD;
  GPIO_InitStruct.Pull = GPIO_PULLUP;
  GPIO_InitStruct.Speed = GPIO_SPEED_FREQ_LOW;
  HAL_GPIO_Init(ESP8266_RST_GPIO_Port, &GPIO_InitStruct);

  /*Configure GPIO pin Output Level */
  HAL_GPIO_WritePin(INMP441_LR_GPIO_Port, INMP441_LR_Pin, GPIO_PIN_RESET);

  /*Configure GPIO pin Output Level */
  HAL_GPIO_WritePin(GPIOD, OLED_SCL_Pin|OLED_SDA_Pin, GPIO_PIN_SET);

  /*Configure GPIO pin : ADXL345_CS_Pin */
  GPIO_InitStruct.Pin = ADXL345_CS_Pin;
  GPIO_InitStruct.Mode = GPIO_MODE_OUTPUT_PP;
  GPIO_InitStruct.Pull = GPIO_NOPULL;
  GPIO_InitStruct.Speed = GPIO_SPEED_FREQ_HIGH;
  HAL_GPIO_Init(ADXL345_CS_GPIO_Port, &GPIO_InitStruct);

  /*
   * 参考 embeddedalpha/INMP441_Driver，L/R 脚由 MCU 输出控制。
   * 这里 PB11 输出低电平选择左声道，避免 L/R 悬空造成声道槽不确定。
   */
  GPIO_InitStruct.Pin = INMP441_LR_Pin;
  GPIO_InitStruct.Mode = GPIO_MODE_OUTPUT_PP;
  GPIO_InitStruct.Pull = GPIO_NOPULL;
  GPIO_InitStruct.Speed = GPIO_SPEED_FREQ_HIGH;
  HAL_GPIO_Init(INMP441_LR_GPIO_Port, &GPIO_InitStruct);

  /*Configure GPIO pin : DHT11_DQ_Pin */
  GPIO_InitStruct.Pin = DHT11_DQ_Pin;
  GPIO_InitStruct.Mode = GPIO_MODE_INPUT;
  GPIO_InitStruct.Pull = GPIO_PULLUP;
  HAL_GPIO_Init(DHT11_DQ_GPIO_Port, &GPIO_InitStruct);

  /*Configure GPIO pins : OLED_SCL_Pin OLED_SDA_Pin */
  GPIO_InitStruct.Pin = OLED_SCL_Pin|OLED_SDA_Pin;
  GPIO_InitStruct.Mode = GPIO_MODE_OUTPUT_OD;
  GPIO_InitStruct.Pull = GPIO_PULLUP;
  GPIO_InitStruct.Speed = GPIO_SPEED_FREQ_HIGH;
  HAL_GPIO_Init(GPIOD, &GPIO_InitStruct);

}

/* USER CODE BEGIN 4 */

/* USER CODE END 4 */

/* USER CODE BEGIN Header_StartDefaultTask */
/**
  * @brief  Function implementing the defaultTask thread.
  * @param  argument: Not used
  * @retval None
  */
/* USER CODE END Header_StartDefaultTask */
void StartDefaultTask(void const * argument)
{
  /* USER CODE BEGIN 5 */
  /* Project-owned application code starts here so CubeMX regeneration keeps
     peripheral initialization and RTOS setup separate from business logic. */
  (void)argument;
  /* App 入口
   * main 初始化外设并启动调度器，StartDefaultTask 随后建立网关运行资源。
   * 入参是已初始化的 I²C1、USART1、USART2 和 I²S2 句柄地址。
   * 任务和队列的创建集中在 App/Core/gw_gateway_app.c。
   */
  gw_gateway_app_run(&hi2c1, &huart1, &huart2, &hi2s2);
  /* USER CODE END 5 */
}

/**
  * @brief  This function is executed in case of error occurrence.
  * @retval None
  */
void Error_Handler(void)
{
  /* USER CODE BEGIN Error_Handler_Debug */
  /* User can add his own implementation to report the HAL error return state */
  __disable_irq();
  while (1)
  {
  }
  /* USER CODE END Error_Handler_Debug */
}

#ifdef  USE_FULL_ASSERT
/**
  * @brief  Reports the name of the source file and the source line number
  *         where the assert_param error has occurred.
  * @param  file: pointer to the source file name
  * @param  line: assert_param error line source number
  * @retval None
  */
void assert_failed(uint8_t *file, uint32_t line)
{
  /* USER CODE BEGIN 6 */
  /* User can add his own implementation to report the file name and line number,
     ex: printf("Wrong parameters value: file %s on line %d\r\n", file, line) */
  /* USER CODE END 6 */
}
#endif /* USE_FULL_ASSERT */
