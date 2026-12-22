/**
 ******************************************************************************
 * @file    gw_log.h
 * @brief   分级日志输出接口
 * @details 声明类型、参数及调用接口。维护日志输出回调，按级别格式化消息并交给配置的接收端。
 *          使用约束与原有说明：
 *          与传输通道无关的轻量日志门面。
 *          sink 回调由平台层绑定输出目标；本模块本身不持久化记录。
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
#ifndef GW_LOG_H
#define GW_LOG_H



#include <stdarg.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum
{
    GW_LOG_ERROR = 0,
    GW_LOG_WARN = 1,
    GW_LOG_INFO = 2,
    GW_LOG_DEBUG = 3
} gw_log_level_t;

/**
 * @brief 日志输出回调。
 * @param level 日志等级。
 * @param message NUL 结尾的格式化文本，仅在回调执行期间有效。
 * @param context 调用方注册的 sink 上下文。
 */
typedef void (*gw_log_sink_t)(gw_log_level_t level, const char *message, void *context);

/**
 * @brief 注册或清除当前日志 sink。
 *
 * 传入 NULL 表示关闭日志输出。该函数不分配内存，可在平台早期初始化阶段调用。
 */
void gw_log_set_sink(gw_log_sink_t sink, void *context);

/** @brief 格式化并通过当前 sink 输出一行日志。 */
void gw_log_write(gw_log_level_t level, const char *format, ...);

/** @brief va_list 版本，供平台适配层或二次封装使用。 */
void gw_log_vwrite(gw_log_level_t level, const char *format, va_list args);

#define GW_LOGE(...) gw_log_write(GW_LOG_ERROR, __VA_ARGS__)
#define GW_LOGW(...) gw_log_write(GW_LOG_WARN, __VA_ARGS__)
#define GW_LOGI(...) gw_log_write(GW_LOG_INFO, __VA_ARGS__)
#define GW_LOGD(...) gw_log_write(GW_LOG_DEBUG, __VA_ARGS__)

#ifdef __cplusplus
}
#endif

#endif

