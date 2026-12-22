/**
 ******************************************************************************
 * @file    gw_v3_protocol.h
 * @brief   V3 帧与业务载荷编解码接口
 * @details 声明类型、参数及调用接口。检查帧头、长度和 CRC，按协议字节序转换注册、遥测、录音及控制字段。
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
#ifndef GW_V3_PROTOCOL_H
#define GW_V3_PROTOCOL_H

#include "gw_error.h"
#include <stddef.h>
#include <stdint.h>

/* V3 帧头及业务载荷按网络字节序编码，长度字段不包含帧头和 CRC。 */

#define GW_V3_MAGIC_0 0xFFu
#define GW_V3_MAGIC_1 0xFFu
#define GW_V3_VERSION 0x03u
#define GW_V3_HEADER_SIZE 16u
#define GW_V3_OVERHEAD 18u
#define GW_V3_MAX_PAYLOAD 814u
#define GW_V3_MAX_FRAME (GW_V3_OVERHEAD + GW_V3_MAX_PAYLOAD)

#define GW_V3_FLAG_ACK_REQUIRED 0x01u
#define GW_V3_FLAG_RESPONSE 0x02u
#define GW_V3_FLAG_ERROR 0x04u
#define GW_V3_FLAG_RETRANSMIT 0x08u
#define GW_V3_FLAG_OFFLINE 0x10u
#define GW_V3_KNOWN_FLAGS 0x1Fu

#define GW_V3_AUDIO_REQUEST_SIZE 16u
#define GW_V3_AUDIO_CHUNK_HEADER_SIZE 14u
#define GW_V3_AUDIO_END_SIZE 20u
#define GW_V3_ACK_SIZE 20u
#define GW_V3_ERROR_SIZE 8u
#define GW_V3_REGISTER_SIZE 16u
#define GW_V3_HEARTBEAT_SIZE 16u
#define GW_V3_DIAGNOSTICS_SIZE 84u
#define GW_V3_DIAGNOSTICS_MAGIC 0x44470108u
#define GW_V3_TELEMETRY_SIZE 48u
/*
 * 每包 224 个样本：448 B PCM + 14 B 音频头 + 18 B V3 帧开销，共 480 B。
 * ESP8266 AT 2.2.0 的 512 B RAW 发布临界长度曾出现间歇超时，保留余量。
 */
#define GW_V3_AUDIO_SAMPLES_PER_CHUNK 400u
#define GW_V3_AUDIO_MAX_PCM_BYTES (GW_V3_MAX_PAYLOAD - GW_V3_AUDIO_CHUNK_HEADER_SIZE)

/* V3 业务命令的固定载荷长度；与前后端解码器保持一致。 */
#define GW_V3_RUN_CONTROL_SIZE 4u
#define GW_V3_CONFIG_SIZE 16u
#define GW_V3_VIBRATION_REQUEST_SIZE 16u
#define GW_V3_VIBRATION_CHUNK_HEADER_SIZE 12u
#define GW_V3_VIBRATION_END_SIZE 20u
#define GW_V3_HISTORY_QUERY_SIZE 24u
#define GW_V3_HISTORY_DATA_HEADER_SIZE 20u
#define GW_V3_ALARM_SIZE 20u
#define GW_V3_CAN_HEADER_SIZE 12u
#define GW_V3_OTA_MANIFEST_SIZE 66u
#define GW_V3_OTA_START_SIZE (4u + GW_V3_OTA_MANIFEST_SIZE)
#define GW_V3_OTA_CHUNK_HEADER_SIZE 12u
#define GW_V3_OTA_END_SIZE 44u
#define GW_V3_OFFLINE_QUERY_SIZE 16u
#define GW_V3_OFFLINE_COMPLETE_SIZE 24u
#define GW_V3_VIBRATION_MAX_SAMPLES ((GW_V3_MAX_PAYLOAD - GW_V3_VIBRATION_CHUNK_HEADER_SIZE) / 6u)
#define GW_V3_CAN_MAX_DATA_BYTES 64u
#define GW_V3_OTA_MAX_CHUNK_BYTES (GW_V3_MAX_PAYLOAD - GW_V3_OTA_CHUNK_HEADER_SIZE)

#define GW_V3_VIBRATION_FLAG_FIFO_OVERRUN 0x0001u

#define GW_V3_RUN_ACTION_START 1u
#define GW_V3_RUN_ACTION_STOP 2u
#define GW_V3_RUN_ACTION_RESET 3u

#define GW_V3_TARGET_SENSOR 0x01u
#define GW_V3_TARGET_AUDIO 0x02u
#define GW_V3_TARGET_NETWORK 0x04u
#define GW_V3_TARGET_ALL 0xFFu

#define GW_V3_CAP_TELEMETRY 0x0001u
#define GW_V3_CAP_AUDIO_CAPTURE 0x0002u
#define GW_V3_CAP_RELIABLE_UPLOAD 0x0004u
#define GW_V3_CAP_OTA_DATA_PLANE 0x0008u

typedef enum {
    GW_V3_CMD_REGISTER = 0x8001,
    GW_V3_CMD_RUN_CONTROL = 0x8002,
    GW_V3_CMD_HEARTBEAT = 0x8003,
    GW_V3_CMD_TELEMETRY = 0x8004,
    GW_V3_CMD_CONFIG = 0x8005,
    GW_V3_CMD_VIBRATION_REQUEST = 0x8006,
    GW_V3_CMD_VIBRATION_CHUNK = 0x8007,
    GW_V3_CMD_VIBRATION_END = 0x8008,
    GW_V3_CMD_AUDIO_REQUEST = 0x8009,
    GW_V3_CMD_AUDIO_CHUNK = 0x800A,
    GW_V3_CMD_AUDIO_END = 0x800B,
    GW_V3_CMD_HISTORY_QUERY = 0x800C,
    GW_V3_CMD_HISTORY_DATA = 0x800D,
    GW_V3_CMD_ALARM = 0x800E,
    GW_V3_CMD_CAN_DATA = 0x800F,
    GW_V3_CMD_OTA_START = 0x8010,
    GW_V3_CMD_OTA_CHUNK = 0x8011,
    GW_V3_CMD_OTA_END = 0x8012,
    GW_V3_CMD_ACK = 0x8013,
    GW_V3_CMD_ERROR = 0x8014,
    GW_V3_CMD_OFFLINE_PROGRESS = 0x8015,
    GW_V3_CMD_OFFLINE_COMPLETE = 0x8016,
    GW_V3_CMD_SIGNAL_SUMMARY = 0x8017,
    GW_V3_CMD_SIGNAL_CALIBRATION = 0x8018
} gw_v3_command_t;

typedef enum {
    GW_V3_RESULT_OK = 0,
    GW_V3_RESULT_DUPLICATE = 1,
    GW_V3_RESULT_BUSY = 2,
    GW_V3_RESULT_BAD_PAYLOAD = 3,
    GW_V3_RESULT_STORAGE_ERROR = 4,
    GW_V3_RESULT_SEQUENCE_ERROR = 5,
    GW_V3_RESULT_CRC_ERROR = 6,
    GW_V3_RESULT_UNSUPPORTED_COMMAND = 7,
    GW_V3_RESULT_NOT_READY = 8
} gw_v3_result_t;

typedef struct {
    uint8_t flags;
    uint32_t device_id;
    uint32_t sequence;
    uint16_t command;
    uint16_t payload_length;
    const uint8_t *payload;
} gw_v3_frame_t;

typedef struct {
    uint32_t capture_id;
    uint32_t duration_ms;
    uint32_t sample_rate_hz;
    uint8_t sample_format;
    uint8_t channels;
    uint16_t options;
} gw_v3_audio_request_t;

typedef struct {
    uint32_t capture_id;
    uint16_t packet_seq;
    uint16_t total_packets;
    uint16_t sample_rate_hz;
    uint8_t sample_format;
    uint8_t channels;
    uint16_t sample_count;
    const uint8_t *pcm_be;
} gw_v3_audio_chunk_t;

typedef struct {
    uint32_t capture_id;
    uint32_t total_packets;
    uint32_t total_samples;
    uint32_t pcm_bytes;
    uint32_t pcm_crc32;
} gw_v3_audio_end_t;

typedef struct {
    uint16_t original_command;
    uint32_t original_sequence;
    uint8_t ack_type;
    uint8_t result_code;
    uint64_t object_id;
    uint32_t packet_seq;
} gw_v3_ack_t;

typedef struct {
    uint16_t original_command;
    uint32_t original_sequence;
    uint16_t error_code;
} gw_v3_error_t;

typedef struct {
    uint8_t schema;
    uint8_t hardware_model;
    uint16_t capabilities;
    uint32_t firmware_version;
    uint32_t boot_id;
    uint32_t reset_reason;
} gw_v3_register_t;

typedef struct {
    uint32_t uptime_ms;
    uint8_t wifi_online;
    uint8_t mqtt_online;
    uint8_t audio_state;
    uint8_t reserved;
    uint32_t offline_records;
    int32_t last_error;
} gw_v3_heartbeat_t;

/* Optional v1 heartbeat trailer, eight tasks in gateway heartbeat order. */
typedef struct {
    uint32_t reset_reason, boot_id, offline_capacity_bytes, offline_free_bytes;
    uint32_t offline_overwritten, fault_log_drops, stale_mask;
    uint32_t log_drops, sensor_drops, audio_pool_failures, audio_queue_drops;
    uint32_t esp_reset_count, stack_low_mask;
    uint16_t stack_warning_words, stack_critical_words;
    uint16_t log_queue_peak, sensor_queue_peak, audio_pool_peak, storage_ready;
    uint16_t stack_min_words[8];
} gw_v3_diagnostics_t;

/* 将设备诊断字段按 V3 大端格式写入调用方缓冲区。 */
gw_status_t gw_v3_diagnostics_encode(const gw_v3_diagnostics_t *value, uint8_t *out, size_t capacity);
/* 检查 V3 设备诊断载荷长度，按线格式读取字段。 */
gw_status_t gw_v3_diagnostics_decode(const uint8_t *payload, uint16_t length, gw_v3_diagnostics_t *value);

typedef struct {
    uint32_t timestamp_ms;
    uint16_t valid_mask;
    int16_t temperature_centi_c;
    uint16_t humidity_centi_pct;
    uint16_t cpu_centi_pct;
    uint32_t vibration_x_mg;
    uint32_t vibration_y_mg;
    uint32_t vibration_z_mg;
    uint32_t vibration_total_mg;
    uint32_t vibration_peak_mg;
    uint32_t audio_rms_pcm;
    uint32_t audio_peak_pcm;
    uint32_t audio_samples;
    uint32_t fifo_overruns;
} gw_v3_telemetry_t;

typedef struct {
    uint8_t action;
    uint8_t target_mask;
    uint16_t options;
} gw_v3_run_control_t;

typedef struct {
    uint32_t telemetry_period_ms;
    uint16_t vibration_odr_hz;
    uint8_t vibration_watermark;
    uint8_t flags;
    uint32_t vibration_threshold_mg;
    uint32_t audio_threshold_pcm;
} gw_v3_config_t;

typedef struct {
    uint32_t capture_id;
    uint32_t duration_ms;
    uint16_t sample_rate_hz;
    uint8_t range_g;
    uint8_t sample_format;
    uint32_t options;
} gw_v3_vibration_request_t;

typedef struct {
    uint32_t capture_id;
    uint16_t packet_seq;
    uint16_t total_packets;
    uint16_t sample_count;
    uint16_t flags;
    const uint8_t *xyz_be;
} gw_v3_vibration_chunk_t;

typedef struct {
    uint32_t capture_id;
    uint32_t total_packets;
    uint32_t total_samples;
    uint32_t data_bytes;
    uint32_t data_crc32;
} gw_v3_vibration_end_t;

typedef struct {
    uint64_t from_timestamp_ms;
    uint64_t to_timestamp_ms;
    uint8_t record_type;
    uint8_t flags;
    uint16_t limit;
    uint32_t cursor;
} gw_v3_history_query_t;

typedef struct {
    uint64_t record_id;
    uint64_t timestamp_ms;
    uint8_t record_type;
    uint8_t flags;
    uint16_t data_length;
    const uint8_t *data;
} gw_v3_history_data_t;

typedef struct {
    uint32_t alarm_id;
    uint32_t timestamp_ms;
    uint16_t alarm_type;
    uint8_t level;
    uint8_t state;
    int32_t value;
    int32_t threshold;
} gw_v3_alarm_t;

typedef struct {
    uint32_t timestamp_ms;
    uint32_t can_id;
    uint8_t flags;
    uint8_t data_length;
    const uint8_t *data;
} gw_v3_can_data_t;

typedef struct {
    uint32_t transfer_id;
    const uint8_t *manifest;
} gw_v3_ota_start_t;

typedef struct {
    uint32_t transfer_id;
    uint32_t packet_seq;
    uint32_t offset;
    uint16_t data_length;
    const uint8_t *data;
} gw_v3_ota_chunk_t;

typedef struct {
    uint32_t transfer_id;
    uint32_t firmware_size;
    uint32_t firmware_crc32;
    uint8_t firmware_sha256[32];
} gw_v3_ota_end_t;

typedef struct {
    uint8_t record_type;
    uint8_t flags;
    uint64_t first_record_id;
    uint32_t record_count;
} gw_v3_offline_query_t;

typedef struct {
    uint8_t record_type;
    uint8_t result_code;
    uint64_t confirmed_record_id;
    uint64_t next_record_id;
    uint32_t missing_count;
} gw_v3_offline_complete_t;

/* 检查 V3 命令编号是否在协议允许范围内。 */
uint8_t gw_v3_command_is_defined(uint16_t command);
/* 写入 V3 帧头、载荷和 CRC，输出总长度供传输。 */
gw_status_t gw_v3_frame_encode(uint8_t flags, uint32_t device_id, uint32_t sequence,
                               uint16_t command, const uint8_t *payload,
                               uint16_t payload_length, uint8_t *output,
                               size_t capacity, size_t *output_length);
/* 检查 V3 帧头和长度，CRC 通过后交付载荷视图。 */
gw_status_t gw_v3_frame_decode(const uint8_t *buffer, size_t length, gw_v3_frame_t *frame);
/* 将录音请求字段按 V3 大端格式写入调用方缓冲区。 */
gw_status_t gw_v3_audio_request_encode(const gw_v3_audio_request_t *value, uint8_t *out, size_t capacity);
/* 检查 V3 录音请求载荷长度，按线格式读取字段。 */
gw_status_t gw_v3_audio_request_decode(const uint8_t *payload, uint16_t length, gw_v3_audio_request_t *value);
/* 将PCM 分包字段按 V3 大端格式写入调用方缓冲区。 */
gw_status_t gw_v3_audio_chunk_encode(const gw_v3_audio_chunk_t *value, uint8_t *out, size_t capacity, uint16_t *output_length);
/* 检查 V3 PCM 分包载荷长度，按线格式读取字段。 */
gw_status_t gw_v3_audio_chunk_decode(const uint8_t *payload, uint16_t length, gw_v3_audio_chunk_t *value);
/* 将录音结束字段按 V3 大端格式写入调用方缓冲区。 */
gw_status_t gw_v3_audio_end_encode(const gw_v3_audio_end_t *value, uint8_t *out, size_t capacity);
/* 检查 V3 录音结束载荷长度，按线格式读取字段。 */
gw_status_t gw_v3_audio_end_decode(const uint8_t *payload, uint16_t length, gw_v3_audio_end_t *value);
/* 将业务 ACK字段按 V3 大端格式写入调用方缓冲区。 */
gw_status_t gw_v3_ack_encode(const gw_v3_ack_t *value, uint8_t *out, size_t capacity);
/* 检查 V3 业务 ACK载荷长度，按线格式读取字段。 */
gw_status_t gw_v3_ack_decode(const uint8_t *payload, uint16_t length, gw_v3_ack_t *value);
/* 将协议错误字段按 V3 大端格式写入调用方缓冲区。 */
gw_status_t gw_v3_error_encode(const gw_v3_error_t *value, uint8_t *out, size_t capacity);
/* 检查 V3 协议错误载荷长度，按线格式读取字段。 */
gw_status_t gw_v3_error_decode(const uint8_t *payload, uint16_t length, gw_v3_error_t *value);
/* 将设备注册字段按 V3 大端格式写入调用方缓冲区。 */
gw_status_t gw_v3_register_encode(const gw_v3_register_t *value, uint8_t *out, size_t capacity);
/* 检查 V3 设备注册载荷长度，按线格式读取字段。 */
gw_status_t gw_v3_register_decode(const uint8_t *payload, uint16_t length, gw_v3_register_t *value);
/* 将设备心跳字段按 V3 大端格式写入调用方缓冲区。 */
gw_status_t gw_v3_heartbeat_encode(const gw_v3_heartbeat_t *value, uint8_t *out, size_t capacity);
/* 检查 V3 设备心跳载荷长度，按线格式读取字段。 */
gw_status_t gw_v3_heartbeat_decode(const uint8_t *payload, uint16_t length, gw_v3_heartbeat_t *value);
/* 将监测遥测字段按 V3 大端格式写入调用方缓冲区。 */
gw_status_t gw_v3_telemetry_encode(const gw_v3_telemetry_t *value, uint8_t *out, size_t capacity);
/* 检查 V3 监测遥测载荷长度，按线格式读取字段。 */
gw_status_t gw_v3_telemetry_decode(const uint8_t *payload, uint16_t length, gw_v3_telemetry_t *value);
/* 将运行控制字段按 V3 大端格式写入调用方缓冲区。 */
gw_status_t gw_v3_run_control_encode(const gw_v3_run_control_t *value, uint8_t *out, size_t capacity);
/* 检查 V3 运行控制载荷长度，按线格式读取字段。 */
gw_status_t gw_v3_run_control_decode(const uint8_t *payload, uint16_t length, gw_v3_run_control_t *value);
/* 将设备配置字段按 V3 大端格式写入调用方缓冲区。 */
gw_status_t gw_v3_config_encode(const gw_v3_config_t *value, uint8_t *out, size_t capacity);
/* 检查 V3 设备配置载荷长度，按线格式读取字段。 */
gw_status_t gw_v3_config_decode(const uint8_t *payload, uint16_t length, gw_v3_config_t *value);
/* 将振动采集请求字段按 V3 大端格式写入调用方缓冲区。 */
gw_status_t gw_v3_vibration_request_encode(const gw_v3_vibration_request_t *value, uint8_t *out, size_t capacity);
/* 检查 V3 振动采集请求载荷长度，按线格式读取字段。 */
gw_status_t gw_v3_vibration_request_decode(const uint8_t *payload, uint16_t length, gw_v3_vibration_request_t *value);
/* 将XYZ 分包字段按 V3 大端格式写入调用方缓冲区。 */
gw_status_t gw_v3_vibration_chunk_encode(const gw_v3_vibration_chunk_t *value, uint8_t *out, size_t capacity, uint16_t *output_length);
/* 检查 V3 XYZ 分包载荷长度，按线格式读取字段。 */
gw_status_t gw_v3_vibration_chunk_decode(const uint8_t *payload, uint16_t length, gw_v3_vibration_chunk_t *value);
/* 将振动采集结束字段按 V3 大端格式写入调用方缓冲区。 */
gw_status_t gw_v3_vibration_end_encode(const gw_v3_vibration_end_t *value, uint8_t *out, size_t capacity);
/* 检查 V3 振动采集结束载荷长度，按线格式读取字段。 */
gw_status_t gw_v3_vibration_end_decode(const uint8_t *payload, uint16_t length, gw_v3_vibration_end_t *value);
/* 将历史查询字段按 V3 大端格式写入调用方缓冲区。 */
gw_status_t gw_v3_history_query_encode(const gw_v3_history_query_t *value, uint8_t *out, size_t capacity);
/* 检查 V3 历史查询载荷长度，按线格式读取字段。 */
gw_status_t gw_v3_history_query_decode(const uint8_t *payload, uint16_t length, gw_v3_history_query_t *value);
/* 将历史记录字段按 V3 大端格式写入调用方缓冲区。 */
gw_status_t gw_v3_history_data_encode(const gw_v3_history_data_t *value, uint8_t *out, size_t capacity, uint16_t *output_length);
/* 检查 V3 历史记录载荷长度，按线格式读取字段。 */
gw_status_t gw_v3_history_data_decode(const uint8_t *payload, uint16_t length, gw_v3_history_data_t *value);
/* 将报警状态字段按 V3 大端格式写入调用方缓冲区。 */
gw_status_t gw_v3_alarm_encode(const gw_v3_alarm_t *value, uint8_t *out, size_t capacity);
/* 检查 V3 报警状态载荷长度，按线格式读取字段。 */
gw_status_t gw_v3_alarm_decode(const uint8_t *payload, uint16_t length, gw_v3_alarm_t *value);
/* 将CAN 数据字段按 V3 大端格式写入调用方缓冲区。 */
gw_status_t gw_v3_can_data_encode(const gw_v3_can_data_t *value, uint8_t *out, size_t capacity, uint16_t *output_length);
/* 检查 V3 CAN 数据载荷长度，按线格式读取字段。 */
gw_status_t gw_v3_can_data_decode(const uint8_t *payload, uint16_t length, gw_v3_can_data_t *value);
/* 将OTA 开始字段按 V3 大端格式写入调用方缓冲区。 */
gw_status_t gw_v3_ota_start_encode(const gw_v3_ota_start_t *value, uint8_t *out, size_t capacity);
/* 检查 V3 OTA 开始载荷长度，按线格式读取字段。 */
gw_status_t gw_v3_ota_start_decode(const uint8_t *payload, uint16_t length, gw_v3_ota_start_t *value);
/* 将OTA 数据块字段按 V3 大端格式写入调用方缓冲区。 */
gw_status_t gw_v3_ota_chunk_encode(const gw_v3_ota_chunk_t *value, uint8_t *out, size_t capacity, uint16_t *output_length);
/* 检查 V3 OTA 数据块载荷长度，按线格式读取字段。 */
gw_status_t gw_v3_ota_chunk_decode(const uint8_t *payload, uint16_t length, gw_v3_ota_chunk_t *value);
/* 将OTA 传输结束字段按 V3 大端格式写入调用方缓冲区。 */
gw_status_t gw_v3_ota_end_encode(const gw_v3_ota_end_t *value, uint8_t *out, size_t capacity);
/* 检查 V3 OTA 传输结束载荷长度，按线格式读取字段。 */
gw_status_t gw_v3_ota_end_decode(const uint8_t *payload, uint16_t length, gw_v3_ota_end_t *value);
/* 将离线补传查询字段按 V3 大端格式写入调用方缓冲区。 */
gw_status_t gw_v3_offline_query_encode(const gw_v3_offline_query_t *value, uint8_t *out, size_t capacity);
/* 检查 V3 离线补传查询载荷长度，按线格式读取字段。 */
gw_status_t gw_v3_offline_query_decode(const uint8_t *payload, uint16_t length, gw_v3_offline_query_t *value);
/* 将离线补传完成字段按 V3 大端格式写入调用方缓冲区。 */
gw_status_t gw_v3_offline_complete_encode(const gw_v3_offline_complete_t *value, uint8_t *out, size_t capacity);
/* 检查 V3 离线补传完成载荷长度，按线格式读取字段。 */
gw_status_t gw_v3_offline_complete_decode(const uint8_t *payload, uint16_t length, gw_v3_offline_complete_t *value);

#endif
