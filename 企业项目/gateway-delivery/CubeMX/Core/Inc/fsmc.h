#ifndef __FSMC_H
#define __FSMC_H

#ifdef __cplusplus
extern "C" {
#endif

#include "main.h"

/*
 * 板载异步 SRAM 连接到 FSMC Bank1 NE3，外部地址从 0x68000000 开始。
 * 该句柄仅负责总线时序初始化；上层的地址检查、自检与数据管理位于
 * bsp_ext_sram 模块，禁止业务代码直接绕过 BSP 操作裸地址。
 */
extern SRAM_HandleTypeDef hsram3;

void MX_FSMC_Init(void);

#ifdef __cplusplus
}
#endif

#endif
