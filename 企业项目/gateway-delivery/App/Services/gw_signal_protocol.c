/**
 ******************************************************************************
 * @file    gw_signal_protocol.c
 * @brief   低频声振特征的固定格式编码
 * @details 64 组压缩频点携带实际 bin，频带统计来自完整 257 bin。
 * @author  机械人的嵌入式之路
 * @date    2026.10.30
 ******************************************************************************
 */
#include "gw_signal_protocol.h"
#include "gw_v3_protocol.h"
#include "gw_config.h"
#include <string.h>
/* 以大端写入 16 位字段，调用者预留 2 B。 */
void gw_signal_put_u16(uint8_t *p, uint16_t v) { p[0]=(uint8_t)(v>>8);p[1]=(uint8_t)v; }
/* 以大端写入 32 位字段，调用者预留 4 B。 */
void gw_signal_put_u32(uint8_t *p, uint32_t v) { p[0]=(uint8_t)(v>>24);p[1]=(uint8_t)(v>>16);p[2]=(uint8_t)(v>>8);p[3]=(uint8_t)v; }
/* 保留 float 位模式，再按大端写入 4 B。 */
void gw_signal_put_f32(uint8_t *p, float v) { uint32_t raw; memcpy(&raw,&v,4);gw_signal_put_u32(p,raw); }
/* 初始化 0x8017 载荷并写入频谱摘要，应先于窗口与评分字段编码。 */
int gw_signal_encode_audio(uint8_t *out, size_t capacity, const gw_audio_features_t *a, uint32_t sent_ms)
{
    unsigned i;
    if (!out || !a || capacity < GW_SIGNAL_PAYLOAD_BYTES) return 0;
    memset(out,0,GW_SIGNAL_PAYLOAD_BYTES);
    out[0]=GW_SIGNAL_SCHEMA;out[1]=a->valid?1u:0u;
    out[467] = (uint8_t)((GW_FUSION_CONFIRM_WINDOWS << 4) | GW_FUSION_HISTORY_WINDOWS);
    gw_signal_put_u16(out+2,512);gw_signal_put_u16(out+4,16000);gw_signal_put_u16(out+6,64);
    gw_signal_put_u32(out+8,a->timestamp_ms);gw_signal_put_u32(out+12,sent_ms);
    gw_signal_put_u32(out+16,(uint32_t)a->sample_end);gw_signal_put_u32(out+20,a->fft_count);
    gw_signal_put_u32(out+24,a->gap_count);gw_signal_put_f32(out+28,a->rms);
    gw_signal_put_f32(out+32,a->peak_frequency_hz);gw_signal_put_f32(out+36,a->total_energy);
    for(i=0;i<5;i++) {
        gw_signal_put_f32(out+40+4*i,a->band_energy[i]);
        gw_signal_put_u16(out+60+2*i,(uint16_t)(a->band_ratio[i]*10000.0f+0.5f));
    }
    for(i=0;i<64;i++) {
        gw_signal_put_u16(out+72+4*i,a->display_bin[i]);
        gw_signal_put_u16(out+74+4*i,(uint16_t)a->display_dbfs_centi[i]);
    }
    return 1;
}

/* 在已初始化的 0x8017 载荷中写入对齐窗口及各路有效性。 */
int gw_signal_encode_window(uint8_t *out, size_t capacity, const gw_signal_window_result_t *w)
{
    unsigned i;
    if(!out||!w||capacity<GW_SIGNAL_PAYLOAD_BYTES)return 0;
    out[1]=(uint8_t)((out[1]&~2u)|(w->vibration_valid?2u:0u));
    gw_signal_put_u32(out+328,w->window_id);gw_signal_put_u32(out+332,w->start_ms);
    gw_signal_put_u32(out+336,w->end_ms);gw_signal_put_u32(out+340,w->audio_samples);
    gw_signal_put_u16(out+344,(uint16_t)w->vibration.sample_count);
    gw_signal_put_u16(out+346,w->fft_windows);
    out[348]=w->audio_valid;out[349]=w->vibration_valid;
    out[350]=(uint8_t)((w->audio_valid&&w->vibration_valid)?0u:4u);
    for(i=0;i<3;i++) {
        gw_signal_put_f32(out+368+4*i,w->vibration.rms_g[i]);
        gw_signal_put_f32(out+380+4*i,w->vibration.p2p_g[i]);
        gw_signal_put_f32(out+392+4*i,w->vibration.delta_g[i]);
    }
    gw_signal_put_u16(out+404,100u);gw_signal_put_u16(out+406,w->faults);
    gw_signal_put_f32(out+408,w->audio_rms);
    for (i = 0; i < 5; i++) {
        gw_signal_put_f32(out + 412 + 4 * i, w->band_ratio[i]);
        gw_signal_put_f32(out + 432 + 4 * i, w->band_energy[i]);
    }
    return 1;
}

/* 补写评分、标定及命中位。当前窗口红色提示与锁存状态分开编码。 */
int gw_signal_encode_fusion(uint8_t *out, size_t capacity, const gw_fusion_result_t *f)
{
    if(!out||!f||capacity<GW_SIGNAL_PAYLOAD_BYTES)return 0;
    out[1]=(uint8_t)((out[1]&~12u)|(f->calibrated?4u:0u)|(f->alarm_latched?8u:0u));
    out[70]=f->calibrating;out[350]=f->state;out[351]=f->calibrated;
    gw_signal_put_f32(out+352,f->audio_score);gw_signal_put_f32(out+356,f->vibration_score);
    gw_signal_put_f32(out+360,f->fusion_score);gw_signal_put_u32(out+364,f->baseline_count);
    {
        unsigned i;
        for (i = 0; i < 5; i++) {
            float db = f->band_delta_db[i] * 100.0f;
            gw_signal_put_u16(out + 452 + 2 * i, (uint16_t)(int16_t)(db + (db < 0 ? -0.5f : 0.5f)));
        }
    }
    out[462] = (uint8_t)(f->rms_score + 0.5f);
    out[463] = (uint8_t)(f->fft_score + 0.5f);
    /* 位 0～3 分别记录单路评分有效性和命中，位 4 是当前窗口红色警示。 */
    out[464] = (uint8_t)((f->audio_score_valid ? 1u : 0u) | (f->vibration_score_valid ? 2u : 0u) |
                         (f->audio_hit ? 4u : 0u) | (f->vibration_hit ? 8u : 0u) |
                         (f->red_alarm ? 16u : 0u));
    out[465] = f->hit_windows;
    out[466] = f->valid_windows;
    return 1;
}

/* 检查标定请求格式、窗口数及目标启动编号，拒绝发给旧启动实例的命令。 */
uint8_t gw_signal_calibration_decode(const uint8_t *p, size_t length, uint32_t boot, uint16_t *windows)
{
    uint32_t target;
    uint16_t count;
    if(!p||!windows||length!=8||p[0]!=1||p[1]!=1)return GW_V3_RESULT_BAD_PAYLOAD;
    count=(uint16_t)(((uint16_t)p[2]<<8)|p[3]);
    target=((uint32_t)p[4]<<24)|((uint32_t)p[5]<<16)|((uint32_t)p[6]<<8)|p[7];
    if(count<10||count>600)return GW_V3_RESULT_BAD_PAYLOAD;
    if(!boot||target!=boot)return GW_V3_RESULT_NOT_READY;
    *windows=count;return GW_V3_RESULT_OK;
}
