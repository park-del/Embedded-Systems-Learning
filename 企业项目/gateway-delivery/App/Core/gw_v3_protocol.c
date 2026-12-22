/**
 ******************************************************************************
 * @file    gw_v3_protocol.c
 * @brief   V3 帧与业务载荷编解码
 * @details 检查帧头、长度和 CRC，按协议字节序转换注册、遥测、录音及控制字段。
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
#include "gw_v3_protocol.h"

#include "gw_crc.h"

#include <string.h>

/* V3 多字节字段统一按网络序编码；不直接发送带填充的 C 结构体。 */
static void put16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)(v >> 8u); p[1] = (uint8_t)v; }
/* 按大端字节序写入 32 位字段。 */
static void put32(uint8_t *p, uint32_t v) { p[0]=(uint8_t)(v>>24u); p[1]=(uint8_t)(v>>16u); p[2]=(uint8_t)(v>>8u); p[3]=(uint8_t)v; }
/* 按大端字节序写入 64 位字段。 */
static void put64(uint8_t *p, uint64_t v) { put32(p, (uint32_t)(v >> 32u)); put32(p + 4u, (uint32_t)v); }
/* 按大端字节序读取 16 位字段。 */
static uint16_t get16(const uint8_t *p) { return (uint16_t)(((uint16_t)p[0] << 8u) | p[1]); }
/* 按大端字节序读取 32 位字段。 */
static uint32_t get32(const uint8_t *p) { return ((uint32_t)p[0]<<24u)|((uint32_t)p[1]<<16u)|((uint32_t)p[2]<<8u)|p[3]; }
/* 按大端字节序读取 64 位字段。 */
static uint64_t get64(const uint8_t *p) { return ((uint64_t)get32(p) << 32u) | get32(p + 4u); }

/* 检查 V3 命令编号是否在协议允许范围内。 */
uint8_t gw_v3_command_is_defined(uint16_t command)
{
    return ((command >= GW_V3_CMD_REGISTER) && (command <= GW_V3_CMD_SIGNAL_CALIBRATION)) ? 1u : 0u;
}

/* 写入 V3 帧头、载荷和 CRC，输出总长度供传输。 */
gw_status_t gw_v3_frame_encode(uint8_t flags, uint32_t device_id, uint32_t sequence,
                               uint16_t command, const uint8_t *payload,
                               uint16_t payload_length, uint8_t *output,
                               size_t capacity, size_t *output_length)
{
    size_t total = (size_t)GW_V3_OVERHEAD + payload_length;
    uint16_t crc;
    if ((output == NULL) || (output_length == NULL) || ((payload == NULL) && (payload_length != 0u))) return GW_ERR_INVALID_ARG;
    if ((flags & 0xE0u) != 0u) return GW_ERR_INVALID_ARG;
    if (gw_v3_command_is_defined(command) == 0u) return GW_ERR_UNSUPPORTED;
    if (payload_length > GW_V3_MAX_PAYLOAD || capacity < total) return GW_ERR_OVERFLOW;
    output[0]=GW_V3_MAGIC_0; output[1]=GW_V3_MAGIC_1; output[2]=GW_V3_VERSION; output[3]=flags;
    put32(output+4u, device_id); put32(output+8u, sequence); put16(output+12u, command); put16(output+14u, payload_length);
    if (payload_length != 0u) memcpy(output+GW_V3_HEADER_SIZE, payload, payload_length);
    /* CRC 覆盖帧头和 payload，末尾两个 CRC 字节不参与计算。 */
    crc = gw_crc16_ccitt_false(output, total-2u); put16(output+total-2u, crc);
    *output_length = total;
    return GW_OK;
}

/* 检查 V3 帧头和长度，CRC 通过后交付载荷视图。 */
gw_status_t gw_v3_frame_decode(const uint8_t *buffer, size_t length, gw_v3_frame_t *frame)
{
    uint16_t payload_length;
    if ((buffer == NULL) || (frame == NULL) || length < GW_V3_OVERHEAD) return GW_ERR_INVALID_ARG;
    if (length > GW_V3_MAX_FRAME) return GW_ERR_OVERFLOW;
    if (buffer[0] != GW_V3_MAGIC_0 || buffer[1] != GW_V3_MAGIC_1) return GW_ERR_INVALID_ARG;
    if (buffer[2] != GW_V3_VERSION) return GW_ERR_UNSUPPORTED;
    if ((buffer[3] & 0xE0u) != 0u) return GW_ERR_INVALID_ARG;
    if (gw_v3_command_is_defined(get16(buffer+12u)) == 0u) return GW_ERR_UNSUPPORTED;
    payload_length = get16(buffer+14u);
    if (payload_length > GW_V3_MAX_PAYLOAD || length != (size_t)GW_V3_OVERHEAD + payload_length) return GW_ERR_INVALID_ARG;
    if (get16(buffer+length-2u) != gw_crc16_ccitt_false(buffer, length-2u)) return GW_ERR_CRC;
    /* payload 指向调用方的接收缓冲区；使用期间该缓冲区必须保持有效。 */
    frame->flags=buffer[3]; frame->device_id=get32(buffer+4u); frame->sequence=get32(buffer+8u);
    frame->command=get16(buffer+12u); frame->payload_length=payload_length;
    frame->payload=(payload_length == 0u) ? NULL : buffer+GW_V3_HEADER_SIZE;
    return GW_OK;
}

/* 将录音请求字段按 V3 大端格式写入调用方缓冲区。 */
gw_status_t gw_v3_audio_request_encode(const gw_v3_audio_request_t *v, uint8_t *o, size_t n)
{ if(!v||!o)return GW_ERR_INVALID_ARG; if(n<GW_V3_AUDIO_REQUEST_SIZE)return GW_ERR_OVERFLOW; put32(o,v->capture_id);put32(o+4,v->duration_ms);put32(o+8,v->sample_rate_hz);o[12]=v->sample_format;o[13]=v->channels;put16(o+14,v->options);return GW_OK; }
/* 检查 V3 录音请求载荷长度，按线格式读取字段。 */
gw_status_t gw_v3_audio_request_decode(const uint8_t *p,uint16_t n,gw_v3_audio_request_t *v)
{ if(!p||!v||n!=GW_V3_AUDIO_REQUEST_SIZE)return GW_ERR_INVALID_ARG;v->capture_id=get32(p);v->duration_ms=get32(p+4);v->sample_rate_hz=get32(p+8);v->sample_format=p[12];v->channels=p[13];v->options=get16(p+14);return GW_OK; }
/* 将PCM 分包字段按 V3 大端格式写入调用方缓冲区。 */
gw_status_t gw_v3_audio_chunk_encode(const gw_v3_audio_chunk_t *v,uint8_t *o,size_t n,uint16_t *out_n)
{ uint32_t bytes;if(!v||!o||!out_n)return GW_ERR_INVALID_ARG;bytes=(uint32_t)v->sample_count*2u;if(bytes>GW_V3_AUDIO_MAX_PCM_BYTES||(!v->pcm_be&&bytes))return GW_ERR_OVERFLOW;if(n<GW_V3_AUDIO_CHUNK_HEADER_SIZE+bytes)return GW_ERR_OVERFLOW;put32(o,v->capture_id);put16(o+4,v->packet_seq);put16(o+6,v->total_packets);put16(o+8,v->sample_rate_hz);o[10]=v->sample_format;o[11]=v->channels;put16(o+12,v->sample_count);if(bytes)memcpy(o+14,v->pcm_be,bytes);*out_n=(uint16_t)(14u+bytes);return GW_OK; }
/* 检查 V3 PCM 分包载荷长度，按线格式读取字段。 */
gw_status_t gw_v3_audio_chunk_decode(const uint8_t *p,uint16_t n,gw_v3_audio_chunk_t *v)
{ uint16_t samples;if(!p||!v||n<GW_V3_AUDIO_CHUNK_HEADER_SIZE)return GW_ERR_INVALID_ARG;samples=get16(p+12);if((uint32_t)n!=14u+(uint32_t)samples*2u)return GW_ERR_INVALID_ARG;v->capture_id=get32(p);v->packet_seq=get16(p+4);v->total_packets=get16(p+6);v->sample_rate_hz=get16(p+8);v->sample_format=p[10];v->channels=p[11];v->sample_count=samples;v->pcm_be=p+14;return GW_OK; }
/* 将录音结束字段按 V3 大端格式写入调用方缓冲区。 */
gw_status_t gw_v3_audio_end_encode(const gw_v3_audio_end_t *v,uint8_t *o,size_t n)
{if(!v||!o)return GW_ERR_INVALID_ARG;if(n<GW_V3_AUDIO_END_SIZE)return GW_ERR_OVERFLOW;put32(o,v->capture_id);put32(o+4,v->total_packets);put32(o+8,v->total_samples);put32(o+12,v->pcm_bytes);put32(o+16,v->pcm_crc32);return GW_OK;}
/* 检查 V3 录音结束载荷长度，按线格式读取字段。 */
gw_status_t gw_v3_audio_end_decode(const uint8_t *p,uint16_t n,gw_v3_audio_end_t *v)
{if(!p||!v||n!=GW_V3_AUDIO_END_SIZE)return GW_ERR_INVALID_ARG;v->capture_id=get32(p);v->total_packets=get32(p+4);v->total_samples=get32(p+8);v->pcm_bytes=get32(p+12);v->pcm_crc32=get32(p+16);return GW_OK;}
/* 将业务 ACK字段按 V3 大端格式写入调用方缓冲区。 */
gw_status_t gw_v3_ack_encode(const gw_v3_ack_t *v,uint8_t *o,size_t n)
{if(!v||!o)return GW_ERR_INVALID_ARG;if(n<GW_V3_ACK_SIZE)return GW_ERR_OVERFLOW;put16(o,v->original_command);put32(o+2,v->original_sequence);o[6]=v->ack_type;o[7]=v->result_code;put64(o+8,v->object_id);put32(o+16,v->packet_seq);return GW_OK;}
/* 检查 V3 业务 ACK载荷长度，按线格式读取字段。 */
gw_status_t gw_v3_ack_decode(const uint8_t *p,uint16_t n,gw_v3_ack_t *v)
{if(!p||!v||n!=GW_V3_ACK_SIZE)return GW_ERR_INVALID_ARG;v->original_command=get16(p);v->original_sequence=get32(p+2);v->ack_type=p[6];v->result_code=p[7];v->object_id=get64(p+8);v->packet_seq=get32(p+16);return GW_OK;}
/* 将协议错误字段按 V3 大端格式写入调用方缓冲区。 */
gw_status_t gw_v3_error_encode(const gw_v3_error_t *v,uint8_t *o,size_t n)
{if(!v||!o)return GW_ERR_INVALID_ARG;if(n<GW_V3_ERROR_SIZE)return GW_ERR_OVERFLOW;put16(o,v->original_command);put32(o+2,v->original_sequence);put16(o+6,v->error_code);return GW_OK;}
/* 检查 V3 协议错误载荷长度，按线格式读取字段。 */
gw_status_t gw_v3_error_decode(const uint8_t *p,uint16_t n,gw_v3_error_t *v)
{if(!p||!v||n!=GW_V3_ERROR_SIZE)return GW_ERR_INVALID_ARG;v->original_command=get16(p);v->original_sequence=get32(p+2);v->error_code=get16(p+6);return GW_OK;}
/* 将设备注册字段按 V3 大端格式写入调用方缓冲区。 */
gw_status_t gw_v3_register_encode(const gw_v3_register_t *v,uint8_t *o,size_t n)
{if(!v||!o)return GW_ERR_INVALID_ARG;if(n<GW_V3_REGISTER_SIZE)return GW_ERR_OVERFLOW;o[0]=v->schema;o[1]=v->hardware_model;put16(o+2,v->capabilities);put32(o+4,v->firmware_version);put32(o+8,v->boot_id);put32(o+12,v->reset_reason);return GW_OK;}
/* 检查 V3 设备注册载荷长度，按线格式读取字段。 */
gw_status_t gw_v3_register_decode(const uint8_t *p,uint16_t n,gw_v3_register_t *v)
{if(!p||!v||n!=GW_V3_REGISTER_SIZE)return GW_ERR_INVALID_ARG;v->schema=p[0];v->hardware_model=p[1];v->capabilities=get16(p+2);v->firmware_version=get32(p+4);v->boot_id=get32(p+8);v->reset_reason=get32(p+12);return GW_OK;}
/* 将设备心跳字段按 V3 大端格式写入调用方缓冲区。 */
gw_status_t gw_v3_heartbeat_encode(const gw_v3_heartbeat_t *v,uint8_t *o,size_t n)
{if(!v||!o)return GW_ERR_INVALID_ARG;if(n<GW_V3_HEARTBEAT_SIZE)return GW_ERR_OVERFLOW;put32(o,v->uptime_ms);o[4]=v->wifi_online;o[5]=v->mqtt_online;o[6]=v->audio_state;o[7]=v->reserved;put32(o+8,v->offline_records);put32(o+12,(uint32_t)v->last_error);return GW_OK;}
/* 检查 V3 设备心跳载荷长度，按线格式读取字段。 */
gw_status_t gw_v3_heartbeat_decode(const uint8_t *p,uint16_t n,gw_v3_heartbeat_t *v)
{if(!p||!v||n!=GW_V3_HEARTBEAT_SIZE)return GW_ERR_INVALID_ARG;v->uptime_ms=get32(p);v->wifi_online=p[4];v->mqtt_online=p[5];v->audio_state=p[6];v->reserved=p[7];v->offline_records=get32(p+8);v->last_error=(int32_t)get32(p+12);return GW_OK;}

/* 将设备诊断字段按 V3 大端格式写入调用方缓冲区。 */
gw_status_t gw_v3_diagnostics_encode(const gw_v3_diagnostics_t *v, uint8_t *o, size_t n)
{
    if (!v || !o) return GW_ERR_INVALID_ARG;
    if (n < GW_V3_DIAGNOSTICS_SIZE) return GW_ERR_OVERFLOW;
    put32(o, GW_V3_DIAGNOSTICS_MAGIC);
    put32(o+4, v->reset_reason); put32(o+8, v->boot_id);
    put32(o+12, v->offline_capacity_bytes); put32(o+16, v->offline_free_bytes);
    put32(o+20, v->offline_overwritten); put32(o+24, v->fault_log_drops);
    put32(o+28, v->stale_mask); put32(o+32, v->log_drops);
    put32(o+36, v->sensor_drops); put32(o+40, v->audio_pool_failures);
    put32(o+44, v->audio_queue_drops); put32(o+48, v->esp_reset_count);
    put32(o+52, v->stack_low_mask);
    put16(o+56, v->stack_warning_words); put16(o+58, v->stack_critical_words);
    put16(o+60, v->log_queue_peak); put16(o+62, v->sensor_queue_peak);
    put16(o+64, v->audio_pool_peak); put16(o+66, v->storage_ready);
    for (uint32_t i = 0u; i < 8u; ++i) put16(o+68u+i*2u, v->stack_min_words[i]);
    return GW_OK;
}

/* 检查 V3 设备诊断载荷长度，按线格式读取字段。 */
gw_status_t gw_v3_diagnostics_decode(const uint8_t *p, uint16_t n, gw_v3_diagnostics_t *v)
{
    if (!p || !v || n != GW_V3_DIAGNOSTICS_SIZE ||
        get32(p) != GW_V3_DIAGNOSTICS_MAGIC) return GW_ERR_INVALID_ARG;
    v->reset_reason=get32(p+4); v->boot_id=get32(p+8);
    v->offline_capacity_bytes=get32(p+12); v->offline_free_bytes=get32(p+16);
    v->offline_overwritten=get32(p+20); v->fault_log_drops=get32(p+24);
    v->stale_mask=get32(p+28); v->log_drops=get32(p+32);
    v->sensor_drops=get32(p+36); v->audio_pool_failures=get32(p+40);
    v->audio_queue_drops=get32(p+44); v->esp_reset_count=get32(p+48);
    v->stack_low_mask=get32(p+52);
    v->stack_warning_words=get16(p+56); v->stack_critical_words=get16(p+58);
    v->log_queue_peak=get16(p+60); v->sensor_queue_peak=get16(p+62);
    v->audio_pool_peak=get16(p+64); v->storage_ready=get16(p+66);
    for (uint32_t i = 0u; i < 8u; ++i) v->stack_min_words[i]=get16(p+68u+i*2u);
    return GW_OK;
}
/* 将监测遥测字段按 V3 大端格式写入调用方缓冲区。 */
gw_status_t gw_v3_telemetry_encode(const gw_v3_telemetry_t *v,uint8_t *o,size_t n)
{if(!v||!o)return GW_ERR_INVALID_ARG;if(n<GW_V3_TELEMETRY_SIZE)return GW_ERR_OVERFLOW;put32(o,v->timestamp_ms);put16(o+4,v->valid_mask);put16(o+6,(uint16_t)v->temperature_centi_c);put16(o+8,v->humidity_centi_pct);put16(o+10,v->cpu_centi_pct);put32(o+12,v->vibration_x_mg);put32(o+16,v->vibration_y_mg);put32(o+20,v->vibration_z_mg);put32(o+24,v->vibration_total_mg);put32(o+28,v->vibration_peak_mg);put32(o+32,v->audio_rms_pcm);put32(o+36,v->audio_peak_pcm);put32(o+40,v->audio_samples);put32(o+44,v->fifo_overruns);return GW_OK;}
/* 检查 V3 监测遥测载荷长度，按线格式读取字段。 */
gw_status_t gw_v3_telemetry_decode(const uint8_t *p,uint16_t n,gw_v3_telemetry_t *v)
{if(!p||!v||n!=GW_V3_TELEMETRY_SIZE)return GW_ERR_INVALID_ARG;v->timestamp_ms=get32(p);v->valid_mask=get16(p+4);v->temperature_centi_c=(int16_t)get16(p+6);v->humidity_centi_pct=get16(p+8);v->cpu_centi_pct=get16(p+10);v->vibration_x_mg=get32(p+12);v->vibration_y_mg=get32(p+16);v->vibration_z_mg=get32(p+20);v->vibration_total_mg=get32(p+24);v->vibration_peak_mg=get32(p+28);v->audio_rms_pcm=get32(p+32);v->audio_peak_pcm=get32(p+36);v->audio_samples=get32(p+40);v->fifo_overruns=get32(p+44);return GW_OK;}

/* 将运行控制字段按 V3 大端格式写入调用方缓冲区。 */
gw_status_t gw_v3_run_control_encode(const gw_v3_run_control_t *v,uint8_t *o,size_t n)
{if(!v||!o)return GW_ERR_INVALID_ARG;if(n<GW_V3_RUN_CONTROL_SIZE)return GW_ERR_OVERFLOW;if(v->action<GW_V3_RUN_ACTION_START||v->action>GW_V3_RUN_ACTION_RESET||v->target_mask==0u)return GW_ERR_INVALID_ARG;o[0]=v->action;o[1]=v->target_mask;put16(o+2,v->options);return GW_OK;}
/* 检查 V3 运行控制载荷长度，按线格式读取字段。 */
gw_status_t gw_v3_run_control_decode(const uint8_t *p,uint16_t n,gw_v3_run_control_t *v)
{if(!p||!v||n!=GW_V3_RUN_CONTROL_SIZE)return GW_ERR_INVALID_ARG;v->action=p[0];v->target_mask=p[1];v->options=get16(p+2);if(v->action<GW_V3_RUN_ACTION_START||v->action>GW_V3_RUN_ACTION_RESET||v->target_mask==0u)return GW_ERR_INVALID_ARG;return GW_OK;}

/* 将设备配置字段按 V3 大端格式写入调用方缓冲区。 */
gw_status_t gw_v3_config_encode(const gw_v3_config_t *v,uint8_t *o,size_t n)
{if(!v||!o)return GW_ERR_INVALID_ARG;if(n<GW_V3_CONFIG_SIZE)return GW_ERR_OVERFLOW;put32(o,v->telemetry_period_ms);put16(o+4,v->vibration_odr_hz);o[6]=v->vibration_watermark;o[7]=v->flags;put32(o+8,v->vibration_threshold_mg);put32(o+12,v->audio_threshold_pcm);return GW_OK;}
/* 检查 V3 设备配置载荷长度，按线格式读取字段。 */
gw_status_t gw_v3_config_decode(const uint8_t *p,uint16_t n,gw_v3_config_t *v)
{if(!p||!v||n!=GW_V3_CONFIG_SIZE)return GW_ERR_INVALID_ARG;v->telemetry_period_ms=get32(p);v->vibration_odr_hz=get16(p+4);v->vibration_watermark=p[6];v->flags=p[7];v->vibration_threshold_mg=get32(p+8);v->audio_threshold_pcm=get32(p+12);return GW_OK;}

/* 将振动采集请求字段按 V3 大端格式写入调用方缓冲区。 */
gw_status_t gw_v3_vibration_request_encode(const gw_v3_vibration_request_t *v,uint8_t *o,size_t n)
{if(!v||!o)return GW_ERR_INVALID_ARG;if(n<GW_V3_VIBRATION_REQUEST_SIZE)return GW_ERR_OVERFLOW;put32(o,v->capture_id);put32(o+4,v->duration_ms);put16(o+8,v->sample_rate_hz);o[10]=v->range_g;o[11]=v->sample_format;put32(o+12,v->options);return GW_OK;}
/* 检查 V3 振动采集请求载荷长度，按线格式读取字段。 */
gw_status_t gw_v3_vibration_request_decode(const uint8_t *p,uint16_t n,gw_v3_vibration_request_t *v)
{if(!p||!v||n!=GW_V3_VIBRATION_REQUEST_SIZE)return GW_ERR_INVALID_ARG;v->capture_id=get32(p);v->duration_ms=get32(p+4);v->sample_rate_hz=get16(p+8);v->range_g=p[10];v->sample_format=p[11];v->options=get32(p+12);return GW_OK;}
/* 将XYZ 分包字段按 V3 大端格式写入调用方缓冲区。 */
gw_status_t gw_v3_vibration_chunk_encode(const gw_v3_vibration_chunk_t *v,uint8_t *o,size_t n,uint16_t *out_n)
{uint32_t bytes;if(!v||!o||!out_n)return GW_ERR_INVALID_ARG;bytes=(uint32_t)v->sample_count*6u;if(v->sample_count>GW_V3_VIBRATION_MAX_SAMPLES||(!v->xyz_be&&bytes))return GW_ERR_OVERFLOW;if(n<GW_V3_VIBRATION_CHUNK_HEADER_SIZE+bytes)return GW_ERR_OVERFLOW;put32(o,v->capture_id);put16(o+4,v->packet_seq);put16(o+6,v->total_packets);put16(o+8,v->sample_count);put16(o+10,v->flags);if(bytes)memcpy(o+12,v->xyz_be,bytes);*out_n=(uint16_t)(12u+bytes);return GW_OK;}
/* 检查 V3 XYZ 分包载荷长度，按线格式读取字段。 */
gw_status_t gw_v3_vibration_chunk_decode(const uint8_t *p,uint16_t n,gw_v3_vibration_chunk_t *v)
{uint16_t samples;if(!p||!v||n<GW_V3_VIBRATION_CHUNK_HEADER_SIZE)return GW_ERR_INVALID_ARG;samples=get16(p+8);if(samples>GW_V3_VIBRATION_MAX_SAMPLES||(uint32_t)n!=12u+(uint32_t)samples*6u)return GW_ERR_INVALID_ARG;v->capture_id=get32(p);v->packet_seq=get16(p+4);v->total_packets=get16(p+6);v->sample_count=samples;v->flags=get16(p+10);v->xyz_be=p+12;return GW_OK;}
/* 将振动采集结束字段按 V3 大端格式写入调用方缓冲区。 */
gw_status_t gw_v3_vibration_end_encode(const gw_v3_vibration_end_t *v,uint8_t *o,size_t n)
{if(!v||!o)return GW_ERR_INVALID_ARG;if(n<GW_V3_VIBRATION_END_SIZE)return GW_ERR_OVERFLOW;put32(o,v->capture_id);put32(o+4,v->total_packets);put32(o+8,v->total_samples);put32(o+12,v->data_bytes);put32(o+16,v->data_crc32);return GW_OK;}
/* 检查 V3 振动采集结束载荷长度，按线格式读取字段。 */
gw_status_t gw_v3_vibration_end_decode(const uint8_t *p,uint16_t n,gw_v3_vibration_end_t *v)
{if(!p||!v||n!=GW_V3_VIBRATION_END_SIZE)return GW_ERR_INVALID_ARG;v->capture_id=get32(p);v->total_packets=get32(p+4);v->total_samples=get32(p+8);v->data_bytes=get32(p+12);v->data_crc32=get32(p+16);return GW_OK;}

/* 将历史查询字段按 V3 大端格式写入调用方缓冲区。 */
gw_status_t gw_v3_history_query_encode(const gw_v3_history_query_t *v,uint8_t *o,size_t n)
{if(!v||!o)return GW_ERR_INVALID_ARG;if(n<GW_V3_HISTORY_QUERY_SIZE)return GW_ERR_OVERFLOW;put64(o,v->from_timestamp_ms);put64(o+8,v->to_timestamp_ms);o[16]=v->record_type;o[17]=v->flags;put16(o+18,v->limit);put32(o+20,v->cursor);return GW_OK;}
/* 检查 V3 历史查询载荷长度，按线格式读取字段。 */
gw_status_t gw_v3_history_query_decode(const uint8_t *p,uint16_t n,gw_v3_history_query_t *v)
{if(!p||!v||n!=GW_V3_HISTORY_QUERY_SIZE)return GW_ERR_INVALID_ARG;v->from_timestamp_ms=get64(p);v->to_timestamp_ms=get64(p+8);v->record_type=p[16];v->flags=p[17];v->limit=get16(p+18);v->cursor=get32(p+20);return GW_OK;}
/* 将历史记录字段按 V3 大端格式写入调用方缓冲区。 */
gw_status_t gw_v3_history_data_encode(const gw_v3_history_data_t *v,uint8_t *o,size_t n,uint16_t *out_n)
{if(!v||!o||!out_n||(!v->data&&v->data_length))return GW_ERR_INVALID_ARG;if(v->data_length>GW_V3_MAX_PAYLOAD-GW_V3_HISTORY_DATA_HEADER_SIZE)return GW_ERR_OVERFLOW;if(n<GW_V3_HISTORY_DATA_HEADER_SIZE+v->data_length)return GW_ERR_OVERFLOW;put64(o,v->record_id);put64(o+8,v->timestamp_ms);o[16]=v->record_type;o[17]=v->flags;put16(o+18,v->data_length);if(v->data_length)memcpy(o+20,v->data,v->data_length);*out_n=(uint16_t)(20u+v->data_length);return GW_OK;}
/* 检查 V3 历史记录载荷长度，按线格式读取字段。 */
gw_status_t gw_v3_history_data_decode(const uint8_t *p,uint16_t n,gw_v3_history_data_t *v)
{uint16_t bytes;if(!p||!v||n<GW_V3_HISTORY_DATA_HEADER_SIZE)return GW_ERR_INVALID_ARG;bytes=get16(p+18);if((uint32_t)n!=20u+bytes)return GW_ERR_INVALID_ARG;v->record_id=get64(p);v->timestamp_ms=get64(p+8);v->record_type=p[16];v->flags=p[17];v->data_length=bytes;v->data=p+20;return GW_OK;}

/* 将报警状态字段按 V3 大端格式写入调用方缓冲区。 */
gw_status_t gw_v3_alarm_encode(const gw_v3_alarm_t *v,uint8_t *o,size_t n)
{if(!v||!o)return GW_ERR_INVALID_ARG;if(n<GW_V3_ALARM_SIZE)return GW_ERR_OVERFLOW;put32(o,v->alarm_id);put32(o+4,v->timestamp_ms);put16(o+8,v->alarm_type);o[10]=v->level;o[11]=v->state;put32(o+12,(uint32_t)v->value);put32(o+16,(uint32_t)v->threshold);return GW_OK;}
/* 检查 V3 报警状态载荷长度，按线格式读取字段。 */
gw_status_t gw_v3_alarm_decode(const uint8_t *p,uint16_t n,gw_v3_alarm_t *v)
{if(!p||!v||n!=GW_V3_ALARM_SIZE)return GW_ERR_INVALID_ARG;v->alarm_id=get32(p);v->timestamp_ms=get32(p+4);v->alarm_type=get16(p+8);v->level=p[10];v->state=p[11];v->value=(int32_t)get32(p+12);v->threshold=(int32_t)get32(p+16);return GW_OK;}
/* 将CAN 数据字段按 V3 大端格式写入调用方缓冲区。 */
gw_status_t gw_v3_can_data_encode(const gw_v3_can_data_t *v,uint8_t *o,size_t n,uint16_t *out_n)
{if(!v||!o||!out_n||(!v->data&&v->data_length))return GW_ERR_INVALID_ARG;if(v->data_length>GW_V3_CAN_MAX_DATA_BYTES)return GW_ERR_OVERFLOW;if(n<GW_V3_CAN_HEADER_SIZE+v->data_length)return GW_ERR_OVERFLOW;put32(o,v->timestamp_ms);put32(o+4,v->can_id);o[8]=v->flags;o[9]=v->data_length;put16(o+10,0u);if(v->data_length)memcpy(o+12,v->data,v->data_length);*out_n=(uint16_t)(12u+v->data_length);return GW_OK;}
/* 检查 V3 CAN 数据载荷长度，按线格式读取字段。 */
gw_status_t gw_v3_can_data_decode(const uint8_t *p,uint16_t n,gw_v3_can_data_t *v)
{uint8_t bytes;if(!p||!v||n<GW_V3_CAN_HEADER_SIZE)return GW_ERR_INVALID_ARG;bytes=p[9];if(bytes>GW_V3_CAN_MAX_DATA_BYTES||(uint32_t)n!=12u+bytes||get16(p+10)!=0u)return GW_ERR_INVALID_ARG;v->timestamp_ms=get32(p);v->can_id=get32(p+4);v->flags=p[8];v->data_length=bytes;v->data=p+12;return GW_OK;}

/* 将OTA 开始字段按 V3 大端格式写入调用方缓冲区。 */
gw_status_t gw_v3_ota_start_encode(const gw_v3_ota_start_t *v,uint8_t *o,size_t n)
{if(!v||!o||!v->manifest)return GW_ERR_INVALID_ARG;if(n<GW_V3_OTA_START_SIZE)return GW_ERR_OVERFLOW;put32(o,v->transfer_id);memcpy(o+4,v->manifest,GW_V3_OTA_MANIFEST_SIZE);return GW_OK;}
/* 检查 V3 OTA 开始载荷长度，按线格式读取字段。 */
gw_status_t gw_v3_ota_start_decode(const uint8_t *p,uint16_t n,gw_v3_ota_start_t *v)
{if(!p||!v||n!=GW_V3_OTA_START_SIZE)return GW_ERR_INVALID_ARG;v->transfer_id=get32(p);v->manifest=p+4;return GW_OK;}
/* 将OTA 数据块字段按 V3 大端格式写入调用方缓冲区。 */
gw_status_t gw_v3_ota_chunk_encode(const gw_v3_ota_chunk_t *v,uint8_t *o,size_t n,uint16_t *out_n)
{if(!v||!o||!out_n||(!v->data&&v->data_length))return GW_ERR_INVALID_ARG;if(v->data_length>GW_V3_OTA_MAX_CHUNK_BYTES)return GW_ERR_OVERFLOW;if(n<GW_V3_OTA_CHUNK_HEADER_SIZE+v->data_length)return GW_ERR_OVERFLOW;put32(o,v->transfer_id);put32(o+4,v->packet_seq);put32(o+8,v->offset);if(v->data_length)memcpy(o+12,v->data,v->data_length);*out_n=(uint16_t)(12u+v->data_length);return GW_OK;}
/* 检查 V3 OTA 数据块载荷长度，按线格式读取字段。 */
gw_status_t gw_v3_ota_chunk_decode(const uint8_t *p,uint16_t n,gw_v3_ota_chunk_t *v)
{if(!p||!v||n<GW_V3_OTA_CHUNK_HEADER_SIZE)return GW_ERR_INVALID_ARG;v->transfer_id=get32(p);v->packet_seq=get32(p+4);v->offset=get32(p+8);v->data_length=(uint16_t)(n-12u);v->data=p+12;return GW_OK;}
/* 将OTA 传输结束字段按 V3 大端格式写入调用方缓冲区。 */
gw_status_t gw_v3_ota_end_encode(const gw_v3_ota_end_t *v,uint8_t *o,size_t n)
{if(!v||!o)return GW_ERR_INVALID_ARG;if(n<GW_V3_OTA_END_SIZE)return GW_ERR_OVERFLOW;put32(o,v->transfer_id);put32(o+4,v->firmware_size);put32(o+8,v->firmware_crc32);memcpy(o+12,v->firmware_sha256,32u);return GW_OK;}
/* 检查 V3 OTA 传输结束载荷长度，按线格式读取字段。 */
gw_status_t gw_v3_ota_end_decode(const uint8_t *p,uint16_t n,gw_v3_ota_end_t *v)
{if(!p||!v||n!=GW_V3_OTA_END_SIZE)return GW_ERR_INVALID_ARG;v->transfer_id=get32(p);v->firmware_size=get32(p+4);v->firmware_crc32=get32(p+8);memcpy(v->firmware_sha256,p+12,32u);return GW_OK;}

/* 将离线补传查询字段按 V3 大端格式写入调用方缓冲区。 */
gw_status_t gw_v3_offline_query_encode(const gw_v3_offline_query_t *v,uint8_t *o,size_t n)
{if(!v||!o)return GW_ERR_INVALID_ARG;if(n<GW_V3_OFFLINE_QUERY_SIZE)return GW_ERR_OVERFLOW;o[0]=v->record_type;o[1]=v->flags;put16(o+2,0u);put64(o+4,v->first_record_id);put32(o+12,v->record_count);return GW_OK;}
/* 检查 V3 离线补传查询载荷长度，按线格式读取字段。 */
gw_status_t gw_v3_offline_query_decode(const uint8_t *p,uint16_t n,gw_v3_offline_query_t *v)
{if(!p||!v||n!=GW_V3_OFFLINE_QUERY_SIZE||get16(p+2)!=0u)return GW_ERR_INVALID_ARG;v->record_type=p[0];v->flags=p[1];v->first_record_id=get64(p+4);v->record_count=get32(p+12);return GW_OK;}
/* 将离线补传完成字段按 V3 大端格式写入调用方缓冲区。 */
gw_status_t gw_v3_offline_complete_encode(const gw_v3_offline_complete_t *v,uint8_t *o,size_t n)
{if(!v||!o)return GW_ERR_INVALID_ARG;if(n<GW_V3_OFFLINE_COMPLETE_SIZE)return GW_ERR_OVERFLOW;o[0]=v->record_type;o[1]=v->result_code;put16(o+2,0u);put64(o+4,v->confirmed_record_id);put64(o+12,v->next_record_id);put32(o+20,v->missing_count);return GW_OK;}
/* 检查 V3 离线补传完成载荷长度，按线格式读取字段。 */
gw_status_t gw_v3_offline_complete_decode(const uint8_t *p,uint16_t n,gw_v3_offline_complete_t *v)
{if(!p||!v||n!=GW_V3_OFFLINE_COMPLETE_SIZE||get16(p+2)!=0u)return GW_ERR_INVALID_ARG;v->record_type=p[0];v->result_code=p[1];v->confirmed_record_id=get64(p+4);v->next_record_id=get64(p+12);v->missing_count=get32(p+20);return GW_OK;}
