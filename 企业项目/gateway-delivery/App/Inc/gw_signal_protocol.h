/**
 ******************************************************************************
 * @file    gw_signal_protocol.h
 * @brief   V3 声振摘要编码接口
 * @details 固定 432 B，大端整数和 IEEE754 float；不复用 PCM ACK 状态。
 * @author  机械人的嵌入式之路
 * @date    2026.10.30
 ******************************************************************************
 */
#ifndef GW_SIGNAL_PROTOCOL_H
#define GW_SIGNAL_PROTOCOL_H
#include "gw_audio_dsp.h"
#include "gw_signal_window.h"
#include "gw_fusion_detect.h"
#include <stddef.h>
#define GW_SIGNAL_SCHEMA 2u
#define GW_SIGNAL_PAYLOAD_BYTES 468u
#define GW_SIGNAL_CMD_SUMMARY 0x8017u
#define GW_SIGNAL_CMD_CALIBRATION 0x8018u
/* 初始化 0x8017 载荷并写入频谱摘要，应先于窗口与评分字段编码。 */
int gw_signal_encode_audio(uint8_t *out, size_t capacity,
                           const gw_audio_features_t *audio, uint32_t sent_ms);
/* 在已初始化的 0x8017 载荷中写入对齐窗口及各路有效性。 */
int gw_signal_encode_window(uint8_t *out, size_t capacity, const gw_signal_window_result_t *window);
/* 补写评分、标定及命中位。当前窗口红色提示与锁存状态分开编码。 */
int gw_signal_encode_fusion(uint8_t *out, size_t capacity, const gw_fusion_result_t *fusion);
/* 检查标定请求格式、窗口数及目标启动编号，拒绝发给旧启动实例的命令。 */
uint8_t gw_signal_calibration_decode(const uint8_t *payload, size_t length,
    uint32_t boot_id, uint16_t *windows);
/* 以大端写入 16 位字段，调用者预留 2 B。 */
void gw_signal_put_u16(uint8_t *out, uint16_t value);
/* 以大端写入 32 位字段，调用者预留 4 B。 */
void gw_signal_put_u32(uint8_t *out, uint32_t value);
/* 保留 float 位模式，再按大端写入 4 B。 */
void gw_signal_put_f32(uint8_t *out, float value);
#endif
