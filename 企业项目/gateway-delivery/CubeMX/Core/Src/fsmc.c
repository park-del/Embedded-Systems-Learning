#include "fsmc.h"

SRAM_HandleTypeDef hsram3;

/* FSMC 只初始化一次，防止 HAL 重复调用 MSP 时反复改写总线 GPIO。 */
static uint32_t s_fsmc_initialized;

void MX_FSMC_Init(void)
{
  FSMC_NORSRAM_TimingTypeDef timing = {0};

  /*
   * 探索者板载 1 MiB、16-bit 异步 SRAM 使用 NE3。时序 2/8 来自本板
   * CubeMX/官方例程的异步 SRAM 配置；首次接入只启用普通读写，不启用突发、
   * WAIT 或扩展写时序，避免引入尚未验证的高速模式。
   */
  hsram3.Instance = FSMC_NORSRAM_DEVICE;
  hsram3.Extended = FSMC_NORSRAM_EXTENDED_DEVICE;
  hsram3.Init.NSBank = FSMC_NORSRAM_BANK3;
  hsram3.Init.DataAddressMux = FSMC_DATA_ADDRESS_MUX_DISABLE;
  hsram3.Init.MemoryType = FSMC_MEMORY_TYPE_SRAM;
  hsram3.Init.MemoryDataWidth = FSMC_NORSRAM_MEM_BUS_WIDTH_16;
  hsram3.Init.BurstAccessMode = FSMC_BURST_ACCESS_MODE_DISABLE;
  hsram3.Init.WaitSignalPolarity = FSMC_WAIT_SIGNAL_POLARITY_LOW;
  hsram3.Init.WrapMode = FSMC_WRAP_MODE_DISABLE;
  hsram3.Init.WaitSignalActive = FSMC_WAIT_TIMING_BEFORE_WS;
  hsram3.Init.WriteOperation = FSMC_WRITE_OPERATION_ENABLE;
  hsram3.Init.WaitSignal = FSMC_WAIT_SIGNAL_DISABLE;
  hsram3.Init.ExtendedMode = FSMC_EXTENDED_MODE_DISABLE;
  hsram3.Init.AsynchronousWait = FSMC_ASYNCHRONOUS_WAIT_DISABLE;
  hsram3.Init.WriteBurst = FSMC_WRITE_BURST_DISABLE;
  hsram3.Init.PageSize = FSMC_PAGE_SIZE_NONE;

  /*
   * 板载异步 SRAM 在 168 MHz HCLK 下使用 ADDSET=0/DATAST=8 时，连续写入
   * 伪随机数据曾出现相邻地址首字被后一字覆盖。这里增加地址建立、数据保持和
   * 总线时序采用探索者官方 SRAM 驱动的 ADDSET=2/DATAST=8；业务数据统一
   * 按字节地址访问，避免把 16 位总线宽度误当成 C 结构体存储格式。
   */
  timing.AddressSetupTime = 2;
  timing.AddressHoldTime = 0;
  timing.DataSetupTime = 8;
  timing.BusTurnAroundDuration = 0;
  /* 非突发异步模式不使用 CLKDivision/DataLatency，填入 HAL 允许的最小值。 */
  timing.CLKDivision = 2;
  timing.DataLatency = 2;
  timing.AccessMode = FSMC_ACCESS_MODE_A;

  if (HAL_SRAM_Init(&hsram3, &timing, &timing) != HAL_OK)
  {
    Error_Handler();
  }
}

void HAL_SRAM_MspInit(SRAM_HandleTypeDef *sram_handle)
{
  GPIO_InitTypeDef gpio = {0};

  if ((sram_handle == NULL) || (s_fsmc_initialized != 0u))
  {
    return;
  }
  s_fsmc_initialized = 1u;

  __HAL_RCC_FSMC_CLK_ENABLE();
  __HAL_RCC_GPIOD_CLK_ENABLE();
  __HAL_RCC_GPIOE_CLK_ENABLE();
  __HAL_RCC_GPIOF_CLK_ENABLE();
  __HAL_RCC_GPIOG_CLK_ENABLE();

  gpio.Mode = GPIO_MODE_AF_PP;
  /* 与探索者 F407 官方 SRAM 驱动保持一致，降低长并行总线振铃。 */
  gpio.Pull = GPIO_PULLUP;
  gpio.Speed = GPIO_SPEED_FREQ_HIGH;
  gpio.Alternate = GPIO_AF12_FSMC;

  /* PF0..PF5、PF12..PF15：A0..A9。 */
  gpio.Pin = GPIO_PIN_0 | GPIO_PIN_1 | GPIO_PIN_2 | GPIO_PIN_3 |
             GPIO_PIN_4 | GPIO_PIN_5 | GPIO_PIN_12 | GPIO_PIN_13 |
             GPIO_PIN_14 | GPIO_PIN_15;
  HAL_GPIO_Init(GPIOF, &gpio);

  /* PG0..PG5：A10..A15；PG10：NE3 片选。 */
  gpio.Pin = GPIO_PIN_0 | GPIO_PIN_1 | GPIO_PIN_2 | GPIO_PIN_3 |
             GPIO_PIN_4 | GPIO_PIN_5 | GPIO_PIN_10;
  HAL_GPIO_Init(GPIOG, &gpio);

  /* PE7..PE15：D4..D12；PE0/PE1：NBL0/NBL1。 */
  gpio.Pin = GPIO_PIN_0 | GPIO_PIN_1 | GPIO_PIN_7 | GPIO_PIN_8 |
             GPIO_PIN_9 | GPIO_PIN_10 | GPIO_PIN_11 | GPIO_PIN_12 |
             GPIO_PIN_13 | GPIO_PIN_14 | GPIO_PIN_15;
  HAL_GPIO_Init(GPIOE, &gpio);

  /* PD0/1、PD8..PD10、PD14/15：数据；PD11..13：地址；PD4/5：NOE/NWE。 */
  gpio.Pin = GPIO_PIN_0 | GPIO_PIN_1 | GPIO_PIN_4 | GPIO_PIN_5 |
             GPIO_PIN_8 | GPIO_PIN_9 | GPIO_PIN_10 | GPIO_PIN_11 |
             GPIO_PIN_12 | GPIO_PIN_13 | GPIO_PIN_14 | GPIO_PIN_15;
  HAL_GPIO_Init(GPIOD, &gpio);
}

void HAL_SRAM_MspDeInit(SRAM_HandleTypeDef *sram_handle)
{
  if ((sram_handle == NULL) || (s_fsmc_initialized == 0u))
  {
    return;
  }
  s_fsmc_initialized = 0u;

  __HAL_RCC_FSMC_CLK_DISABLE();
  HAL_GPIO_DeInit(GPIOF, GPIO_PIN_0 | GPIO_PIN_1 | GPIO_PIN_2 | GPIO_PIN_3 |
                         GPIO_PIN_4 | GPIO_PIN_5 | GPIO_PIN_12 | GPIO_PIN_13 |
                         GPIO_PIN_14 | GPIO_PIN_15);
  HAL_GPIO_DeInit(GPIOG, GPIO_PIN_0 | GPIO_PIN_1 | GPIO_PIN_2 | GPIO_PIN_3 |
                         GPIO_PIN_4 | GPIO_PIN_5 | GPIO_PIN_10);
  HAL_GPIO_DeInit(GPIOE, GPIO_PIN_0 | GPIO_PIN_1 | GPIO_PIN_7 | GPIO_PIN_8 |
                         GPIO_PIN_9 | GPIO_PIN_10 | GPIO_PIN_11 | GPIO_PIN_12 |
                         GPIO_PIN_13 | GPIO_PIN_14 | GPIO_PIN_15);
  HAL_GPIO_DeInit(GPIOD, GPIO_PIN_0 | GPIO_PIN_1 | GPIO_PIN_4 | GPIO_PIN_5 |
                         GPIO_PIN_8 | GPIO_PIN_9 | GPIO_PIN_10 | GPIO_PIN_11 |
                         GPIO_PIN_12 | GPIO_PIN_13 | GPIO_PIN_14 | GPIO_PIN_15);
}
