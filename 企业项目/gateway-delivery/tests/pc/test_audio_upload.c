/**
 ******************************************************************************
 * @file    test_audio_upload.c
 * @brief   音频上传状态机主机回归
 * @details 模拟发布与 ACK，检查分包、重发及 END 确认路径。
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
#include "gw_audio_upload_policy.h"
#include "gw_config.h"
#include "audio_upload_window.h"
#include "gw_audio_upload_metrics.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

#define GATEWAY_AUDIO_ACK_TIMEOUT_MS 2000u
#define GATEWAY_AUDIO_MAX_RETRIES 3u
#define GATEWAY_AUDIO_CHUNK_SAMPLES GW_V3_AUDIO_SAMPLES_PER_CHUNK
#define GATEWAY_V3_DEVICE_ID 1u
#define GW_INMP441_SAMPLE_RATE_HZ 16000u
static uint32_t ticks=100, sequences;
static struct { gw_audio_at_trace_t *audio_trace; } s_esp8266;
static uint32_t SystemCoreClock=168000000;
#ifndef GW_AUDIO_UPLOAD_WINDOW
#define GW_AUDIO_UPLOAD_WINDOW 1u
#endif
static auw_t s_audio_window;
static uint32_t s_audio_slot_sequence[AUW_MAX_WINDOW],s_audio_slot_cycles[AUW_MAX_WINDOW],s_audio_slot_tick[AUW_MAX_WINDOW];
static uint8_t s_audio_window_ready,s_audio_report_pending,s_audio_paused_reported;
static uint16_t s_audio_slot_packet[AUW_MAX_WINDOW];
static uint32_t s_audio_slot_data_end[AUW_MAX_WINDOW];
static uint8_t s_audio_slot_data_valid[AUW_MAX_WINDOW],s_audio_publishing_slot;
static gw_audio_at_trace_t s_audio_at_trace;
static gw_audio_stage_t s_audio_stages[6];
static char s_audio_metrics_line[160];
static const char *s_v3_up_topic="test";
static uint32_t s_audio_capture_id=9, s_audio_capture_samples=2u*GATEWAY_AUDIO_CHUNK_SAMPLES;
static uint32_t s_audio_capture_total_chunks=2, s_audio_capture_next_chunk;
static uint8_t s_audio_capture_active=1,s_audio_waiting_ack,s_audio_end_pending,s_audio_retry_count;
static uint32_t s_audio_pending_sequence,s_audio_sent_ms,s_audio_pcm_crc32;
static uint32_t s_audio_tx_started_ms;
static uint8_t s_audio_tx_publish_in_progress;
static uint32_t g_gateway_audio_tx_attempts,g_gateway_audio_tx_failures,g_gateway_audio_tx_retries;
static uint32_t g_gateway_audio_tx_publish_ms,g_gateway_audio_tx_publish_max_ms;
static uint32_t g_gateway_audio_tx_ack_ms,g_gateway_audio_tx_ack_max_ms;
static uint32_t g_gateway_audio_tx_acks,g_gateway_audio_tx_early_acks,g_gateway_audio_tx_elapsed_ms;
static int16_t pcm[160000];
static volatile int16_t *s_audio_capture_pcm=pcm;
static uint32_t HAL_GetTick(void){return ticks;}
static uint32_t gateway_mqtt_next_sequence(void){return ++sequences;}
static void console_write_line(const char *line){(void)line;}
static int simulate_early,simulate_fail;
static uint32_t last_seq, last_packet;
static uint16_t last_command;
static uint8_t last_flags;
static int s_audio_manual_complete_queue;
static uint32_t complete_notifications;
static int xQueueOverwrite(int queue, const uint32_t *value)
{(void)queue;(void)value;++complete_notifications;return 1;}
#include "audio_ack_under_test.inc"
static gw_status_t gw_esp8266_mqtt_publish_binary(void *dev,const char *topic,
    const uint8_t *frame,uint32_t length,uint8_t qos,uint8_t retain,uint32_t timeout)
{
    gw_v3_frame_t decoded;
    gw_v3_ack_t a={0};
    (void)dev;(void)topic;(void)qos;(void)retain;(void)timeout;
    assert(gw_v3_frame_decode(frame,length,&decoded)==GW_OK);
    last_seq=decoded.sequence;last_flags=decoded.flags;last_command=decoded.command;
    assert(qos==0 && retain==0);
    if(decoded.command==GW_V3_CMD_AUDIO_CHUNK){
        gw_v3_audio_chunk_t chunk;
        assert(gw_v3_audio_chunk_decode(decoded.payload,decoded.payload_length,&chunk)==GW_OK);
        for(uint16_t i=0;i<chunk.sample_count;++i){
            uint16_t sample=(uint16_t)pcm[chunk.packet_seq*GATEWAY_AUDIO_CHUNK_SAMPLES+i];
            assert(chunk.pcm_be[2*i]==(uint8_t)(sample>>8) && chunk.pcm_be[2*i+1]==(uint8_t)sample);
        }
    }
    last_packet=decoded.command==GW_V3_CMD_AUDIO_CHUNK?decoded.payload[4]*256u+decoded.payload[5]:s_audio_capture_total_chunks;
    ticks+=30;
    if(simulate_early){
        a.original_command=decoded.command;a.original_sequence=decoded.sequence;
        a.object_id=s_audio_capture_id;a.packet_seq=s_audio_end_pending?s_audio_capture_total_chunks:decoded.payload[4]*256u+decoded.payload[5];
        a.ack_type=s_audio_end_pending?0:1;
        gateway_audio_accept_ack(&a);
    }
    return simulate_fail?GW_ERR_TIMEOUT:GW_OK;
}
/* Generated from the production source at test time, not a copied implementation. */
#include "audio_upload_under_test.inc"
static int g_gateway_mqtt_status=GW_OK;
static uint8_t s_v3_registered=1;
static void gateway_mqtt_record_publish_result(gw_status_t status){(void)status;}
static void network_audio_tick(void)
{
#include "audio_network_under_test.inc"
}

static void reset_upload(uint32_t samples)
{
    s_audio_capture_samples=samples;
    s_audio_capture_total_chunks=(samples+GATEWAY_AUDIO_CHUNK_SAMPLES-1)/GATEWAY_AUDIO_CHUNK_SAMPLES;
    s_audio_capture_next_chunk=0;s_audio_window_ready=0;s_audio_capture_active=1;
    s_audio_waiting_ack=s_audio_end_pending=s_audio_retry_count=0;
    sequences=0;ticks=100;simulate_early=0;simulate_fail=0;complete_notifications=0;
}
static void prepare_end(void)
{
    reset_upload(2u*GATEWAY_AUDIO_CHUNK_SAMPLES);
    simulate_early=1;
    assert(gateway_audio_publish_next_chunk()==GW_OK);
    assert(gateway_audio_publish_next_chunk()==GW_OK);
    simulate_early=0;
    assert(gateway_audio_publish_next_chunk()==GW_OK);
    assert(s_audio_end_pending && s_audio_waiting_ack);
}
static void test_end_confirmation(void)
{
    gw_v3_ack_t ack={GW_V3_CMD_AUDIO_END,0,0,0,9,2};
    uint32_t sequence, sent;
    prepare_end();
    sent=s_audio_sent_ms;sequence=last_seq;
    ticks=sent+12253u;
    assert(gateway_audio_publish_next_chunk()==GW_ERR_NOT_READY);
    assert(!s_audio_window.paused && s_audio_capture_active && complete_notifications==0);
    ack.original_sequence=sequence+1;
    assert(!gateway_audio_accept_ack(&ack));
    ack.original_sequence=sequence;
    assert(gateway_audio_accept_ack(&ack));
    assert(!s_audio_capture_active && complete_notifications==1);
    assert(s_audio_report_pending);
    network_audio_tick();
    assert(!s_audio_report_pending);
    assert(!gateway_audio_accept_ack(&ack) && complete_notifications==1);

    /* The first final ACK is lost: resend END after its own timeout, retaining Sequence. */
    prepare_end();sequence=last_seq;sent=s_audio_sent_ms;
    ticks=sent+GW_AUDIO_END_ACK_TIMEOUT_MS-1;
    assert(gateway_audio_publish_next_chunk()==GW_ERR_NOT_READY);
    ticks=sent+GW_AUDIO_END_ACK_TIMEOUT_MS;
    assert(gateway_audio_publish_next_chunk()==GW_OK);
    assert(last_seq==sequence && (last_flags&GW_V3_FLAG_RETRANSMIT));
    ack.original_sequence=sequence;ack.result_code=GW_V3_RESULT_DUPLICATE;
    assert(gateway_audio_accept_ack(&ack));
    assert(complete_notifications==1);

    /* A silent server still reaches a bounded pause without confirming Flash. */
    prepare_end();
    for(int retry=0;retry<3;++retry){
        ticks=s_audio_sent_ms+GW_AUDIO_END_ACK_TIMEOUT_MS;
        assert(gateway_audio_publish_next_chunk()==GW_OK);
    }
    ticks=s_audio_sent_ms+GW_AUDIO_END_ACK_TIMEOUT_MS;
    assert(gateway_audio_publish_next_chunk()==GW_ERR_NOT_READY);
    assert(s_audio_window.paused && s_audio_capture_active && complete_notifications==0);
    gateway_audio_report_metrics();
    assert(gateway_audio_publish_next_chunk()==GW_ERR_NOT_READY && !s_audio_report_pending);

    /* END uses unsigned millisecond differences across tick rollover too. */
    reset_upload(2u*GATEWAY_AUDIO_CHUNK_SAMPLES);simulate_early=1;
    assert(gateway_audio_publish_next_chunk()==GW_OK);
    assert(gateway_audio_publish_next_chunk()==GW_OK);
    simulate_early=0;ticks=0xfffffff0u;
    assert(gateway_audio_publish_next_chunk()==GW_OK);
    ticks=s_audio_sent_ms+12253u;
    assert(gateway_audio_publish_next_chunk()==GW_ERR_NOT_READY && !s_audio_window.paused);
    ack.original_sequence=last_seq;ack.result_code=GW_V3_RESULT_OK;
    assert(gateway_audio_accept_ack(&ack));
    puts("PASS END: 12.253s processing, independent timeout, lost final ACK, same-sequence retry, bounded pause, tick wrap");
}

int main(void)
{
    assert(gw_audio_upload_window_poll_ticks(1,1,1,20)==20);
    assert(gw_audio_upload_window_poll_ticks(4,1,1,20)==1);
    assert(gw_audio_upload_window_poll_ticks(4,0,1,20)==20);
    assert(gw_audio_upload_window_poll_ticks(4,1,0,20)==20);
    assert(gw_audio_upload_window_poll_ticks(1,1,1,0)==1);
#if GW_AUDIO_UPLOAD_WINDOW == 1
    gw_v3_ack_t a={GW_V3_CMD_AUDIO_CHUNK,77,1,0,9,0};
    uint32_t seq;
    assert(gw_audio_upload_ack_matches(&a,1,0,77,9,0,2));
    a.packet_seq=1;assert(!gw_audio_upload_ack_matches(&a,1,0,77,9,0,2));a.packet_seq=0;
    a.original_command=GW_V3_CMD_VIBRATION_CHUNK;assert(!gw_audio_upload_ack_matches(&a,1,0,77,9,0,2));a.original_command=GW_V3_CMD_AUDIO_CHUNK;
    a.object_id=10;assert(!gw_audio_upload_ack_matches(&a,1,0,77,9,0,2));a.object_id=9;
    assert(!gw_audio_upload_ack_matches(&a,0,0,77,9,0,2));
    assert(!gw_audio_upload_ack_matches(&a,1,0,78,9,0,2));
    a.result_code=GW_V3_RESULT_DUPLICATE;assert(gw_audio_upload_ack_matches(&a,1,0,77,9,0,2));
    a.result_code=GW_V3_RESULT_SEQUENCE_ERROR;assert(!gw_audio_upload_ack_matches(&a,1,0,77,9,0,2));
    assert(gw_audio_upload_poll_ticks(1,1,0,20)==1);
    assert(gw_audio_upload_poll_ticks(0,1,1,20)==20);
    assert(gw_audio_upload_poll_ticks(1,0,1,20)==20);
    simulate_early=1;
    assert(gateway_audio_publish_next_chunk()==GW_OK);
    assert(s_audio_capture_next_chunk==1 && !s_audio_waiting_ack);
    simulate_early=0;
    assert(gateway_audio_publish_next_chunk()==GW_OK);
    seq=last_seq;
    assert(last_packet==1);
    assert(gateway_audio_publish_next_chunk()==GW_ERR_NOT_READY);
    ticks+=2000;simulate_fail=1;
    assert(gateway_audio_publish_next_chunk()==GW_ERR_TIMEOUT);
    assert(last_seq==seq && s_audio_window.slot[0].inflight && (last_flags & GW_V3_FLAG_RETRANSMIT));
    ticks+=2000;simulate_fail=0;simulate_early=1;
    assert(gateway_audio_publish_next_chunk()==GW_OK);
    assert(s_audio_capture_next_chunk==2 && !s_audio_waiting_ack);
    assert(gateway_audio_publish_next_chunk()==GW_OK);
    gateway_audio_report_metrics();
    assert(!s_audio_capture_active && !s_audio_waiting_ack);
    assert(g_gateway_audio_tx_failures==1 && g_gateway_audio_tx_retries==2);
    /* Compare the complete no-loss packet/sequence trace with the old stop-and-wait contract. */
    reset_upload(160000);
    for(uint32_t i=0;i<160000;++i)pcm[i]=(int16_t)i;
    simulate_early=1;
    const uint32_t expected_chunks=(160000u+GW_V3_AUDIO_SAMPLES_PER_CHUNK-1u)/GW_V3_AUDIO_SAMPLES_PER_CHUNK;
    assert(s_audio_capture_total_chunks==expected_chunks);
    for(uint32_t i=0;i<=expected_chunks;++i){
        assert(gateway_audio_publish_next_chunk()==GW_OK);
        assert(last_seq==i+1 && last_packet==i);
        assert(last_command==(i<expected_chunks?GW_V3_CMD_AUDIO_CHUNK:GW_V3_CMD_AUDIO_END));
        assert(!(last_flags & GW_V3_FLAG_RETRANSMIT));
    }
    assert(!s_audio_capture_active && g_gateway_audio_tx_attempts==expected_chunks+1u);
    gateway_audio_report_metrics();
    puts("PASS audio upload: early ACK, delayed ACK, timeout, same-sequence retry, END, stale/wrong ACK, polling floor");
#else
    reset_upload(160000);
    for(uint32_t i=0;i<4;++i)assert(gateway_audio_publish_next_chunk()==GW_OK);
    assert(auw_inflight(&s_audio_window)==4);
    assert(gateway_audio_publish_next_chunk()==GW_ERR_NOT_READY);
    for(int i=3;i>=0;--i){
        gw_v3_ack_t ack={GW_V3_CMD_AUDIO_CHUNK,(uint32_t)i+1,1,0,9,(uint32_t)i};
        gw_v3_ack_t wrong=ack;
        wrong.original_sequence+=100;assert(!gateway_audio_accept_ack(&wrong));
        wrong=ack;wrong.object_id=10;assert(!gateway_audio_accept_ack(&wrong));
        wrong=ack;wrong.packet_seq=100;assert(!gateway_audio_accept_ack(&wrong));
        wrong=ack;wrong.ack_type=0;assert(!gateway_audio_accept_ack(&wrong));
        wrong=ack;wrong.original_command=GW_V3_CMD_AUDIO_END;assert(!gateway_audio_accept_ack(&wrong));
        wrong=ack;wrong.result_code=5;assert(!gateway_audio_accept_ack(&wrong));
        assert(gateway_audio_accept_ack(&ack));
        assert(!gateway_audio_accept_ack(&ack));
    }
    assert(s_audio_window.base==4);
    assert(gateway_audio_publish_next_chunk()==GW_OK && last_packet==4);
    ticks+=8000;
    for(int i=0;i<3;++i){assert(gateway_audio_publish_next_chunk()==GW_OK);ticks+=2000;}
    assert(gateway_audio_publish_next_chunk()==GW_ERR_NOT_READY && s_audio_window.paused);
    auw_resume(&s_audio_window);
    assert(gateway_audio_publish_next_chunk()==GW_OK && last_packet==4 && (last_flags&GW_V3_FLAG_RETRANSMIT));
    gateway_audio_report_metrics();
    puts("PASS audio upload window=4: packet identity, out-of-order/stale/wrong ACK, pause/resume");
#endif
    test_end_confirmation();
    return 0;
}
