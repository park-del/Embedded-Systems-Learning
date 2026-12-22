/**
 ******************************************************************************
 * @file    storage_scan_reference.c
 * @brief   存储扫描对照实现
 * @details 通过独立符号编译原扫描配置，供主机用例比较查询结果与工作量。
 *          使用约束与原有说明：
 *          Compile the same module with the previous full-slot scan path and separate symbols.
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

#undef GW_STORAGE_COMPACT_SCAN
#define GW_STORAGE_COMPACT_SCAN 0
#define gw_offline_store_bind reference_bind
#define gw_offline_store_init reference_init
#define gw_offline_store_set_progress reference_set_progress
#define gw_offline_store_append reference_append
#define gw_offline_store_append_fault reference_append_fault
#define gw_offline_store_latest_fault reference_latest_fault
#define gw_offline_store_peek reference_peek
#define gw_offline_store_peek_step reference_peek_step
#define gw_offline_store_find reference_find
#define gw_offline_store_confirm reference_confirm
#define gw_offline_store_confirm_through reference_confirm_through
#define gw_offline_store_pending reference_pending
#define gw_offline_store_overwritten reference_overwritten
#define gw_offline_store_free_bytes reference_free_bytes
#define gw_offline_store_get_scan_metrics reference_metrics
#include "../../App/Core/gw_offline_store.c"
