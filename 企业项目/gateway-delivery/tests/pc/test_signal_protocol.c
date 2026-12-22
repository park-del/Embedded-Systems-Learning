/**
 ******************************************************************************
 * @file    test_signal_protocol.c
 * @brief   声振摘要边界和 V3 包装回归
 * @details 校验真实 C 编码器的字段偏移、大端浮点、长度与 CRC。
 * @author  机械人的嵌入式之路
 * @date    2026.10.30
 ******************************************************************************
 */
#include "gw_signal_protocol.h"
#include "gw_v3_protocol.h"
#include "gw_config.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
int main(void)
{
    gw_audio_features_t audio;
    gw_signal_window_result_t window = {0};
    gw_fusion_result_t fusion = {0};
    uint8_t payload[GW_SIGNAL_PAYLOAD_BYTES + 1u], frame[GW_SIGNAL_PAYLOAD_BYTES+GW_V3_OVERHEAD];
    size_t length=0;
    gw_v3_frame_t decoded;
    unsigned i;
    memset(&audio,0,sizeof(audio));memset(payload,0xa5,sizeof(payload));
    audio.valid=1;audio.timestamp_ms=0xfffffff0u;audio.rms=.5f;
    audio.total_energy=.01f;audio.band_energy[1]=.01f;audio.band_ratio[1]=1;
    audio.peak_frequency_hz=1000;
    for(i=0;i<64;i++){audio.display_bin[i]=(uint16_t)(i*4+4);audio.display_dbfs_centi[i]=-8000;}
    assert(!gw_signal_encode_audio(payload,GW_SIGNAL_PAYLOAD_BYTES - 1u,&audio,16));assert(payload[0]==0xa5);
    assert(gw_signal_encode_audio(payload,GW_SIGNAL_PAYLOAD_BYTES,&audio,16));assert(payload[GW_SIGNAL_PAYLOAD_BYTES]==0xa5);
    assert(payload[0]==2&&payload[1]==1&&payload[2]==2&&payload[3]==0);
    assert(payload[8]==0xff&&payload[11]==0xf0&&payload[15]==16);
    assert(payload[28]==0x3f&&payload[29]==0&&payload[30]==0&&payload[31]==0);
    assert(payload[62]==0x27&&payload[63]==0x10);
    assert(payload[72]==0&&payload[73]==4&&payload[74]==0xe0&&payload[75]==0xc0);
    window.band_energy[1]=.5f;
    fusion.band_delta_db[1]=-1.25f;fusion.rms_score=60.0f;fusion.fft_score=41.0f;
    fusion.audio_score_valid=1;fusion.vibration_score_valid=1;fusion.audio_hit=1;fusion.vibration_hit=1;
    fusion.red_alarm=1;fusion.fusion_score=81.0f;fusion.hit_windows=3;fusion.valid_windows=4;
    assert(gw_signal_encode_window(payload,GW_SIGNAL_PAYLOAD_BYTES,&window));
    assert(gw_signal_encode_fusion(payload,GW_SIGNAL_PAYLOAD_BYTES,&fusion));
    assert(payload[436]==0x3f&&payload[437]==0&&payload[438]==0&&payload[439]==0);
    assert(payload[454]==0xff&&payload[455]==0x83);
    assert(payload[462]==60&&payload[463]==41&&payload[464]==31);
    assert(payload[465]==3&&payload[466]==4&&payload[467]==0x35);
    assert(gw_v3_frame_encode(0,1,123,GW_V3_CMD_SIGNAL_SUMMARY,payload,GW_SIGNAL_PAYLOAD_BYTES,frame,sizeof(frame),&length)==GW_OK);
    assert(length==486);
    assert(gw_v3_frame_decode(frame,length,&decoded)==GW_OK);
    assert(decoded.command==GW_V3_CMD_SIGNAL_SUMMARY&&decoded.sequence==123);
    assert(memcmp(decoded.payload,payload,GW_SIGNAL_PAYLOAD_BYTES)==0);
    frame[90]^=1;
    assert(gw_v3_frame_decode(frame,length,&decoded)!=GW_OK);
    assert(GW_VERSION_MAJOR==1&&GW_VERSION_MINOR==6&&GW_VERSION_PATCH==1);
    assert(strcmp(APP_FW_VERSION,"1.6.1")==0);
    assert(GW_V3_AUDIO_SAMPLES_PER_CHUNK==400);
    {uint8_t request[8]={1,1,0,30,0,0,0,9};uint16_t windows=0;
     assert(gw_signal_calibration_decode(request,8,9,&windows)==GW_V3_RESULT_OK&&windows==30);
     assert(gw_signal_calibration_decode(request,7,9,&windows)==GW_V3_RESULT_BAD_PAYLOAD);
     assert(gw_signal_calibration_decode(request,8,10,&windows)==GW_V3_RESULT_NOT_READY);
     request[3]=1;assert(gw_signal_calibration_decode(request,8,9,&windows)==GW_V3_RESULT_BAD_PAYLOAD);}
    puts("signal_protocol: v1.6.1 / 400 packets, 468 B payload, endian and CRC OK");
    return 0;
}
