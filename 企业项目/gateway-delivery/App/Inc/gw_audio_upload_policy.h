/**
 ******************************************************************************
 * @file    gw_audio_upload_policy.h
 * @brief   音频上传确认与轮询策略接口
 * @details 声明类型、参数及调用接口。提供 ACK 关联检查和服务轮询间隔选择，保持与当前上传状态配合。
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
#ifndef GW_AUDIO_UPLOAD_POLICY_H
#define GW_AUDIO_UPLOAD_POLICY_H

#include "gw_v3_protocol.h"

/* ACK 同时匹配命令、事务、帧序号和包号，迟到 ACK 不推进当前包。 */
static inline uint8_t gw_audio_upload_ack_matches(const gw_v3_ack_t *ack,
    uint8_t waiting, uint8_t end_pending, uint32_t sequence,
    uint32_t capture_id, uint32_t packet, uint32_t total_packets)
{
    return (uint8_t)((ack != NULL) && (waiting != 0u) &&
        (ack->original_command == (end_pending ? GW_V3_CMD_AUDIO_END : GW_V3_CMD_AUDIO_CHUNK)) &&
        (ack->original_sequence == sequence) && (ack->object_id == capture_id) &&
        (ack->packet_seq == (end_pending ? total_packets : packet)) &&
        (ack->ack_type == (end_pending ? 0u : 1u)) &&
        (ack->result_code <= GW_V3_RESULT_DUPLICATE));
}

/* 返回录音发送状态下使用的任务轮询周期。 */
static inline uint32_t gw_audio_upload_poll_ticks(uint8_t active, uint8_t online,
    uint32_t fast_ticks, uint32_t idle_ticks)
{
    uint32_t ticks = (active && online) ? fast_ticks : idle_ticks;
    return ticks ? ticks : 1u;
}

/* 单包停等沿用原周期；窗口模式缩短调度空隙，仍至少阻塞一个 tick。 */
static inline uint32_t gw_audio_upload_window_poll_ticks(uint8_t window,
    uint8_t active, uint8_t online, uint32_t idle_ticks)
{
    return gw_audio_upload_poll_ticks(active, online,
        window > 1u ? 1u : idle_ticks, idle_ticks);
}

#endif
