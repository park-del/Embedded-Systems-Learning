/**
 ******************************************************************************
 * @file    gw_assert.c
 * @brief   断言处理与错误回调
 * @details 保存断言处理入口，组织文件名、行号及失败表达式的报告。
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
#include "gw_assert.h"

#include <stdlib.h>

/* 断言处理不可恢复的编程错误；传感器断线、CRC 错误走运行故障路径。
 * 可注册 hook 记录文件和行号；hook 返回后调用 abort()。
 */

static gw_assert_handler_t s_handler;

/* 注册断言失败处理回调。 */
void gw_assert_set_handler(gw_assert_handler_t handler)
{
    s_handler = handler;
}

/* 把失败表达式和位置交给已注册的断言处理器。 */
void gw_assert_fail(const char *expression, const char *file, int line)
{
    if (s_handler != 0) {
        /* hook 只负责记录现场，不能吞掉断言失败。 */
        s_handler(expression, file, line);
    }

    abort();
}

