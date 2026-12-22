/**
 ******************************************************************************
 * @file    test_audio_window.c
 * @brief   上传窗口主机回归
 * @details 检查发送、确认、重试、暂停和恢复的纯逻辑行为。
 *          使用约束与原有说明：
 *          Execute the supplied unit_tests verbatim; simulator scenarios are a separate executable.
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

#define main audio_window_simulator_main
#include "test_window_sim.c"
#undef main
#include "gw_audio_upload_metrics.h"
int main(void)
{
    gw_audio_stage_t stage = {0};
    unit_tests();
    gw_audio_stage_add(&stage, 0xfffffff0u, 32, 1);
    assert(stage.count == 1 && stage.sum == 48);
    gw_audio_stage_add(&stage, 0, 32, 25000);
    assert(stage.count == 1 && stage.rejected == 1);
    return 0;
}
