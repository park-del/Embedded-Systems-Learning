/**
 ******************************************************************************
 * @file    gw_log.c
 * @brief   分级日志输出
 * @details 维护日志输出回调，按级别格式化消息并交给配置的接收端。
 *          使用约束与原有说明：
 *          与具体输出通道解耦的轻量日志实现。
 *          使用固定栈缓冲，不依赖 malloc/free；未注册 sink 时丢弃日志。
 *          UART/SWO/RTT 初始化前可调用；截断后的输出仍以 NUL 结尾。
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
#include "gw_log.h"

#include "gw_config.h"

#include <stdio.h>



static gw_log_sink_t s_sink;
static void *s_sink_context;

/* 把日志级别映射为串口文本使用的简称。 */
static const char *gw_log_level_name(gw_log_level_t level)
{
    switch (level) {
    case GW_LOG_ERROR:
        return "ERROR";
    case GW_LOG_WARN:
        return "WARN";
    case GW_LOG_INFO:
        return "INFO";
    case GW_LOG_DEBUG:
        return "DEBUG";
    default:
        /* 非法枚举值映射到可打印的兜底前缀。 */
        return "UNKNOWN";
    }
}

/* 配置日志输出回调。 */
void gw_log_set_sink(gw_log_sink_t sink, void *context)
{
    s_sink = sink;
    s_sink_context = context;
}

/* 格式化可变参数日志，再交给已配置的输出端。 */
void gw_log_vwrite(gw_log_level_t level, const char *format, va_list args)
{
    char line[GW_LOG_LINE_MAX_BYTES];

    if (format == 0) {
        format = "";
    }

    /* snprintf/vsnprintf 限制写入长度，日志内容过长时截断而不是越界。 */
    int prefix = snprintf(line, sizeof(line), "[%s] ", gw_log_level_name(level));
    if (prefix < 0) {
        return;
    }

    size_t offset = (prefix < (int)sizeof(line)) ? (size_t)prefix : (sizeof(line) - 1u);
    (void)vsnprintf(&line[offset], sizeof(line) - offset, format, args);
    line[sizeof(line) - 1u] = '\0';

    if (s_sink != 0) {
        s_sink(level, line, s_sink_context);
    }
}

/* 接收可变参数并转交统一日志格式化路径。 */
void gw_log_write(gw_log_level_t level, const char *format, ...)
{
    va_list args;

    va_start(args, format);
    gw_log_vwrite(level, format, args);
    va_end(args);
}

