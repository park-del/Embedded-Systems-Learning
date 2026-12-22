/**
 ******************************************************************************
 * @file    gw_assert.h
 * @brief   断言处理与错误回调接口
 * @details 声明类型、参数及调用接口。保存断言处理入口，组织文件名、行号及失败表达式的报告。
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
#ifndef GW_ASSERT_H
#define GW_ASSERT_H

/* 项目断言 hook，仅处理不可恢复的编程错误。
 * 可恢复的硬件、协议和外部输入失败返回 gw_status_t。
 */

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 断言终止前可选的平台 hook。
 */
typedef void (*gw_assert_handler_t)(const char *expression, const char *file, int line);

/** @brief 注册或清除平台断言处理函数。 */
void gw_assert_set_handler(gw_assert_handler_t handler);

/** @brief 上报断言失败并进入平台 fail-stop 路径。 */
void gw_assert_fail(const char *expression, const char *file, int line);

/**
 * @brief 校验内部不变量。
 *
 * 不要将该宏用于畸形帧、传感器断线、队列超时等可预期运行故障。
 */
#define GW_ASSERT(expression) \
    do { \
        if (!(expression)) { \
            gw_assert_fail(#expression, __FILE__, __LINE__); \
        } \
    } while (0)

#ifdef __cplusplus
}
#endif

#endif

