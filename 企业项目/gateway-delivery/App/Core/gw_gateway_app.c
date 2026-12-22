/**
 ******************************************************************************
 * @file    gw_gateway_app.c
 * @brief   网关任务与业务组织
 * @details 建立任务和消息对象，协调采集、遥测、录音、存储、联网及运行监督。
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
/* 设备端任务与数据路径
 * gw_gateway_app_run 创建队列和业务任务，gateway_*_task 定义各任务的运行循环。
 * AudioTask 将 PCM 分流至历史环和处理队列。EventRecorder 生成录音快照。
 * StorageTask 保存录音和离线记录，NetworkTask 负责 MQTT 上报。
 * ProcessTask 生成 FFT 和融合结果，gateway_signal_publish 上报声振摘要。
 * gateway_v3_handle_downlink 分派 OTA 请求，Bootloader 负责重启后的镜像安装和回滚。
 */
#include "gw_gateway_app.h"

#include "bsp_ext_sram.h"
#include "audio_block_pool.h"
#include "gw_audio_upload_policy.h"
#include "audio_upload_window.h"
#include "audio_event_recorder.h"
#include "audio_event_store.h"
#include "audio_ring.h"
#include "cmsis_os.h"
#include "event_groups.h"
#include "queue.h"
#include "semphr.h"
#include "task.h"
#include "gw_adxl345.h"
#include "gw_config.h"
#include "gw_data_model.h"
#include "gw_dht11.h"
#include "gw_esp8266.h"
#include "gw_runtime_stats.h"
#include "gw_inmp441.h"
#include "gw_mqtt_rx.h"
#include "gw_offline_store.h"
#include "gw_ota_recovery.h"
#include "gw_ota_storage.h"
#include "gw_ota_transport.h"
#include "gw_v3_protocol.h"
#include "gw_crc.h"
#include "gw_spi_nor.h"
#include "gw_ssd1306.h"
#include "gw_watchdog.h"
#include "gw_stack_monitor.h"
#include "gw_audio_dsp.h"
#include "gw_signal_protocol.h"
#include "gw_vibration_features.h"
#include "gw_signal_window.h"
#include "gw_fusion_detect.h"
#include "main.h"
#include "ota_layout.h"
#ifdef GW_HEAP_BENCH
#include "mcu_bench.h"
#endif

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* FreeRTOS 网关任务与跨任务数据调度。
 * SensorTask 读取 DHT11/ADXL345；AudioTask 处理 I2S DMA。
 * NetworkTask 独占 ESP8266；StorageTask 独占 NOR。
 * DHT11 周期 2 s；ADXL345 使用 100 Hz ODR、FIFO stream。
 * 阻塞式外设访问留在资源所有者任务，数据经队列和任务通知传递。
 */

#if GW_AUDIO_FFT_ENABLE
static QueueHandle_t s_signal_audio_queue;
static StaticQueue_t s_signal_audio_control;
static uint32_t s_signal_audio_storage[(sizeof(gw_audio_features_t) + 3u) / 4u];
static uint8_t s_signal_dsp_ready;
#endif
#if GW_AUDIO_FFT_ENABLE || GW_VIBRATION_FEATURE_ENABLE
typedef struct {
    gw_signal_window_result_t window;
#if GW_FUSION_DETECT_ENABLE
    gw_fusion_result_t fusion;
#endif
} gateway_signal_window_snapshot_t;
static gw_signal_windows_t s_signal_windows;
static gateway_signal_window_snapshot_t s_signal_last_snapshot;
static QueueHandle_t s_signal_window_queue;
static StaticQueue_t s_signal_window_control;
static uint32_t s_signal_window_storage[(sizeof(gateway_signal_window_snapshot_t)+3u)/4u];
#endif
#if GW_VIBRATION_FEATURE_ENABLE
static gw_vibration_clock_t s_signal_vibration_clock;
static uint32_t s_signal_vibration_fault_epoch, s_signal_vibration_recovery;
#endif
#if GW_FUSION_DETECT_ENABLE
typedef struct { uint32_t sequence, boot_id; uint16_t windows; } gateway_calibration_request_t;
static gw_fusion_detector_t s_fusion_detector;
static uint8_t s_fusion_ready;
#if GW_FUSION_EVENT_ENABLE
typedef struct {
    uint32_t timestamp_ms;
    uint32_t score_centi;
    uint8_t raised;
} gateway_fusion_event_t;
#define GATEWAY_FUSION_EVENT_DEPTH 4u
static QueueHandle_t s_fusion_event_queue;
static StaticQueue_t s_fusion_event_control;
static gateway_fusion_event_t s_fusion_event_storage[GATEWAY_FUSION_EVENT_DEPTH];
#endif
static QueueHandle_t s_calibration_queue;
static StaticQueue_t s_calibration_control;
static uint32_t s_calibration_storage[(sizeof(gateway_calibration_request_t)+3u)/4u];
static volatile uint32_t s_calibration_sequence;
static uint16_t s_calibration_windows;
static volatile uint8_t s_calibration_seen,s_calibration_done,s_calibration_result;
#endif
static gw_ssd1306_t s_oled;
#if GW_OLED_DIRTY_REFRESH
static gw_ssd1306_text_cache_t s_oled_text_cache;
#endif
static gw_dht11_t s_dht11;
static gw_adxl345_t s_adxl345;
static gw_esp8266_t s_esp8266;
static gw_inmp441_t s_inmp441;
static gw_spi_nor_t s_spi_nor;
static volatile char s_ota_nor_failed_op;
static volatile uint32_t s_ota_nor_failed_address;
static volatile uint32_t s_ota_nor_failed_length;
static volatile int32_t s_ota_nor_failed_status;
static UART_HandleTypeDef *s_console_uart;
static I2C_HandleTypeDef *s_board_i2c;
static UART_HandleTypeDef *s_esp_uart;
static I2S_HandleTypeDef *s_audio_i2s;
extern SPI_HandleTypeDef hspi1;

/* Arm scatter-loader 符号限定当前 App 的实际镜像长度。
 * 旧固件留在内部 Flash 未使用扇区的数据不计入备份。
 */
extern uint8_t Load$$ER_IROM1$$Base;
extern uint8_t Load$$ER_IROM1$$Limit;
extern uint8_t Load$$RW_IRAM1$$Limit;
extern uint8_t Load$$RW_IRAM2$$Limit;

#define GATEWAY_LED0_GPIO_Port GPIOF
#define GATEWAY_LED0_Pin GPIO_PIN_9
#define GATEWAY_LED1_GPIO_Port GPIOF
#define GATEWAY_LED1_Pin GPIO_PIN_10
#define GATEWAY_OLED_ROWS 8u
#define GATEWAY_OLED_LINE_CHARS 21u
#if GATEWAY_OLED_ROWS != GW_SSD1306_TEXT_ROWS || GATEWAY_OLED_LINE_CHARS != GW_SSD1306_TEXT_CHARS
#error "OLED text cache and application row dimensions must match"
#endif
#define GATEWAY_WATCHDOG_TIMEOUT_MS 8000u
#define GATEWAY_ESP_RESET_LOW_MS 100u
#define GATEWAY_ESP_BOOT_WAIT_MS 2000u
#define GATEWAY_ESP_RESET_COOLDOWN_MS 30000u
#define GATEWAY_FAULT_BOOT 1u
#define GATEWAY_FAULT_TASK_STALE 2u
#define GATEWAY_FAULT_WIFI 3u
#define GATEWAY_FAULT_MQTT 4u
#define GATEWAY_FAULT_ESP_RESET 5u
#define GATEWAY_FAULT_STACK_LOW 6u
#define GATEWAY_FAULT_HEALTH_SNAPSHOT 7u
#define GATEWAY_FAULT_SIGNAL_FUSION 8u
#define GATEWAY_FAULT_SEVERITY_INFO 1u
#define GATEWAY_FAULT_SEVERITY_WARNING 2u
#define GATEWAY_ADXL_SERVICE_PERIOD_MS 100u
#define GATEWAY_ADXL_RECOVERY_FAILURES 3u
#define GATEWAY_ADXL_RECOVERY_BACKOFF_MS 1000u
#define GATEWAY_ADXL_STALE_TIMEOUT_MS 2000u
#define GATEWAY_ADXL_STARTUP_RETRIES 3u
#define GATEWAY_DHT_SAMPLE_PERIOD_MS 2000u
#define GATEWAY_VIB_FEATURE_PERIOD_MS 1000u
#define GATEWAY_VIB_WINDOW_MAX_SAMPLES 256u
#define GATEWAY_AUDIO_CHUNK_SAMPLES GW_V3_AUDIO_SAMPLES_PER_CHUNK
#define GATEWAY_AUDIO_ACK_TIMEOUT_MS 2000u
#define GATEWAY_AUDIO_MAX_RETRIES 3u
#define GATEWAY_VIBRATION_ACK_TIMEOUT_MS 2000u
#define GATEWAY_VIBRATION_MAX_RETRIES 3u
#define GATEWAY_VIBRATION_CAPTURE_MAX_DURATION_MS 60000u
#define GATEWAY_V3_DEVICE_ID 1u
/* 320000 B 外部 SRAM 快照区恰好容纳 10 秒 16 kHz PCM16 单声道。 */
#define GATEWAY_AUDIO_CAPTURE_DURATION_MS 10000u
#define GATEWAY_AUDIO_CAPTURE_SAMPLES \
    ((GATEWAY_AUDIO_CAPTURE_DURATION_MS / 1000u) * GW_INMP441_SAMPLE_RATE_HZ)
/* -40 dBFS = 32768 * 10^(-40/20) = 327.68，取整为 PCM16 RMS 328。 */
#define GATEWAY_AUDIO_AUTO_TRIGGER_THRESHOLD_PCM 328u
#define GATEWAY_AUDIO_COMMAND_BYTES 256u
#define GATEWAY_AUDIO_P2_CAPTURE_TEST_ON_BOOT 0u
#define GATEWAY_LOG_LINE_BYTES 704u
#define GATEWAY_LOG_QUEUE_LENGTH 16u
#define GATEWAY_ADXL_QUEUE_LENGTH 64u
#define GATEWAY_AUDIO_BLOCK_QUEUE_LENGTH 8u
#define GATEWAY_AUDIO_P4_EVENT_TEST_ON_BOOT 0u
#define GATEWAY_BOOT_GRACE_MS 30000u

/* 连续发布失败达到门限才触发 MQTT 重连，单次发布失败只计数。 */
#define GATEWAY_MQTT_PUBLISH_FAIL_LIMIT 3u

/* OTA 下行载荷按长度解析，载荷内的 0x0D/0x0A 不作为帧结束符。
 * Stop-and-Wait 只容许一个待处理块；队列深度 1 供 xQueueOverwrite 使用。
 * 超前发送的块被覆盖后依靠服务器超时重传。
 * 进度每确认 16 块提交一次；掉电最多重传 stride-1 块。
 */

#define GATEWAY_OTA_QUEUE_LENGTH 1u
#define GATEWAY_OTA_RESPONSE_QUEUE_LENGTH 4u
#define GATEWAY_OTA_RESPONSE_BYTES 320u
#define GATEWAY_OTA_PROGRESS_COMMIT_STRIDE 16u
#define GATEWAY_OTA_STATUS_PERIOD_MS 30000u
#define GATEWAY_OTA_DRAIN_BYTES 192u
#define GATEWAY_OTA_SERVICE_PERIOD_MS 20u
#define GATEWAY_OFFLINE_QUEUE_LENGTH 8u
#define GATEWAY_CAN_QUEUE_LENGTH 16u
#define GATEWAY_OFFLINE_V3_DATA_MAX GW_OFFLINE_RECORD_DATA_MAX
#if GATEWAY_OTA_RESPONSE_BYTES < (GW_V3_OVERHEAD + GW_V3_HISTORY_DATA_HEADER_SIZE + GW_OFFLINE_RECORD_DATA_MAX + 4u)
#error "V3 response buffer must fit a full fault record and its envelope"
#endif

/* OTA_INSTALL 后延迟复位，让 NetworkTask 发送 ACK。
 * ACK 队列不掉电保持；服务器以重启后的 STATUS/BOOT_CONFIRM 确认安装。
 */
#define GATEWAY_OTA_INSTALL_RESET_DELAY_MS 500u
/** 等 ACK 的复位等待上限；NetworkTask 未运行时仍可复位。 */
#define GATEWAY_OTA_INSTALL_RESET_MAX_MS 3000u
/** BOOT_CONFIRM 上行队列满时的最大重试次数。 */
#define GATEWAY_OTA_BOOT_CONFIRM_RETRIES 4u

/*
 * 应用优先级使用 FreeRTOS 原生 0..6 数值。I2S 采集必须高于所有可能执行
 * 阻塞式 HAL 调用的任务；监督任务只做短检查，不参与外设事务。
 */
#define GATEWAY_TASK_PRIO_AUDIO 6u
#define GATEWAY_TASK_PRIO_SUPERVISOR 5u
#define GATEWAY_TASK_PRIO_SENSOR 4u
#define GATEWAY_TASK_PRIO_EVENT_RECORDER 4u
/* Audio blocks arrive every ~8 ms; keep their consumer above blocking sensor work. */
#define GATEWAY_TASK_PRIO_PROCESS 5u
#define GATEWAY_TASK_PRIO_NETWORK 2u
#define GATEWAY_TASK_PRIO_STORAGE 2u
#define GATEWAY_TASK_PRIO_UI 2u

#define GATEWAY_STACK_AUDIO_WORDS 1024u
#define GATEWAY_STACK_SUPERVISOR_WORDS 512u
#define GATEWAY_STACK_SENSOR_WORDS 1024u
#define GATEWAY_STACK_EVENT_RECORDER_WORDS 768u
#define GATEWAY_STACK_PROCESS_WORDS 1024u
#define GATEWAY_STACK_NETWORK_WORDS 1024u
#define GATEWAY_STACK_STORAGE_WORDS 768u
#define GATEWAY_STACK_UI_WORDS 1024u

#define GATEWAY_EVT_START (1u << 0)
#define GATEWAY_EVT_SENSOR_READY (1u << 1)
#define GATEWAY_EVT_AUDIO_RUNNING (1u << 2)
#define GATEWAY_EVT_WIFI_UP (1u << 3)
#define GATEWAY_EVT_MQTT_UP (1u << 4)
#define GATEWAY_EVT_STORAGE_READY (1u << 5)
#define GATEWAY_EVT_FATAL (1u << 6)
#define GATEWAY_EVT_SRAM_VALIDATED (1u << 7)
#define GATEWAY_EVT_SRAM_FAILED (1u << 8)
#define GATEWAY_EVT_NETWORK_MASK (GATEWAY_EVT_WIFI_UP | GATEWAY_EVT_MQTT_UP)

typedef enum {
    GATEWAY_HB_AUDIO = 0,
    GATEWAY_HB_SUPERVISOR,
    GATEWAY_HB_SENSOR,
    GATEWAY_HB_EVENT_RECORDER,
    GATEWAY_HB_PROCESS,
    GATEWAY_HB_NETWORK,
    GATEWAY_HB_STORAGE,
    GATEWAY_HB_UI,
    GATEWAY_HB_COUNT
} gateway_heartbeat_id_t;

typedef struct {
    char text[GATEWAY_LOG_LINE_BYTES];
} gateway_log_message_t;

typedef struct {
    gw_dht11_sample_t sample;
    gw_status_t status;
} gateway_dht_message_t;

typedef struct {
    gw_dht11_sample_t dht;
    gw_status_t dht_status;
    GwVibrationFeature vibration;
    gw_inmp441_diag_t audio;
    uint32_t timestamp_ms;
    uint8_t cpu_load;
} gateway_telemetry_snapshot_t;

static EventGroupHandle_t s_system_events;
static StaticEventGroup_t s_system_events_storage;
static QueueHandle_t s_log_queue;
static StaticQueue_t s_log_queue_control;
static uint32_t s_log_queue_storage[(GATEWAY_LOG_QUEUE_LENGTH * sizeof(gateway_log_message_t) + 3u) / 4u];
#if GW_VIBRATION_FEATURE_ENABLE
typedef struct {
    gw_adxl345_raw_sample_t sample;
    uint32_t timestamp_ms, fault_epoch;
    float lsb_to_g;
} gateway_adxl_message_t;
#else
typedef gw_adxl345_raw_sample_t gateway_adxl_message_t;
#endif
static QueueHandle_t s_adxl_queue;
static StaticQueue_t s_adxl_queue_control;
static uint32_t s_adxl_queue_storage[(GATEWAY_ADXL_QUEUE_LENGTH * sizeof(gateway_adxl_message_t) + 3u) / 4u];
static QueueHandle_t s_dht_queue;
static StaticQueue_t s_dht_queue_control;
static uint32_t s_dht_queue_storage[(sizeof(gateway_dht_message_t) + 3u) / 4u];
static QueueHandle_t s_telemetry_queue;
static StaticQueue_t s_telemetry_queue_control;
static uint32_t s_telemetry_queue_storage[(sizeof(gateway_telemetry_snapshot_t) + 3u) / 4u];
static QueueHandle_t s_audio_block_queue;
static StaticQueue_t s_audio_block_queue_control;
static uint32_t s_audio_block_queue_storage[(GATEWAY_AUDIO_BLOCK_QUEUE_LENGTH *
                                             sizeof(audio_block_t *) + 3u) / 4u];
static QueueHandle_t s_audio_persist_queue;
static StaticQueue_t s_audio_persist_queue_control;
static uint32_t s_audio_persist_queue_storage[(sizeof(audio_event_descriptor_t) + 3u) / 4u];
static QueueHandle_t s_audio_persist_result_queue;
static StaticQueue_t s_audio_persist_result_queue_control;
static uint32_t s_audio_persist_result_queue_storage[(sizeof(gw_status_t) + 3u) / 4u];
/* Manual Web capture uses its own queues so EventRecorder cannot consume its result. */
static QueueHandle_t s_audio_manual_persist_queue;
static StaticQueue_t s_audio_manual_persist_queue_control;
static uint32_t s_audio_manual_persist_queue_storage[(sizeof(audio_event_descriptor_t) + 3u) / 4u];
static QueueHandle_t s_audio_manual_persist_result_queue;
static StaticQueue_t s_audio_manual_persist_result_queue_control;
static uint32_t s_audio_manual_persist_result_queue_storage[(sizeof(gw_status_t) + 3u) / 4u];
static QueueHandle_t s_audio_manual_complete_queue;
static StaticQueue_t s_audio_manual_complete_queue_control;
static uint32_t s_audio_manual_complete_queue_storage[(sizeof(uint32_t) + 3u) / 4u];
static audio_ring_t s_audio_history_ring;
static audio_event_recorder_t s_audio_event_recorder;
static volatile uint8_t s_audio_dsp_enabled;
static volatile uint8_t s_audio_history_ready;

#if !GW_ALLOC_DYNAMIC
static StaticTask_t s_audio_task_tcb;
static StaticTask_t s_supervisor_task_tcb;
static StaticTask_t s_sensor_task_tcb;
static StaticTask_t s_event_recorder_task_tcb;
static StaticTask_t s_process_task_tcb;
static StaticTask_t s_network_task_tcb;
static StaticTask_t s_storage_task_tcb;
static StaticTask_t s_ui_task_tcb;
static StackType_t s_audio_task_stack[GATEWAY_STACK_AUDIO_WORDS];
static StackType_t s_supervisor_task_stack[GATEWAY_STACK_SUPERVISOR_WORDS];
static StackType_t s_sensor_task_stack[GATEWAY_STACK_SENSOR_WORDS];
static StackType_t s_event_recorder_task_stack[GATEWAY_STACK_EVENT_RECORDER_WORDS];
static StackType_t s_process_task_stack[GATEWAY_STACK_PROCESS_WORDS];
static StackType_t s_network_task_stack[GATEWAY_STACK_NETWORK_WORDS];
static StackType_t s_storage_task_stack[GATEWAY_STACK_STORAGE_WORDS];
static StackType_t s_ui_task_stack[GATEWAY_STACK_UI_WORDS];
#endif
#ifdef GW_HEAP_BENCH
static StaticTask_t s_heap_bench_task_tcb;
static StackType_t s_heap_bench_task_stack[1024u];
#endif
static TaskHandle_t s_task_handles[GATEWAY_HB_COUNT];
static volatile uint32_t s_task_heartbeat_ms[GATEWAY_HB_COUNT];

volatile uint32_t g_gateway_rtos_task_count = 0u;
volatile uint32_t g_gateway_rtos_create_failures = 0u;
volatile uint32_t g_gateway_rtos_stale_mask = 0u;
volatile uint32_t g_gateway_system_event_bits = 0u;
volatile uint32_t g_gateway_log_drop_count = 0u;
volatile uint32_t g_gateway_sensor_queue_drop_count = 0u;
volatile uint32_t g_gateway_audio_ring_write_failures = 0u;
volatile uint32_t g_gateway_audio_ring_write_samples = 0u;
volatile uint32_t g_gateway_audio_ring_overwrite_samples = 0u;
volatile uint32_t g_gateway_audio_pool_alloc_failures = 0u;
volatile uint32_t g_gateway_audio_pool_peak_used = 0u;
volatile uint32_t g_gateway_audio_dsp_queue_drops = 0u;
volatile uint32_t g_gateway_audio_dsp_blocks = 0u;
volatile uint32_t g_gateway_audio_event_state = AUDIO_EVENT_STATE_MONITORING;
volatile int32_t g_gateway_audio_event_status = GW_ERR_NOT_READY;
volatile uint32_t g_gateway_audio_event_copied_samples = 0u;
volatile uint32_t g_gateway_audio_event_crc32 = 0u;
volatile uint32_t g_gateway_audio_event_generation = 0u;
volatile uint32_t g_gateway_audio_event_persist_ms = 0u;
volatile uint32_t g_gateway_task_stack_min_words[GATEWAY_HB_COUNT];
volatile uint32_t g_gateway_log_queue_peak = 0u;
volatile uint32_t g_gateway_sensor_queue_peak = 0u;
/*
 * P0/P3 外部 Flash 门禁测试开关。
 * 置 1 时启动阶段会擦写 25Q128 最后一个 4 KiB 测试扇区并读回校验。
 * 不触碰 OTA 元数据/暂存/备份分区；启用会增加扇区擦写磨损。
 */
#define GATEWAY_NOR_SELF_TEST_ON_BOOT 0u

/* Keil Watch 可读 OLED 状态：status 为初始化结果，addr 为 7 位地址。
 * ack_fail 累计软件 I2C NACK；scl_level/sda_level 记录空闲电平。
 */
volatile int32_t g_gateway_oled_status = GW_ERR_NOT_READY;
volatile uint32_t g_gateway_oled_addr = 0u;
volatile uint32_t g_gateway_oled_bus = 0u;
volatile uint32_t g_gateway_oled_ack_fail = 0u;
volatile uint32_t g_gateway_oled_scl_level = 0u;
volatile uint32_t g_gateway_oled_sda_level = 0u;
volatile int32_t g_gateway_esp_status = GW_ERR_NOT_READY;
volatile uint32_t g_gateway_esp_baud = 0u;
volatile uint32_t g_gateway_esp_hw_reset_count = 0u;
static uint32_t s_esp_last_hw_reset_ms;
static uint8_t s_esp_at_probe_failed;
volatile int32_t g_gateway_mqtt_status = GW_ERR_NOT_READY;
volatile uint32_t g_gateway_mqtt_publish_count = 0u;
volatile uint32_t g_gateway_mqtt_publish_fail = 0u;
volatile uint32_t g_gateway_mqtt_last_seq = 0u;
volatile int32_t g_gateway_watchdog_status = GW_ERR_NOT_READY;
volatile int32_t g_gateway_adxl_status = GW_ERR_NOT_READY;
volatile uint32_t g_gateway_adxl_sample_count = 0u;
volatile uint32_t g_gateway_adxl_overrun_count = 0u;
volatile uint32_t g_gateway_adxl_devid = 0u;
volatile uint32_t g_gateway_adxl_fifo_entries = 0u;
volatile uint32_t g_gateway_adxl_diag_id_ok = 0u;
volatile uint32_t g_gateway_adxl_diag_id_fail = 0u;
volatile int32_t g_gateway_adxl_diag_status = GW_ERR_NOT_READY;
volatile int32_t g_gateway_adxl_diag_x = 0;
volatile int32_t g_gateway_adxl_diag_y = 0;
volatile int32_t g_gateway_adxl_diag_z = 0;
volatile uint32_t g_gateway_adxl_recovery_count = 0u;
volatile uint32_t g_gateway_adxl_recovery_fail_count = 0u;
volatile uint32_t g_gateway_adxl_last_i2c_error = 0u;
volatile uint32_t g_gateway_adxl_scl_level = 1u;
volatile uint32_t g_gateway_adxl_sda_level = 1u;
volatile int32_t g_gateway_nor_status = GW_ERR_NOT_READY;
volatile uint32_t g_gateway_nor_jedec_id = 0u;
volatile int32_t g_gateway_nor_test_status = GW_ERR_NOT_READY;
volatile uint32_t g_gateway_nor_test_mismatch = 0u;
volatile int32_t g_gateway_inmp441_status = GW_ERR_NOT_READY;
volatile uint32_t g_gateway_inmp441_samples = 0u;
volatile uint32_t g_gateway_inmp441_half_irq = 0u;
volatile uint32_t g_gateway_inmp441_full_irq = 0u;
volatile uint32_t g_gateway_inmp441_error_irq = 0u;
volatile int32_t g_gateway_inmp441_peak_pcm = 0;
volatile uint32_t g_gateway_inmp441_rms_pcm = 0u;
volatile uint32_t g_gateway_inmp441_active_slot = 0u;
volatile uint32_t g_gateway_inmp441_decode_variant = 0u;
volatile uint32_t g_gateway_inmp441_raw_nonzero = 0u;
volatile uint32_t g_gateway_inmp441_raw_hi = 0u;
volatile uint32_t g_gateway_inmp441_raw_lo = 0u;
volatile uint32_t g_gateway_inmp441_left_nonzero = 0u;
volatile uint32_t g_gateway_inmp441_right_nonzero = 0u;
volatile uint32_t g_gateway_inmp441_i2s_error = 0u;
volatile uint32_t g_gateway_inmp441_effective_rate = 0u;
volatile uint32_t g_gateway_inmp441_event_drop = 0u;
volatile uint32_t g_gateway_inmp441_overwritten = 0u;
volatile uint32_t g_gateway_inmp441_max_wakeup_cycles = 0u;
volatile uint32_t g_gateway_inmp441_max_process_cycles = 0u;
volatile uint32_t g_gateway_inmp441_recovery_count = 0u;
volatile uint32_t g_gateway_inmp441_restart_fail = 0u;
volatile uint32_t g_gateway_inmp441_p2_capture_complete = 0u;
volatile uint32_t g_gateway_inmp441_p2_capture_valid = 0u;
volatile uint32_t g_gateway_inmp441_p2_capture_samples = 0u;
volatile uint32_t g_gateway_inmp441_sd_gpio_np = 0xFFu;
volatile uint32_t g_gateway_inmp441_sd_gpio_pu = 0xFFu;
volatile uint32_t g_gateway_inmp441_sd_gpio_pd = 0xFFu;

static gw_adxl345_raw_sample_t s_vib_window[GATEWAY_VIB_WINDOW_MAX_SAMPLES];
static uint16_t s_vib_window_count;
static uint8_t s_vib_window_overflow;
static GwVibrationFeature s_latest_vibration_feature;
static volatile uint32_t s_oled_temperature_c;
static volatile uint32_t s_oled_humidity_pct;
static volatile uint32_t s_oled_dht_updated_ms;
static volatile uint8_t s_oled_dht_valid;
static volatile uint32_t s_oled_vibration_mg;
static volatile uint32_t s_oled_vibration_updated_ms;
static volatile uint8_t s_oled_vibration_valid;
static uint32_t s_mqtt_sequence;
static uint32_t s_last_mqtt_error_log_tick;
static uint8_t s_mqtt_publish_fail_streak;
static uint32_t s_audio_capture_id;
static volatile int16_t *s_audio_capture_pcm;
static uint32_t s_audio_capture_requested_samples;
static uint32_t s_audio_capture_samples;
static uint32_t s_audio_capture_total_chunks;
static uint32_t s_audio_capture_next_chunk;
static uint8_t s_audio_capture_collecting;
static uint8_t s_audio_capture_active;
static uint8_t s_audio_capture_persisting;
static uint8_t s_audio_waiting_ack;
static uint8_t s_audio_end_pending;
static uint8_t s_audio_retry_count;
static uint32_t s_audio_pending_sequence;
static uint32_t s_audio_sent_ms;
static uint32_t s_audio_pcm_crc32;
static auw_t s_audio_window;
static uint32_t s_audio_slot_sequence[AUW_MAX_WINDOW];
static uint16_t s_audio_slot_packet[AUW_MAX_WINDOW];
static uint32_t s_audio_slot_data_end[AUW_MAX_WINDOW];
static uint8_t s_audio_slot_data_valid[AUW_MAX_WINDOW];
static uint8_t s_audio_publishing_slot;
static uint8_t s_audio_mqtt_interrupted;
static uint32_t s_audio_slot_cycles[AUW_MAX_WINDOW];
static uint32_t s_audio_slot_tick[AUW_MAX_WINDOW];
static uint8_t s_audio_window_ready, s_audio_report_pending, s_audio_paused_reported;
static gw_audio_at_trace_t s_audio_at_trace;
static gw_audio_stage_t s_audio_stages[6];
static char s_audio_metrics_line[160];

/* NetworkTask 单写；周期数采用 HAL tick，避免共享 DWT 清零影响上传计时。 */
volatile uint32_t g_gateway_audio_tx_attempts;
volatile uint32_t g_gateway_audio_tx_failures;
volatile uint32_t g_gateway_audio_tx_retries;
volatile uint32_t g_gateway_audio_tx_publish_ms;
volatile uint32_t g_gateway_audio_tx_publish_max_ms;
volatile uint32_t g_gateway_audio_tx_ack_ms;
volatile uint32_t g_gateway_audio_tx_ack_max_ms;
volatile uint32_t g_gateway_audio_tx_acks;
volatile uint32_t g_gateway_audio_tx_early_acks;
volatile uint32_t g_gateway_audio_tx_elapsed_ms;
static uint32_t s_audio_tx_started_ms;
static uint8_t s_audio_tx_publish_in_progress;
static audio_event_descriptor_t s_audio_recovery_descriptor;
static volatile uint8_t s_audio_recovery_ready;
/*
 * 手动振动波形采集区由 SensorTask 单写、NetworkTask 单读。collecting/active
 * 是跨任务交接标志：active 置位前，SensorTask 已完成样本、CRC 和元数据写入。
 */
static volatile int16_t *s_vibration_capture_xyz;
static volatile uint32_t s_vibration_capture_samples;
static uint32_t s_vibration_capture_requested_samples;
static uint32_t s_vibration_capture_id;
static uint32_t s_vibration_capture_total_chunks;
static uint32_t s_vibration_capture_next_chunk;
static uint32_t s_vibration_capture_crc32;
static uint32_t s_vibration_capture_overrun_start;
static uint16_t s_vibration_capture_flags;
static volatile uint8_t s_vibration_capture_collecting;
static volatile uint8_t s_vibration_capture_active;
static uint8_t s_vibration_waiting_ack;
static uint8_t s_vibration_end_pending;
static uint8_t s_vibration_retry_count;
static uint32_t s_vibration_pending_sequence;
static uint32_t s_vibration_sent_ms;
static volatile uint8_t s_v3_registered;
static uint32_t s_v3_last_register_ms;
static uint32_t s_v3_boot_id;
/* Runtime control/config values are written by NetworkTask and consumed by owners. */
static volatile uint8_t s_runtime_sensor_enabled = 1u;
static volatile uint8_t s_runtime_audio_enabled = 1u;
static volatile uint8_t s_runtime_network_publish_enabled = 1u;
static volatile uint32_t s_runtime_telemetry_period_ms = GW_MQTT_PUBLISH_PERIOD_MS;
static volatile uint32_t s_runtime_vibration_threshold_mg;
static volatile uint32_t s_runtime_audio_threshold_pcm =
    GATEWAY_AUDIO_AUTO_TRIGGER_THRESHOLD_PCM;
static uint32_t s_control_reset_at_ms;
static uint32_t s_alarm_next_id = 1u;
static uint8_t s_vibration_alarm_active;
static uint8_t s_audio_alarm_active;
/*
 * 水音告警 ID 同时也是自动录音 capture_id。告警恢复或采集失败必须继续
 * 使用同一个 ID，PC 端才能关闭对应的“等待 PCM”记录。
 */
static uint32_t s_audio_alarm_capture_id;

static gw_status_t gateway_audio_start_capture(uint32_t capture_id,
                                               uint32_t duration_ms);

typedef enum {
    GATEWAY_OFFLINE_APPEND = 1,
    GATEWAY_OFFLINE_HISTORY_QUERY,
    GATEWAY_OFFLINE_CONFIRM,
    GATEWAY_OFFLINE_CONFIRM_THROUGH,
    GATEWAY_OFFLINE_APPEND_FAULT
} gateway_offline_request_kind_t;

typedef struct {
    uint8_t kind;
    uint8_t record_type;
    uint8_t flags;
    uint16_t command;
    uint16_t data_length;
    uint64_t timestamp_ms;
    uint64_t record_id;
    gw_v3_history_query_t history;
    uint8_t data[GW_OFFLINE_RECORD_DATA_MAX];
} gateway_offline_request_t;

typedef struct {
    uint32_t timestamp_ms;
    uint32_t can_id;
    uint8_t flags;
    uint8_t data_length;
    uint8_t data[GW_V3_CAN_MAX_DATA_BYTES];
} gateway_can_message_t;

static gw_offline_store_t s_offline_store;
static volatile uint8_t s_offline_store_ready;
static volatile uint32_t s_offline_pending_count;
static volatile uint32_t s_offline_overwritten_count;
static volatile uint32_t s_offline_free_bytes;
static volatile uint32_t s_fault_log_drop_count;
static volatile uint8_t s_offline_waiting_ack;
static uint32_t s_offline_ack_started_ms;
static uint32_t s_fault_replay_sector;
static uint32_t s_fault_replay_slot;
static uint8_t s_fault_scan_due;
static uint32_t s_fault_scan_budget;
static volatile uint8_t s_offline_pending_is_query;
static uint32_t s_offline_pending_sequence;
static uint64_t s_offline_pending_record_id;
static uint8_t s_offline_pending_record_type;
static uint8_t s_offline_query_active;
static gw_v3_history_query_t s_offline_query;
static uint64_t s_offline_query_cursor;
static uint16_t s_offline_query_sent;
static QueueHandle_t s_offline_request_queue;
static StaticQueue_t s_offline_request_queue_control;
static uint32_t s_offline_request_queue_storage[(GATEWAY_OFFLINE_QUEUE_LENGTH *
                                                 sizeof(gateway_offline_request_t) + 3u) / 4u];
static QueueHandle_t s_can_queue;
static StaticQueue_t s_can_queue_control;
static uint32_t s_can_queue_storage[(GATEWAY_CAN_QUEUE_LENGTH *
                                     sizeof(gateway_can_message_t) + 3u) / 4u];

/*
 * OTA 会话对象。
 *
 * 分配策略：全部做成静态对象而不是任务栈局部变量。gw_ota_manager_t 内含 1 KiB
 * 块校验缓冲，NetworkTask/StorageTask 栈只有 4 KiB，放在栈上会直接溢出。
 */
static gw_mqtt_rx_t s_mqtt_rx;
static gw_ota_store_t s_ota_store;
static gw_ota_manager_t s_ota_manager;
static gw_ota_transport_t s_ota_transport;
static gw_ota_recovery_t s_ota_recovery;
static uint32_t s_ota_status_ms;

/** 安装请求受理后按计划时刻复位，由 Bootloader 安装。0 表示无请求。 */
static uint32_t s_ota_reset_at_ms;
/** 复位请求的起始时刻，用于设置"等 ACK 的上限"。 */
static uint32_t s_ota_reset_request_ms;
/*
 * 试运行镜像启动后需要上报 BOOT_CONFIRM。
 * 上行队列满时保留有限次重试机会。
 */
static uint8_t s_ota_boot_confirm_pending;
static uint8_t s_ota_boot_confirm_retries;
static uint32_t s_ota_boot_confirm_version;
static uint8_t s_ota_boot_confirm_attempts;
static volatile uint8_t s_ota_local_confirmed;

/** NetworkTask -> StorageTask：一条待处理的 OTA 下行载荷（一个二进制帧）。 */
typedef struct
{
    uint32_t length;
    uint8_t origin_v3;
    uint16_t original_command;
    uint32_t original_sequence;
    uint64_t object_id;
    uint8_t payload[GW_OTA_PROTOCOL_MAX_FRAME];
} gateway_ota_request_t;

/** StorageTask -> NetworkTask：一条待发布的上行 OTA 帧（ACK/STATUS）。 */
typedef struct
{
    uint32_t length;
    uint8_t frame[GATEWAY_OTA_RESPONSE_BYTES];
} gateway_ota_response_t;

static QueueHandle_t s_ota_request_queue;
static StaticQueue_t s_ota_request_queue_control;
static uint32_t s_ota_request_queue_storage[(GATEWAY_OTA_QUEUE_LENGTH *
                                             sizeof(gateway_ota_request_t) + 3u) / 4u];
/*
 * 下行帧缓冲放在 BSS 而不是任务栈：单条载荷可达 1 KiB，NetworkTask 栈只有 4 KiB，
 * StorageTask 更小；放栈上会和既有的遥测/事件快照一起把栈顶穿。
 * s_ota_pending 由 NetworkTask 独占，s_ota_work 由 StorageTask 独占，
 * 队列本身持有独立副本，因此不存在跨任务共享写。
 */
static gateway_ota_request_t s_ota_pending;
static gateway_ota_request_t s_ota_work;
static uint8_t s_ota_response_v3;
static uint16_t s_ota_response_command;
static uint32_t s_ota_response_sequence;
static uint64_t s_ota_response_object_id;
static QueueHandle_t s_ota_response_queue;
static StaticQueue_t s_ota_response_queue_control;
static uint32_t s_ota_response_queue_storage[(GATEWAY_OTA_RESPONSE_QUEUE_LENGTH *
                                              sizeof(gateway_ota_response_t) + 3u) / 4u];
static QueueHandle_t s_v3_response_queue;
static StaticQueue_t s_v3_response_queue_control;
static uint32_t s_v3_response_queue_storage[(GATEWAY_OTA_RESPONSE_QUEUE_LENGTH *
                                             sizeof(gateway_ota_response_t) + 3u) / 4u];
static char s_ota_down_topic[48];
static char s_ota_up_topic[48];
static char s_audio_cmd_topic[64];
static char s_v3_down_topic[48];
static char s_v3_up_topic[48];

/** 一次性生成本设备的三个订阅/发布主题，避免每次收发都重新格式化。 */
static gw_status_t gateway_mqtt_topics_init(void)
{
    int written;

    written = snprintf(s_audio_cmd_topic, sizeof(s_audio_cmd_topic),
                       "gateway/%s/audio/cmd", GW_DEVICE_ID);
    if ((written <= 0) || ((size_t)written >= sizeof(s_audio_cmd_topic))) {
        return GW_ERR_OVERFLOW;
    }

    written = snprintf(s_ota_down_topic, sizeof(s_ota_down_topic),
                       "gateway/%s/ota/down", GW_DEVICE_ID);
    if ((written <= 0) || ((size_t)written >= sizeof(s_ota_down_topic))) {
        return GW_ERR_OVERFLOW;
    }

    written = snprintf(s_ota_up_topic, sizeof(s_ota_up_topic),
                       "gateway/%s/ota/up", GW_DEVICE_ID);
    if ((written <= 0) || ((size_t)written >= sizeof(s_ota_up_topic))) {
        return GW_ERR_OVERFLOW;
    }

    written = snprintf(s_v3_down_topic, sizeof(s_v3_down_topic),
                       "gateway/%s/down", GW_DEVICE_ID);
    if ((written <= 0) || ((size_t)written >= sizeof(s_v3_down_topic))) {
        return GW_ERR_OVERFLOW;
    }
    written = snprintf(s_v3_up_topic, sizeof(s_v3_up_topic),
                       "gateway/%s/up", GW_DEVICE_ID);
    if ((written <= 0) || ((size_t)written >= sizeof(s_v3_up_topic))) {
        return GW_ERR_OVERFLOW;
    }

    return GW_OK;
}

/** 运维观测计数（Watch 里直接看）。 */
volatile uint32_t g_gateway_ota_rx_frames;
volatile uint32_t g_gateway_ota_rx_dropped;
volatile uint32_t g_gateway_ota_tx_frames;
volatile uint32_t g_gateway_ota_tx_fail;
volatile uint32_t g_gateway_ota_phase;
volatile uint32_t g_gateway_ota_committed_offset;
volatile uint32_t g_gateway_ota_recovered_offset;
volatile int32_t g_gateway_ota_recover_status;
volatile int32_t g_gateway_ota_last_result;
/** 恢复镜像准备结果：backup_size 为 0 表示尚未准备，非 0 表示已备份并校验通过。 */
volatile uint32_t g_gateway_ota_backup_size;
volatile int32_t g_gateway_ota_backup_status;
/** 安装请求受理次数与试运行确认上报次数。 */
volatile uint32_t g_gateway_ota_install_requests;
volatile uint32_t g_gateway_ota_boot_confirms;

/* 把 PCM 幅值换算为 OLED 使用的 dBFS 显示值。 */
static int oled_pcm_dbfs(uint32_t pcm)
{
    float dbfs;

    if (pcm == 0u) {
        return -99;
    }
    if (pcm >= 32768u) {
        return 0;
    }
    dbfs = 20.0f * log10f((float)pcm / 32768.0f);
    return (int)lroundf(dbfs);
}

/* 按复位标志选择 OLED 使用的短文本。 */
static const char *oled_reset_reason_text(uint32_t reason)
{
    if ((reason & GW_WATCHDOG_RESET_IWDG) != 0u) {
        return "IWDG";
    }
    if ((reason & GW_WATCHDOG_RESET_WWDG) != 0u) {
        return "WWDG";
    }
    if ((reason & GW_WATCHDOG_RESET_SOFTWARE) != 0u) {
        return "SW";
    }
    if ((reason & GW_WATCHDOG_RESET_POWER) != 0u) {
        return "PWR";
    }
    if ((reason & GW_WATCHDOG_RESET_PIN) != 0u) {
        return "PIN";
    }
    if ((reason & GW_WATCHDOG_RESET_LOW_POWER) != 0u) {
        return "LPWR";
    }
    return "--";
}

/* 5x7 字库仅支持大写 ASCII；每行最多 21 字符。 */
static void oled_show_status(uint32_t now)
{
    char rows[GATEWAY_OLED_ROWS][GATEWAY_OLED_LINE_CHARS + 1u] = {{0}};
    uint8_t live_page;

    live_page = ((s_audio_alarm_active != 0u) || (s_audio_capture_collecting != 0u) ||
                 (s_audio_capture_persisting != 0u) || (s_audio_capture_active != 0u) ||
                 ((now % 15000u) < 10000u)) ? 1u : 0u;
    if (live_page != 0u) {
        (void)snprintf(rows[0], sizeof(rows[0]), "%s V%u.%u.%u",
                       GW_DEVICE_ID, GW_VERSION_MAJOR, GW_VERSION_MINOR, GW_VERSION_PATCH);
        (void)snprintf(rows[1], sizeof(rows[1]), "ESP %s MQTT %s",
                       (g_gateway_esp_status == GW_OK) ? "OK" : "ERR",
                       (g_gateway_mqtt_status == GW_OK) ? "OK" : "ERR");
        if ((s_oled_dht_valid != 0u) &&
            ((uint32_t)(now - s_oled_dht_updated_ms) < 6000u)) {
            (void)snprintf(rows[2], sizeof(rows[2]), "T %luC H %lu%%",
                           (unsigned long)s_oled_temperature_c,
                           (unsigned long)s_oled_humidity_pct);
        } else {
            (void)snprintf(rows[2], sizeof(rows[2]), "T -- H --");
        }
        if ((s_oled_vibration_valid != 0u) && (g_gateway_adxl_status == GW_OK) &&
            ((uint32_t)(now - s_oled_vibration_updated_ms) < 5000u)) {
            (void)snprintf(rows[3], sizeof(rows[3]), "VIB %luMG ADXL OK",
                           (unsigned long)s_oled_vibration_mg);
        } else {
            (void)snprintf(rows[3], sizeof(rows[3]), "VIB -- ADXL ERR");
        }
        if ((g_gateway_inmp441_status == GW_OK) &&
            (g_gateway_inmp441_samples != 0u)) {
            if (s_runtime_audio_threshold_pcm != 0u) {
                (void)snprintf(rows[4], sizeof(rows[4]), "AUD %dDBFS TH %d",
                               oled_pcm_dbfs(g_gateway_inmp441_rms_pcm),
                               oled_pcm_dbfs(s_runtime_audio_threshold_pcm));
            } else {
                (void)snprintf(rows[4], sizeof(rows[4]), "AUD %dDBFS TH OFF",
                               oled_pcm_dbfs(g_gateway_inmp441_rms_pcm));
            }
        } else {
            (void)snprintf(rows[4], sizeof(rows[4]), "AUD -- SENSOR ERR");
        }
        if (s_audio_capture_collecting != 0u) {
            (void)snprintf(rows[5], sizeof(rows[5]), "REC CAP 10S");
        } else if (s_audio_capture_persisting != 0u) {
            (void)snprintf(rows[5], sizeof(rows[5]), "REC SAVE FLASH");
        } else if (s_audio_capture_active != 0u) {
            if ((g_gateway_mqtt_status == GW_OK) && (s_v3_registered != 0u)) {
                (void)snprintf(rows[5], sizeof(rows[5]), "REC UP %lu:%lu",
                               (unsigned long)s_audio_capture_next_chunk,
                               (unsigned long)s_audio_capture_total_chunks);
            } else {
                (void)snprintf(rows[5], sizeof(rows[5]), "REC WAIT NET");
            }
        } else {
            (void)snprintf(rows[5], sizeof(rows[5]), "REC IDLE");
        }
        (void)snprintf(rows[6], sizeof(rows[6]), "ALM %s",
                       (s_audio_alarm_active != 0u) ? "WATER" : "CLEAR");
        (void)snprintf(rows[7], sizeof(rows[7]), "OFF %lu CPU %u%%",
                       (unsigned long)s_offline_pending_count,
                       (unsigned)gw_runtime_stats_get_cpu_load_percent());
    } else {
        uint32_t minimum_stack = UINT32_MAX;

        for (uint32_t i = 0u; i < GATEWAY_HB_COUNT; ++i) {
            uint32_t words = g_gateway_task_stack_min_words[i];
            if ((words != 0u) && (words < minimum_stack)) {
                minimum_stack = words;
            }
        }
        (void)snprintf(rows[0], sizeof(rows[0]), "%s DIAG", GW_DEVICE_ID);
        (void)snprintf(rows[1], sizeof(rows[1]), "SRV %.17s", GW_MQTT_HOST);
        (void)snprintf(rows[2], sizeof(rows[2]), "UP %luH %luM CPU %u%%",
                       (unsigned long)(now / 3600000u),
                       (unsigned long)((now / 60000u) % 60u),
                       (unsigned)gw_runtime_stats_get_cpu_load_percent());
        (void)snprintf(rows[3], sizeof(rows[3]), "RST %s WDT %s",
                       oled_reset_reason_text(gw_watchdog_get_reset_reason()),
                       (gw_watchdog_is_started() != 0u) ? "ON" : "ERR");
        (void)snprintf(rows[4], sizeof(rows[4]), "ESP RST %lu ADXL %lu",
                       (unsigned long)g_gateway_esp_hw_reset_count,
                       (unsigned long)g_gateway_adxl_recovery_count);
        (void)snprintf(rows[5], sizeof(rows[5]), "OFF %lu OVR %lu",
                       (unsigned long)s_offline_pending_count,
                       (unsigned long)s_offline_overwritten_count);
        if (minimum_stack == UINT32_MAX) {
            (void)snprintf(rows[6], sizeof(rows[6]), "NOR %s STACK --",
                           (g_gateway_nor_status == GW_OK) ? "OK" : "ERR");
        } else {
            (void)snprintf(rows[6], sizeof(rows[6]), "NOR %s STACK %luW",
                           (g_gateway_nor_status == GW_OK) ? "OK" : "ERR",
                           (unsigned long)minimum_stack);
        }
        (void)snprintf(rows[7], sizeof(rows[7]), "STALE %08lX",
                       (unsigned long)g_gateway_rtos_stale_mask);
    }

#if GW_OLED_DIRTY_REFRESH
    (void)gw_ssd1306_present_text(&s_oled, &s_oled_text_cache,
        (const char (*)[GW_SSD1306_TEXT_CHARS + 1u])rows, now, GW_OLED_FULL_REFRESH_MS);
#else
    if (gw_ssd1306_clear(&s_oled) != GW_OK) {
        return;
    }
    for (uint8_t row = 0u; row < GATEWAY_OLED_ROWS; ++row) {
        (void)gw_ssd1306_draw_text(&s_oled, 0u, (uint8_t)(row * 8u), rows[row]);
    }
    (void)gw_ssd1306_flush(&s_oled);
#endif
}

/* 故障时走紧急串口输出路径，绕过日常日志队列。 */
void gw_gateway_emergency_write(const char *text)
{
    if (text == NULL) {
        return;
    }

    /*
     * Fault/栈溢出时 HAL 和调度器状态可能已经不可信，因此直接轮询 USART1。
     * 每个字符都有有限等待，避免串口外设异常时再次形成无退出条件的死循环。
     */
    while (*text != '\0') {
        uint32_t timeout = SystemCoreClock / 100u;

        while (((USART1->SR & USART_SR_TXE) == 0u) && (timeout > 0u)) {
            timeout--;
        }
        if (timeout == 0u) {
            break;
        }
        USART1->DR = (uint8_t)*text++;
    }
}

/* 在 FreeRTOS 断言处理路径中紧急输出固定故障标记。 */
void gw_freertos_assert_failed(const char *file, uint32_t line)
{
    (void)file;
    (void)line;
    gw_gateway_emergency_write("FAULT FREERTOS ASSERT\r\n");
}

/* 正常运行时将日志交给 UiMonitorTask，队列未创建时走启动期直发路径。 */
static void console_write_line(const char *line)
{
    gateway_log_message_t message;

    if ((s_console_uart == 0) || (line == 0)) {
        return;
    }

    /*
     * 调度器启动后的日志统一交给 UiMonitorTask 输出，业务任务不会因 USART1
     * 最长 200 ms 的阻塞发送影响采集或网络状态机。启动早期队列尚未建立时，
     * 保留直接发送作为唯一的故障诊断通道。
     */
    if (s_log_queue == NULL) {
        (void)HAL_UART_Transmit(s_console_uart, (uint8_t *)line, (uint16_t)strlen(line), 200u);
        (void)HAL_UART_Transmit(s_console_uart, (uint8_t *)"\r\n", 2u, 200u);
        return;
    }

    (void)snprintf(message.text, sizeof(message.text), "%s", line);
    if (xQueueSend(s_log_queue, &message, 0u) != pdPASS) {
        g_gateway_log_drop_count++;
    }
}

/* 等待启动器置位 START，等待者退出时保留该位。 */
/* 业务任务启动屏障
 * 业务任务创建后即可被调度，必须等待资源初始化完成才开始工作。
 * 退出等待时保留 START 位，后续到达的任务同样可以通过。
 */
static void gateway_wait_for_start(void)
{
    (void)xEventGroupWaitBits(s_system_events,
                              GATEWAY_EVT_START,
                              pdFALSE,
                              pdTRUE,
                              portMAX_DELAY);
}

/* 把当前联网状态同步到供其他任务查询的事件位。 */
static void gateway_sync_network_event_bits(gw_status_t wifi_status)
{
    EventBits_t bits = 0u;

    if (wifi_status == GW_OK) {
        bits |= GATEWAY_EVT_WIFI_UP;
    }
    if (g_gateway_mqtt_status == GW_OK) {
        bits |= GATEWAY_EVT_MQTT_UP;
    }
    (void)xEventGroupClearBits(s_system_events, GATEWAY_EVT_NETWORK_MASK);
    if (bits != 0u) {
        (void)xEventGroupSetBits(s_system_events, bits);
    }
}

/* 刷新当前任务的监督心跳。 */
static void gateway_heartbeat(gateway_heartbeat_id_t id)
{
    if ((uint32_t)id < (uint32_t)GATEWAY_HB_COUNT) {
        s_task_heartbeat_ms[id] = HAL_GetTick();
    }
}

/* 整理网关整体诊断字段并提交串口日志。 */
static void console_write_status(const char *tag, gw_status_t status)
{
    char line[96];

    (void)snprintf(line,
                   sizeof(line),
                   "%s status=%d bus=%lu addr=0x%02lX ack=%lu scl=%lu sda=%lu",
                   tag,
                   (int)status,
                   (unsigned long)g_gateway_oled_bus,
                   (unsigned long)g_gateway_oled_addr,
                   (unsigned long)g_gateway_oled_ack_fail,
                   (unsigned long)g_gateway_oled_scl_level,
                   (unsigned long)g_gateway_oled_sda_level);
    console_write_line(line);
}

/* 整理看门狗诊断字段并提交串口日志。 */
static void console_write_watchdog_status(const char *tag, gw_status_t status)
{
    char line[112];

    (void)snprintf(line,
                   sizeof(line),
                   "%s status=%d reason=0x%lX timeout=%lums kicks=%lu",
                   tag,
                   (int)status,
                   (unsigned long)gw_watchdog_get_reset_reason(),
                   (unsigned long)gw_watchdog_get_timeout_ms(),
                   (unsigned long)gw_watchdog_get_kick_count());
    console_write_line(line);
}

/* 整理ADXL345 状态诊断字段并提交串口日志。 */
static void console_write_adxl_status(const char *tag, gw_status_t status)
{
    char line[128];

    (void)snprintf(line,
                   sizeof(line),
                   "%s status=%d devid=0x%02lX odr=%uHz fifo=%lu overrun=%lu",
                   tag,
                   (int)status,
                   (unsigned long)gw_adxl345_get_last_devid(&s_adxl345),
                   (unsigned)GW_ADXL345_DEFAULT_ODR_HZ,
                   (unsigned long)gw_adxl345_get_last_fifo_entries(&s_adxl345),
                   (unsigned long)gw_adxl345_get_fifo_overrun_count(&s_adxl345));
    console_write_line(line);
}

/* 整理ADXL345 总线诊断字段并提交串口日志。 */
static void console_write_adxl_diag(const gw_adxl345_diag_t *diag, gw_status_t status)
{
    char line[192];

    if (diag == 0) {
        return;
    }

    (void)snprintf(line,
                   sizeof(line),
                   "ADXL345 I2C DIAG status=%d addr=0x%02X id_ok=%u id_fail=%u last=0x%02X bw=0x%02X fmt=0x%02X fifo=0x%02X pwr=0x%02X xyz=%d,%d,%d",
                   (int)status,
                   (unsigned)diag->i2c_addr_7bit,
                   (unsigned)diag->id_ok_count,
                   (unsigned)diag->id_fail_count,
                   (unsigned)diag->last_id,
                   (unsigned)diag->bw_rate,
                   (unsigned)diag->data_format,
                   (unsigned)diag->fifo_ctl,
                   (unsigned)diag->power_ctl,
                   (int)diag->raw_x,
                   (int)diag->raw_y,
                   (int)diag->raw_z);
    console_write_line(line);
}

/* 整理NOR 识别诊断字段并提交串口日志。 */
static void console_write_nor_status(const char *tag, gw_status_t status)
{
    char line[128];

    (void)snprintf(line,
                   sizeof(line),
                   "%s status=%d jedec=0x%06lX type=%s",
                   tag,
                   (int)status,
                   (unsigned long)g_gateway_nor_jedec_id,
                   gw_spi_nor_describe(g_gateway_nor_jedec_id));
    console_write_line(line);
}

/* 整理INMP441 启动诊断字段并提交串口日志。 */
static void console_write_inmp441_status(const char *tag, gw_status_t status, const gw_inmp441_diag_t *diag)
{
    char line[160];

    if (diag == 0) {
        (void)snprintf(line, sizeof(line), "%s status=%d", tag, (int)status);
    } else {
        (void)snprintf(line,
                       sizeof(line),
                       "%s status=%d sr=%luHz run=%u half=%lu full=%lu err=%lu slot=%s",
                       tag,
                       (int)status,
                       (unsigned long)diag->sample_rate_hz,
                       (unsigned)diag->running,
                       (unsigned long)diag->half_irq_count,
                       (unsigned long)diag->full_irq_count,
                       (unsigned long)diag->error_irq_count,
                       (diag->active_slot == 0u) ? "L" : "R");
    }
    console_write_line(line);
}

/* 测试扇区擦写读回自检：4 KiB 擦除后写 256 B 图案并比对。
 * 结束时再次擦除；只访问 OTA_EXT_FLASH_TEST_SECTOR_BASE。
 * 板级诊断只在任务上下文运行，不触碰 OTA 元数据及暂存镜像。
 */
#if GATEWAY_NOR_SELF_TEST_ON_BOOT
/* 按工程自检配置检测 NOR，结果由启动诊断输出。 */
static gw_status_t gateway_nor_self_test(gw_spi_nor_t *nor)
{
    uint8_t tx[OTA_EXT_FLASH_PAGE_SIZE];
    uint8_t rx[OTA_EXT_FLASH_PAGE_SIZE];
    gw_status_t status;

    if ((nor == 0) || (nor->initialized == 0u)) {
        return GW_ERR_NOT_READY;
    }

    for (uint32_t i = 0u; i < sizeof(tx); ++i) {
        tx[i] = (uint8_t)((i * 37u + 0x5Au) & 0xFFu);
        rx[i] = 0u;
    }

    console_write_line("NOR TEST erase start");
    status = gw_spi_nor_erase_sector(nor, OTA_EXT_FLASH_TEST_SECTOR_BASE);
    if (status != GW_OK) {
        return status;
    }

    console_write_line("NOR TEST write start");
    status = gw_spi_nor_write_erased(nor, OTA_EXT_FLASH_TEST_SECTOR_BASE, tx, sizeof(tx));
    if (status != GW_OK) {
        return status;
    }

    console_write_line("NOR TEST read start");
    status = gw_spi_nor_read(nor, OTA_EXT_FLASH_TEST_SECTOR_BASE, rx, sizeof(rx));
    if (status != GW_OK) {
        return status;
    }

    g_gateway_nor_test_mismatch = 0u;
    for (uint32_t i = 0u; i < sizeof(tx); ++i) {
        if (tx[i] != rx[i]) {
            g_gateway_nor_test_mismatch = i + 1u;
            status = GW_ERR_CRC;
            break;
        }
    }

    console_write_line("NOR TEST cleanup erase");
    {
        gw_status_t cleanup_status = gw_spi_nor_erase_sector(nor, OTA_EXT_FLASH_TEST_SECTOR_BASE);
        if ((status == GW_OK) && (cleanup_status != GW_OK)) {
            status = cleanup_status;
        }
    }

    return status;
}
#endif

/* 整理NOR 自检诊断字段并提交串口日志。 */
static void console_write_nor_test_status(gw_status_t status)
{
    char line[128];

    (void)snprintf(line,
                   sizeof(line),
                   "NOR TEST status=%d sector=0x%06lX mismatch=%lu",
                   (int)status,
                   (unsigned long)OTA_EXT_FLASH_TEST_SECTOR_BASE,
                   (unsigned long)g_gateway_nor_test_mismatch);
    console_write_line(line);
}

/**
 * @brief 初始化探索者板载 DS0/DS1 作为 bring-up 诊断灯。
 *
 * 原理图中 DS0/DS1 分别连接 PF9/PF10，LED 阳极经限流电阻接 3.3V，
 * MCU 输出低电平灌电流点亮；接口约定 on=1 表示点亮。
 */
static void gateway_diag_led_init(void)
{
    GPIO_InitTypeDef gpio_init;

    __HAL_RCC_GPIOF_CLK_ENABLE();

    HAL_GPIO_WritePin(GATEWAY_LED0_GPIO_Port, GATEWAY_LED0_Pin, GPIO_PIN_SET);
    HAL_GPIO_WritePin(GATEWAY_LED1_GPIO_Port, GATEWAY_LED1_Pin, GPIO_PIN_SET);

    gpio_init.Pin = GATEWAY_LED0_Pin | GATEWAY_LED1_Pin;
    gpio_init.Mode = GPIO_MODE_OUTPUT_PP;
    gpio_init.Pull = GPIO_NOPULL;
    gpio_init.Speed = GPIO_SPEED_FREQ_LOW;
    HAL_GPIO_Init(GPIOF, &gpio_init);
}

/* 按板级有效电平设置诊断灯。 */
static void gateway_diag_led_write(GPIO_TypeDef *port, uint16_t pin, uint8_t on)
{
    HAL_GPIO_WritePin(port, pin, (on != 0u) ? GPIO_PIN_RESET : GPIO_PIN_SET);
}

/* UiMonitor 独占闪烁相位；只在临界区读取 NetworkTask 的上传状态。 */
static uint8_t gateway_ds1_level(uint32_t now)
{
    static uint32_t last_toggle_ms;
    static uint8_t upload_level;
    uint8_t uploading;

    if (g_gateway_oled_status != GW_OK) {
        return (uint8_t)((now / 250u) & 1u);
    }
    if (g_gateway_esp_status != GW_OK) {
        return (uint8_t)((now / 1000u) & 1u);
    }
    taskENTER_CRITICAL();
    uploading = (uint8_t)((g_gateway_mqtt_status == GW_OK) &&
        (s_v3_registered != 0u) && (s_audio_capture_active != 0u) &&
        (s_audio_window_ready != 0u) && (s_audio_window.paused == 0u) &&
        (s_audio_end_pending == 0u) && (s_audio_window.next_new != 0u) &&
        (s_audio_window.base < s_audio_window.total));
    taskEXIT_CRITICAL();
    if (uploading == 0u) {
        upload_level = 0u;
        last_toggle_ms = now;
        return 0u;
    }
    /* 按经过时间翻转，UiMonitor 调度延迟不会使固定时相一直落在同一电平。 */
    if ((uint32_t)(now - last_toggle_ms) >= 100u) {
        last_toggle_ms = now;
        upload_level ^= 1u;
    }
    return upload_level;
}

/* 在不适合调用任务延时的初始化路径中等待。 */
static void gateway_busy_delay_ms(uint32_t ms)
{
    while (ms-- > 0u) {
        volatile uint32_t cycles = SystemCoreClock / 5000u;
        if (cycles == 0u) {
            cycles = 1u;
        }
        while (cycles-- > 0u) {
            __NOP();
        }
    }
}

/* PG15 连接 OLED/CAMERA 接口的 OV_RESET。
 * 上电复位脉冲不触碰 4 线 OLED 的 SCL/SDA；带复位脚的模块据此退出未知上电状态。
 */
static void gateway_oled_optional_reset_pulse(void)
{
    GPIO_InitTypeDef gpio_init;

    __HAL_RCC_GPIOG_CLK_ENABLE();

    gpio_init.Pin = GPIO_PIN_15;
    gpio_init.Mode = GPIO_MODE_OUTPUT_PP;
    gpio_init.Pull = GPIO_PULLUP;
    gpio_init.Speed = GPIO_SPEED_FREQ_LOW;
    HAL_GPIO_Init(GPIOG, &gpio_init);

    HAL_GPIO_WritePin(GPIOG, GPIO_PIN_15, GPIO_PIN_RESET);
    gateway_busy_delay_ms(10u);
    HAL_GPIO_WritePin(GPIOG, GPIO_PIN_15, GPIO_PIN_SET);
    gateway_busy_delay_ms(50u);
}

/* OLED 按 PD6/PD7 软件 I2C、PB8/PB9 硬件 I2C1 顺序探测。
 * 两条总线均试 0x3C/0x3D；结果写入串口和 Keil Watch 全局变量。
 */
static gw_status_t gateway_oled_init_with_probe(I2C_HandleTypeDef *oled_i2c)
{
    static const uint8_t oled_addr_list[] = {
        GW_SSD1306_I2C_ADDR_7BIT,
        0x3Du
    };
    gw_status_t last_status = GW_ERR_NOT_READY;
    gw_status_t strict_status = GW_ERR_NOT_READY;

    /*
     * 先做严格 ACK 探测。这个结果用于判断物理链路是否真的在线；
     * 后面的厂家兼容初始化允许 no-ACK 写入，只作为点亮尝试，不作为硬件在线证据。
     */
    for (uint32_t i = 0u; i < (sizeof(oled_addr_list) / sizeof(oled_addr_list[0])); ++i) {
        const uint8_t addr = oled_addr_list[i];

        g_gateway_oled_bus = 1u;
        g_gateway_oled_addr = addr;
        last_status = gw_ssd1306_init_software_i2c(&s_oled,
                                                   OLED_SCL_GPIO_Port,
                                                   OLED_SCL_Pin,
                                                   OLED_SDA_GPIO_Port,
                                                   OLED_SDA_Pin,
                                                   addr);
        g_gateway_oled_status = last_status;
        g_gateway_oled_ack_fail = gw_ssd1306_get_sw_ack_fail_count();
        g_gateway_oled_scl_level = (uint32_t)HAL_GPIO_ReadPin(OLED_SCL_GPIO_Port, OLED_SCL_Pin);
        g_gateway_oled_sda_level = (uint32_t)HAL_GPIO_ReadPin(OLED_SDA_GPIO_Port, OLED_SDA_Pin);
        console_write_status("OLED probe SW", last_status);

        if (last_status == GW_OK) {
            strict_status = GW_OK;
            break;
        }

        /*
         * OLED 未响应时给模块留出短暂恢复时间，避免连续 START/STOP 在上电边界上
         * 造成误判；该函数只在任务上下文调用，可以安全使用 osDelay。
         */
        gateway_busy_delay_ms(20u);
    }

    /*
     * 厂家 SSD1315 IIC 例程：地址 0x78(7 位 0x3C)、Page Addressing Mode、
     * WaitAck 不读取 SDA。用于尽可能复现厂家点亮流程。
     */
    g_gateway_oled_bus = 11u;
    g_gateway_oled_addr = GW_SSD1306_I2C_ADDR_7BIT;
    last_status = gw_ssd1306_init_vendor_software_i2c(&s_oled,
                                                      OLED_SCL_GPIO_Port,
                                                      OLED_SCL_Pin,
                                                      OLED_SDA_GPIO_Port,
                                                      OLED_SDA_Pin,
                                                      GW_SSD1306_I2C_ADDR_7BIT);
    g_gateway_oled_status = (strict_status == GW_OK) ? GW_OK : GW_ERR_IO;
    g_gateway_oled_ack_fail = gw_ssd1306_get_sw_ack_fail_count();
    g_gateway_oled_scl_level = (uint32_t)HAL_GPIO_ReadPin(OLED_SCL_GPIO_Port, OLED_SCL_Pin);
    g_gateway_oled_sda_level = (uint32_t)HAL_GPIO_ReadPin(OLED_SDA_GPIO_Port, OLED_SDA_Pin);
    console_write_status("OLED vendor SW", last_status);
    if (strict_status == GW_OK) {
        return GW_OK;
    }

    if (oled_i2c != 0) {
        for (uint32_t i = 0u; i < (sizeof(oled_addr_list) / sizeof(oled_addr_list[0])); ++i) {
            const uint8_t addr = oled_addr_list[i];

            g_gateway_oled_bus = 2u;
            g_gateway_oled_addr = addr;
            last_status = gw_ssd1306_init(&s_oled, oled_i2c, addr);
            g_gateway_oled_status = last_status;
            g_gateway_oled_ack_fail = 0u;
            g_gateway_oled_scl_level = 1u;
            g_gateway_oled_sda_level = 1u;
            console_write_status("OLED probe HW", last_status);

            if (last_status == GW_OK) {
                return GW_OK;
            }

            gateway_busy_delay_ms(20u);
        }
    }

    return last_status;
}

/* 控制 ESP8266 复位引脚并记录复位原因。 */
static uint8_t gateway_esp_hardware_reset(const char *reason, uint8_t force)
{
    char line[96];
    uint32_t now = HAL_GetTick();

    if (force == 0u && g_gateway_esp_hw_reset_count != 0u &&
        (uint32_t)(now - s_esp_last_hw_reset_ms) < GATEWAY_ESP_RESET_COOLDOWN_MS) {
        return 0u;
    }
    gw_esp8266_set_rx_observer(&s_esp8266, NULL, NULL);
    s_v3_registered = 0u;
    g_gateway_esp_status = GW_ERR_NOT_READY;
    g_gateway_mqtt_status = GW_ERR_NOT_READY;
    gateway_sync_network_event_bits(GW_ERR_NOT_READY);
    g_gateway_esp_hw_reset_count++;
    s_esp_last_hw_reset_ms = now;
    (void)snprintf(line, sizeof(line), "ESP HW RESET PC13 count=%lu reason=%s",
                   (unsigned long)g_gateway_esp_hw_reset_count, reason);
    console_write_line(line);
    HAL_GPIO_WritePin(ESP8266_RST_GPIO_Port, ESP8266_RST_Pin, GPIO_PIN_RESET);
    vTaskDelay(pdMS_TO_TICKS(GATEWAY_ESP_RESET_LOW_MS));
    HAL_GPIO_WritePin(ESP8266_RST_GPIO_Port, ESP8266_RST_Pin, GPIO_PIN_SET);
    gateway_heartbeat(GATEWAY_HB_NETWORK);
    vTaskDelay(pdMS_TO_TICKS(GATEWAY_ESP_BOOT_WAIT_MS));
    gateway_heartbeat(GATEWAY_HB_NETWORK);
    return 1u;
}

#if GW_ESP_TARGET_BAUD > 115200
extern gw_status_t gw_esp8266_switch_baud_session(gw_esp8266_t *dev, uint32_t baudrate);
#endif

/* 扫描支持的串口速率，识别 ESP-AT 后再执行联网。 */
static gw_status_t gateway_esp_connect_wifi_auto_baud(UART_HandleTypeDef *esp_uart)
{
    static const uint32_t baud_list[] = {115200u, 9600u, 74880u, 115200u};
    gw_status_t status = GW_ERR_TIMEOUT;

    s_esp_at_probe_failed = 0u;

    /*
     * ESP8266 模块可能来自不同 AT 固件版本，默认波特率不完全一致。
     * 因此启动时按常见波特率依次探测，客户更换模块时通常无需重新编译代码。
     */
    for (uint32_t i = 0u; i < (sizeof(baud_list) / sizeof(baud_list[0])); ++i) {
        char line[96];
        uint32_t baud = baud_list[i];

        (void)gw_esp8266_init(&s_esp8266, esp_uart);
#if GW_ESP_RX_BLOCKING_WAIT
        status = gw_esp8266_bind_rx_task(&s_esp8266);
        if (status != GW_OK) {
            return status;
        }
#endif
        status = gw_esp8266_set_baudrate(&s_esp8266, baud);
        g_gateway_esp_baud = baud;
        if (status != GW_OK) {
            g_gateway_esp_status = status;
            continue;
        }

        (void)snprintf(line, sizeof(line), "ESP AT probe baud=%lu", (unsigned long)baud);
        console_write_line(line);
        status = gw_esp8266_probe_at(&s_esp8266, 1500u);
        gateway_heartbeat(GATEWAY_HB_NETWORK);
        g_gateway_esp_status = status;
        if (status == GW_OK) {
            console_write_line("ESP AT OK");
        } else {
            (void)snprintf(line,
                           sizeof(line),
                           "ESP AT ERR status=%d uart=0x%lX rxovr=%lu rsp=%u",
                           (int)status,
                           (unsigned long)HAL_UART_GetError(esp_uart),
                           (unsigned long)s_esp8266.rx_overflow_count,
                           (unsigned)s_esp8266.last_response_len);
            console_write_line(line);
        }
        console_write_line(s_esp8266.last_response);
        if (status == GW_OK) {
#if GW_ESP_TARGET_BAUD > 115200
            if (baud == 115200u) {
                status = gw_esp8266_switch_baud_session(&s_esp8266, GW_ESP_TARGET_BAUD);
                (void)snprintf(line, sizeof(line), "ESP UART target=%lu result=%d rsp=%s",
                               (unsigned long)GW_ESP_TARGET_BAUD, (int)status, s_esp8266.last_response);
                console_write_line(line);
                if (status != GW_OK) {
                    (void)gateway_esp_hardware_reset("baud switch failed", 1u);
                    (void)gw_esp8266_set_baudrate(&s_esp8266, 115200u);
                    g_gateway_esp_baud = 115200u;
                    return status;
                }
                g_gateway_esp_baud = GW_ESP_TARGET_BAUD;
            }
#endif
            status = gw_esp8266_connect_wifi(&s_esp8266, GW_WIFI_SSID, GW_WIFI_PASSWORD, 25000u);
            g_gateway_esp_status = status;
            return status;
        }
    }

    s_esp_at_probe_failed = 1u;
    return status;
}

/* 把加速度换成协议使用的 mg 数值。 */
static int32_t gateway_g_to_mg(float value_g)
{
    float scaled = value_g * 1000.0f;

    if (scaled >= 0.0f) {
        return (int32_t)(scaled + 0.5f);
    }

    return (int32_t)(scaled - 0.5f);
}

/* 挂起任务调度，保护 DHT11 脉宽采样，硬件中断仍可响应。 */
static void gateway_dht11_timing_enter(void *context)
{
    (void)context;
    vTaskSuspendAll();
}

/* 恢复 DHT11 采样前的调度状态。 */
static void gateway_dht11_timing_exit(void *context)
{
    (void)context;
    (void)xTaskResumeAll();
}

/* 连接 Broker 后建立下行订阅并上报设备状态。 */
static gw_status_t gateway_mqtt_connect_and_announce(uint32_t uptime_ms)
{
    char topic[64];
    char payload[192];
    int written;
    gw_status_t status;

    written = snprintf(topic, sizeof(topic), "gateway/%s/status", GW_DEVICE_ID);
    if ((written <= 0) || ((size_t)written >= sizeof(topic))) {
        return GW_ERR_OVERFLOW;
    }

    status = gw_esp8266_mqtt_connect(&s_esp8266,
                                     GW_MQTT_CLIENT_ID,
                                     GW_MQTT_HOST,
                                     (uint16_t)GW_MQTT_PORT,
                                     (uint16_t)GW_MQTT_KEEPALIVE_SEC);
    g_gateway_mqtt_status = status;
    if (status != GW_OK) {
        if ((uint32_t)(uptime_ms - s_last_mqtt_error_log_tick) >= 10000u) {
            char line[192];

            /* step 记录 AT-MQTT 失败步骤；mode 为 0 未连接、1 AT、2 TCP。
             * connack=0xFF 表示未收到 TCP CONNACK；resp 为可打印化 AT 应答。
             */
            (void)snprintf(line,
                           sizeof(line),
                           "MQTT connect ERR status=%d step=%u mode=%u connack=0x%02X uart=0x%lX rxovr=%lu rsp=%u resp=",
                           (int)status,
                           (unsigned)s_esp8266.mqtt_at_step_fail,
                           (unsigned)s_esp8266.mqtt_transport_mode,
                           (unsigned)s_esp8266.last_connack_rc,
                           (unsigned long)HAL_UART_GetError(s_esp_uart),
                           (unsigned long)s_esp8266.rx_overflow_count,
                           (unsigned)s_esp8266.last_response_len);
            console_write_line(line);
            console_write_line(s_esp8266.last_response);
            s_last_mqtt_error_log_tick = uptime_ms;
        }
        return status;
    }

    s_mqtt_publish_fail_streak = 0u;

    written = snprintf(payload,
                       sizeof(payload),
                       "{\"device_id\":\"%s\",\"online\":true,\"wifi_online\":true,\"wifi_ssid\":\"%s\",\"fw_version\":\"%s\",\"uptime_ms\":%lu,\"mock\":false}",
                       GW_DEVICE_ID,
                       GW_WIFI_SSID,
                       GW_FIRMWARE_VERSION,
                       (unsigned long)uptime_ms);
    if ((written <= 0) || ((size_t)written >= sizeof(payload))) {
        return GW_ERR_OVERFLOW;
    }

    status = gw_esp8266_mqtt_publish(&s_esp8266, topic, payload, 1u, 0u, 5000u);
    if (status == GW_OK) {
        g_gateway_mqtt_publish_count++;
        s_mqtt_publish_fail_streak = 0u;
    } else {
        g_gateway_mqtt_publish_fail++;
        if (s_mqtt_publish_fail_streak < 0xFFu) {
            s_mqtt_publish_fail_streak++;
        }
        if (s_mqtt_publish_fail_streak >= GATEWAY_MQTT_PUBLISH_FAIL_LIMIT) {
            /* 连续失败才认为链路失效，交给上层的周期重连逻辑处理。 */
            g_gateway_mqtt_status = status;
        }
    }

    return status;
}

/**
 * @brief 统一记录 MQTT 发布结果，连续失败达到阈值后才触发重连。
 *
 * 所有发布路径共用失败计数。单次 AT 应答超时后立即重连会让 ESP8266
 * 同时保留旧 MQTT 会话并创建新会话；连续三次失败才认为链路确实不可用。
 */
static void gateway_mqtt_record_publish_result(gw_status_t status)
{
    if (status == GW_OK) {
        s_mqtt_publish_fail_streak = 0u;
        g_gateway_mqtt_publish_count++;
        return;
    }

    g_gateway_mqtt_publish_fail++;
    if (s_mqtt_publish_fail_streak < 0xFFu) {
        s_mqtt_publish_fail_streak++;
    }
    if (s_mqtt_publish_fail_streak >= GATEWAY_MQTT_PUBLISH_FAIL_LIMIT) {
        g_gateway_mqtt_status = status;
        console_write_line("MQTT publish failures reached limit; reconnect scheduled");
    }
}

/* 发布设备在线状态和固件版本等状态字段。 */
static gw_status_t gateway_mqtt_publish_status(uint32_t uptime_ms, gw_status_t esp_status)
{
    char topic[64];
    char payload[192];
    int written;

    written = snprintf(topic, sizeof(topic), "gateway/%s/status", GW_DEVICE_ID);
    if ((written <= 0) || ((size_t)written >= sizeof(topic))) {
        return GW_ERR_OVERFLOW;
    }

    written = snprintf(payload,
                       sizeof(payload),
                       "{\"device_id\":\"%s\",\"online\":true,\"wifi_online\":%s,\"wifi_ssid\":\"%s\",\"fw_version\":\"%s\",\"uptime_ms\":%lu,\"mock\":false}",
                       GW_DEVICE_ID,
                       (esp_status == GW_OK) ? "true" : "false",
                       (esp_status == GW_OK) ? GW_WIFI_SSID : "",
                       GW_FIRMWARE_VERSION,
                       (unsigned long)uptime_ms);
    if ((written <= 0) || ((size_t)written >= sizeof(payload))) {
        return GW_ERR_OVERFLOW;
    }

    return gw_esp8266_mqtt_publish(&s_esp8266, topic, payload, 1u, 0u, 5000u);
}

/* 分配下一条 V3 上行消息的序号。 */
static uint32_t gateway_mqtt_next_sequence(void)
{
    uint32_t sequence;

    taskENTER_CRITICAL();
    s_mqtt_sequence++;
    if (s_mqtt_sequence == 0u) {
        s_mqtt_sequence = 1u;
    }
    sequence = s_mqtt_sequence;
    taskEXIT_CRITICAL();
    return sequence;
}

/* 按 V3 格式组帧并发布到设备上行 Topic。 */
static gw_status_t gateway_v3_publish(uint8_t flags, uint16_t command,
                                      const uint8_t *payload, uint16_t payload_length,
                                      uint32_t *sequence_out)
{
    uint8_t frame[GW_V3_MAX_FRAME];
    size_t frame_length = 0u;
    uint32_t sequence = gateway_mqtt_next_sequence();
    gw_status_t status = gw_v3_frame_encode(flags, GATEWAY_V3_DEVICE_ID, sequence,
                                             command, payload, payload_length,
                                             frame, sizeof(frame), &frame_length);
    if (status == GW_OK) {
        status = gw_esp8266_mqtt_publish_binary(&s_esp8266, s_v3_up_topic,
                                                frame, (uint32_t)frame_length,
                                                1u, 0u, 5000u);
    }
    if ((status == GW_OK) && (sequence_out != NULL)) {
        *sequence_out = sequence;
    }
    return status;
}

#if GW_AUDIO_FFT_ENABLE && GW_FFT_WEB_STREAM_ENABLE
/* 从最新特征快照组装 0x8017，上报受连接、节流和业务忙闲条件限制。 */
static void gateway_signal_publish(uint32_t now)
{
    static gw_audio_features_t snapshot;
    static gateway_signal_window_snapshot_t window;
    static uint8_t payload[GW_SIGNAL_PAYLOAD_BYTES];
    static uint8_t frame[GW_SIGNAL_PAYLOAD_BYTES + GW_V3_OVERHEAD];
    static uint32_t last_sent;
    size_t length = 0u;
    gw_status_t status;
    /* 等待 PCM ACK 时仍可能立即发出下一包，摘要留到上传结束或暂停。 */
    if ((s_audio_capture_active != 0u) &&
        ((s_audio_window_ready == 0u) || (s_audio_window.paused == 0u))) {
        return;
    }
    if ((g_gateway_mqtt_status != GW_OK) || (s_v3_registered == 0u) ||
        (s_runtime_network_publish_enabled == 0u) ||
        ((uint32_t)(now-last_sent) < GW_SIGNAL_STREAM_PERIOD_MS) ||
        (xQueuePeek(s_signal_audio_queue, &snapshot, 0u) != pdPASS)) return;
    if ((g_gateway_ota_phase == GW_OTA_PHASE_RECEIVING) ||
        (g_gateway_ota_phase == GW_OTA_PHASE_READY) ||
        (g_gateway_ota_phase == GW_OTA_PHASE_INSTALLING) ||
        (g_gateway_ota_phase == GW_OTA_PHASE_RECOVERING)) return;
    last_sent = now;
    if ((uint32_t)(now-snapshot.timestamp_ms) > 15000u) snapshot.valid=0u;
    (void)gw_signal_encode_audio(payload, sizeof(payload), &snapshot, now);
    if(xQueuePeek(s_signal_window_queue,&window,0u)==pdPASS) {
        if((uint32_t)(now-window.window.end_ms)>2500u) {
            window.window.audio_valid=0;window.window.vibration_valid=0;
#if GW_FUSION_DETECT_ENABLE
            window.fusion.state=GW_FUSION_SENSOR_INVALID;
            window.fusion.audio_score_valid = window.fusion.vibration_score_valid = 0u;
            window.fusion.audio_hit = window.fusion.vibration_hit = 0u;
            window.fusion.red_alarm = 0u;
#endif
        }
        (void)gw_signal_encode_window(payload,sizeof(payload),&window.window);
#if GW_FUSION_DETECT_ENABLE
        (void)gw_signal_encode_fusion(payload,sizeof(payload),&window.fusion);
#endif
    }
    payload[71]=(uint8_t)((GW_AUDIO_FFT_ENABLE?1u:0u)|(GW_VIBRATION_FEATURE_ENABLE?2u:0u)|(GW_FUSION_DETECT_ENABLE?4u:0u));
    status=gw_v3_frame_encode(0u, GATEWAY_V3_DEVICE_ID, gateway_mqtt_next_sequence(),
        GW_V3_CMD_SIGNAL_SUMMARY, payload, sizeof(payload), frame, sizeof(frame), &length);
    if(status==GW_OK) status=gw_esp8266_mqtt_publish_binary(&s_esp8266, s_v3_up_topic,
        frame, (uint32_t)length, 0u, 0u, 5000u);
    gateway_mqtt_record_publish_result(status);
}
#endif

/* 发布设备注册请求，供后端识别设备及当前版本。 */
static gw_status_t gateway_v3_publish_register(uint32_t now)
{
    uint8_t payload[GW_V3_REGISTER_SIZE];
    gw_v3_register_t value = {
        1u,
        1u,
        GW_V3_CAP_TELEMETRY | GW_V3_CAP_AUDIO_CAPTURE |
            GW_V3_CAP_RELIABLE_UPLOAD | GW_V3_CAP_OTA_DATA_PLANE,
        GW_FIRMWARE_VERSION_PACKED,
        0u,
        0u
    };

    if (s_v3_boot_id == 0u) {
        s_v3_boot_id = (now != 0u) ? now : 1u;
    }
    /* 重发注册仍使用本次启动的 boot ID，供服务器关联重连消息。 */
    value.boot_id = s_v3_boot_id;
    value.reset_reason = gw_watchdog_get_reset_reason();
    if (gw_v3_register_encode(&value, payload, sizeof(payload)) != GW_OK) {
        return GW_ERR_INVALID_ARG;
    }
    s_v3_last_register_ms = now;
    return gateway_v3_publish(GW_V3_FLAG_ACK_REQUIRED, GW_V3_CMD_REGISTER,
                              payload, sizeof(payload), NULL);
}

/* 发布设备心跳和本次启动的运行信息。 */
static gw_status_t gateway_v3_publish_heartbeat(uint32_t now, gw_status_t esp_status)
{
    uint8_t payload[GW_V3_HEARTBEAT_SIZE + GW_V3_DIAGNOSTICS_SIZE + 88u];
    gw_v3_heartbeat_t value;
    gw_v3_diagnostics_t diagnostics;

    memset(&value, 0, sizeof(value));
    value.uptime_ms = now;
    value.wifi_online = (esp_status == GW_OK) ? 1u : 0u;
    value.mqtt_online = (g_gateway_mqtt_status == GW_OK) ? 1u : 0u;
    value.audio_state = (s_audio_capture_active != 0u) ? 3u :
                        ((s_audio_capture_persisting != 0u) ? 2u :
                         ((s_audio_capture_collecting != 0u) ? 1u : 0u));
    value.offline_records = s_offline_pending_count;
    value.last_error = (int32_t)g_gateway_mqtt_status;
    if (gw_v3_heartbeat_encode(&value, payload, sizeof(payload)) != GW_OK) {
        return GW_ERR_INVALID_ARG;
    }
    memset(&diagnostics, 0, sizeof(diagnostics));
    diagnostics.reset_reason = gw_watchdog_get_reset_reason();
    diagnostics.boot_id = s_v3_boot_id;
    diagnostics.offline_capacity_bytes = (OTA_OFFLINE_SIZE / OTA_EXT_FLASH_SECTOR_SIZE) *
        ((OTA_EXT_FLASH_SECTOR_SIZE / GW_OFFLINE_SLOT_SIZE) - 1u) * GW_OFFLINE_SLOT_SIZE;
    diagnostics.offline_free_bytes = s_offline_free_bytes;
    diagnostics.offline_overwritten = s_offline_overwritten_count;
    diagnostics.fault_log_drops = s_fault_log_drop_count;
    diagnostics.stale_mask = g_gateway_rtos_stale_mask;
    diagnostics.log_drops = g_gateway_log_drop_count;
    diagnostics.sensor_drops = g_gateway_sensor_queue_drop_count;
    diagnostics.audio_pool_failures = g_gateway_audio_pool_alloc_failures;
    diagnostics.audio_queue_drops = g_gateway_audio_dsp_queue_drops;
    diagnostics.esp_reset_count = g_gateway_esp_hw_reset_count;
    diagnostics.stack_warning_words = GW_STACK_WARNING_WORDS;
    diagnostics.stack_critical_words = GW_STACK_CRITICAL_WORDS;
    diagnostics.log_queue_peak = (uint16_t)g_gateway_log_queue_peak;
    diagnostics.sensor_queue_peak = (uint16_t)g_gateway_sensor_queue_peak;
    diagnostics.audio_pool_peak = (uint16_t)g_gateway_audio_pool_peak_used;
    diagnostics.storage_ready = s_offline_store_ready;
    for (uint32_t i = 0u; i < (uint32_t)GATEWAY_HB_COUNT; ++i) {
        uint32_t words = g_gateway_task_stack_min_words[i];
        diagnostics.stack_min_words[i] = (uint16_t)words;
        if (gw_stack_severity(words) != 0u) diagnostics.stack_low_mask |= 1u << i;
    }
    if (gw_v3_diagnostics_encode(&diagnostics, payload + GW_V3_HEARTBEAT_SIZE,
                                 GW_V3_DIAGNOSTICS_SIZE) != GW_OK) {
        return GW_ERR_INVALID_ARG;
    }
    /* Resource extension v1: fixed big-endian words, no allocation or heap walk. */
    {
        audio_block_pool_stats_t pool;
        audio_block_pool_get_stats(&pool);
        const uint32_t resources[22] = {
            0x44520108u, configTOTAL_HEAP_SIZE,
            xPortGetFreeHeapSize(), xPortGetMinimumEverFreeHeapSize(),
            uxTaskGetNumberOfTasks(), g_gateway_inmp441_half_irq,
            g_gateway_inmp441_full_irq, gw_watchdog_is_started(),
            gw_watchdog_get_timeout_ms(), gw_watchdog_get_kick_count(),
            pool.used, AUDIO_BLOCK_COUNT, sizeof(audio_block_t),
            gw_runtime_stats_get_cpu_load_percent(),
            (GATEWAY_STACK_AUDIO_WORDS * sizeof(StackType_t)), (GATEWAY_STACK_SUPERVISOR_WORDS * sizeof(StackType_t)),
            (GATEWAY_STACK_SENSOR_WORDS * sizeof(StackType_t)), (GATEWAY_STACK_EVENT_RECORDER_WORDS * sizeof(StackType_t)),
            (GATEWAY_STACK_PROCESS_WORDS * sizeof(StackType_t)), (GATEWAY_STACK_NETWORK_WORDS * sizeof(StackType_t)),
            (GATEWAY_STACK_STORAGE_WORDS * sizeof(StackType_t)), (GATEWAY_STACK_UI_WORDS * sizeof(StackType_t))
        };
        for (uint32_t i = 0u; i < 22u; ++i) {
            uint8_t *out = payload + GW_V3_HEARTBEAT_SIZE + GW_V3_DIAGNOSTICS_SIZE + i * 4u;
            out[0] = (uint8_t)(resources[i] >> 24);
            out[1] = (uint8_t)(resources[i] >> 16);
            out[2] = (uint8_t)(resources[i] >> 8);
            out[3] = (uint8_t)resources[i];
        }
    }
    return gateway_v3_publish(0u, GW_V3_CMD_HEARTBEAT, payload, sizeof(payload), NULL);
}

/* 将环境、振动和水音 RMS 快照编码为 V3 遥测。 */
static gw_status_t gateway_v3_publish_telemetry(const gateway_telemetry_snapshot_t *snapshot)
{
    uint8_t payload[GW_V3_TELEMETRY_SIZE];
    gw_v3_telemetry_t value;

    memset(&value, 0, sizeof(value));
    value.timestamp_ms = snapshot->timestamp_ms;
    value.valid_mask = (snapshot->dht_status == GW_OK ? 0x0003u : 0u) |
                       (snapshot->vibration.valid != 0u ? 0x0004u : 0u) | 0x0008u;
    value.temperature_centi_c = (int16_t)((int16_t)snapshot->dht.temperature_c * 100);
    value.humidity_centi_pct = (uint16_t)snapshot->dht.humidity_percent * 100u;
    value.cpu_centi_pct = (uint16_t)snapshot->cpu_load * 100u;
    value.vibration_x_mg = (uint32_t)(snapshot->vibration.rms_x_g * 1000.0f + 0.5f);
    value.vibration_y_mg = (uint32_t)(snapshot->vibration.rms_y_g * 1000.0f + 0.5f);
    value.vibration_z_mg = (uint32_t)(snapshot->vibration.rms_z_g * 1000.0f + 0.5f);
    value.vibration_total_mg = (uint32_t)(snapshot->vibration.rms_total_g * 1000.0f + 0.5f);
    value.vibration_peak_mg = (uint32_t)(snapshot->vibration.peak_total_g * 1000.0f + 0.5f);
    value.audio_rms_pcm = (uint32_t)snapshot->audio.rms_pcm;
    value.audio_peak_pcm = (uint32_t)(int32_t)snapshot->audio.peak_pcm;
    value.audio_samples = snapshot->audio.sample_count;
    value.fifo_overruns = snapshot->vibration.fifo_overrun_count;
    if (gw_v3_telemetry_encode(&value, payload, sizeof(payload)) != GW_OK) {
        return GW_ERR_INVALID_ARG;
    }
    return gateway_v3_publish(0u, GW_V3_CMD_TELEMETRY, payload, sizeof(payload), NULL);
}

/* 把待持久化记录提交给存储任务，调用方无需直接访问 NOR。 */
static gw_status_t gateway_offline_queue_record(uint8_t record_type,
                                                uint16_t command,
                                                uint64_t timestamp_ms,
                                                uint8_t flags,
                                                const uint8_t *data,
                                                uint16_t data_length)
{
    gateway_offline_request_t request;

    if ((s_offline_request_queue == NULL) ||
        (data_length > GATEWAY_OFFLINE_V3_DATA_MAX) ||
        ((data_length != 0u) && (data == NULL))) {
        return GW_ERR_INVALID_ARG;
    }
    memset(&request, 0, sizeof(request));
    request.kind = GATEWAY_OFFLINE_APPEND;
    request.record_type = record_type;
    request.command = command;
    request.timestamp_ms = timestamp_ms;
    request.flags = flags;
    request.data_length = data_length;
    if (data_length != 0u) {
        memcpy(request.data, data, data_length);
    }
    return (xQueueSend(s_offline_request_queue, &request, 0u) == pdPASS) ?
           GW_OK : GW_ERR_BUSY;
}

/* 将故障事件包装成持久化日志记录。 */
static uint8_t gateway_fault_log(uint16_t event_code, uint8_t severity,
                              const char *message)
{
    gateway_offline_request_t request;
    size_t length;

    if (message == NULL || s_offline_request_queue == NULL) {
        s_fault_log_drop_count++;
        return 0u;
    }
    length = strlen(message);
    if (length > GW_OFFLINE_RECORD_DATA_MAX) {
        length = GW_OFFLINE_RECORD_DATA_MAX;
    }
    memset(&request, 0, sizeof(request));
    request.kind = GATEWAY_OFFLINE_APPEND_FAULT;
    request.command = event_code;
    request.flags = severity;
    request.timestamp_ms = HAL_GetTick();
    request.data_length = (uint16_t)length;
    memcpy(request.data, message, length);
    if (xQueueSend(s_offline_request_queue, &request, 0u) != pdPASS) {
        s_fault_log_drop_count++;
        return 0u;
    }
    return 1u;
}

/* 把监测快照转成离线区使用的记录。 */
static gw_status_t gateway_offline_queue_telemetry(
    const gateway_telemetry_snapshot_t *snapshot)
{
    uint8_t payload[GW_V3_TELEMETRY_SIZE];
    gw_v3_telemetry_t value;

    memset(&value, 0, sizeof(value));
    value.timestamp_ms = snapshot->timestamp_ms;
    value.valid_mask = (snapshot->dht_status == GW_OK ? 0x0003u : 0u) |
                       (snapshot->vibration.valid != 0u ? 0x0004u : 0u) | 0x0008u;
    value.temperature_centi_c = (int16_t)((int16_t)snapshot->dht.temperature_c * 100);
    value.humidity_centi_pct = (uint16_t)snapshot->dht.humidity_percent * 100u;
    value.cpu_centi_pct = (uint16_t)snapshot->cpu_load * 100u;
    value.vibration_x_mg = (uint32_t)(snapshot->vibration.rms_x_g * 1000.0f + 0.5f);
    value.vibration_y_mg = (uint32_t)(snapshot->vibration.rms_y_g * 1000.0f + 0.5f);
    value.vibration_z_mg = (uint32_t)(snapshot->vibration.rms_z_g * 1000.0f + 0.5f);
    value.vibration_total_mg = (uint32_t)(snapshot->vibration.rms_total_g * 1000.0f + 0.5f);
    value.vibration_peak_mg = (uint32_t)(snapshot->vibration.peak_total_g * 1000.0f + 0.5f);
    value.audio_rms_pcm = (uint32_t)snapshot->audio.rms_pcm;
    value.audio_peak_pcm = (uint32_t)(int32_t)snapshot->audio.peak_pcm;
    value.audio_samples = snapshot->audio.sample_count;
    value.fifo_overruns = snapshot->vibration.fifo_overrun_count;
    if (gw_v3_telemetry_encode(&value, payload, sizeof(payload)) != GW_OK) {
        return GW_ERR_INVALID_ARG;
    }
    return gateway_offline_queue_record(GW_OFFLINE_RECORD_TELEMETRY,
                                        GW_V3_CMD_TELEMETRY,
                                        snapshot->timestamp_ms, 0u,
                                        payload, sizeof(payload));
}

/* 将调用方提交的 CAN 数据交给网关发送队列。 */
int32_t gw_gateway_can_submit(uint32_t timestamp_ms, uint32_t can_id,
                              uint8_t flags, const uint8_t *data,
                              uint8_t data_length)
{
    gateway_can_message_t message;

    if ((s_can_queue == NULL) || (data_length > GW_V3_CAN_MAX_DATA_BYTES) ||
        ((data_length != 0u) && (data == NULL))) {
        return (int32_t)GW_ERR_INVALID_ARG;
    }
    memset(&message, 0, sizeof(message));
    message.timestamp_ms = timestamp_ms;
    message.can_id = can_id;
    message.flags = flags;
    message.data_length = data_length;
    if (data_length != 0u) {
        memcpy(message.data, data, data_length);
    }
    return (xQueueSend(s_can_queue, &message, 0u) == pdPASS) ?
           (int32_t)GW_OK : (int32_t)GW_ERR_BUSY;
}

/* 取待上报 CAN 数据并封装成 V3 上行帧。 */
static void gateway_can_publish_next(void)
{
    gateway_can_message_t message;
    gw_v3_can_data_t can_value;
    uint8_t payload[GW_V3_CAN_HEADER_SIZE + GW_V3_CAN_MAX_DATA_BYTES];
    uint16_t payload_length = 0u;
    gw_status_t status = GW_ERR_NOT_READY;

    if (xQueueReceive(s_can_queue, &message, 0u) != pdPASS) {
        return;
    }
    memset(&can_value, 0, sizeof(can_value));
    can_value.timestamp_ms = message.timestamp_ms;
    can_value.can_id = message.can_id;
    can_value.flags = message.flags;
    can_value.data_length = message.data_length;
    can_value.data = message.data;
    if (gw_v3_can_data_encode(&can_value, payload, sizeof(payload),
                              &payload_length) != GW_OK) {
        return;
    }
    if ((g_gateway_mqtt_status == GW_OK) && (s_v3_registered != 0u) &&
        (s_runtime_network_publish_enabled != 0u)) {
        status = gateway_v3_publish(GW_V3_FLAG_ACK_REQUIRED,
                                    GW_V3_CMD_CAN_DATA,
                                    payload, payload_length, NULL);
        gateway_mqtt_record_publish_result(status);
    }
    if (status != GW_OK) {
        (void)gateway_offline_queue_record(GW_OFFLINE_RECORD_CAN,
                                           GW_V3_CMD_CAN_DATA,
                                           message.timestamp_ms,
                                           message.flags,
                                           payload, payload_length);
    }
}

/* 分配告警事件的对象编号。 */
static uint32_t gateway_alarm_allocate_id(void)
{
    uint32_t alarm_id;

    /*
     * alarm_id 同时作为自动录音 capture_id。加入音频累计样本数可避免 MCU 复位后
     * 从 1 重新计数，与 PC 数据库中的旧事件冲突。
     */
    alarm_id = 0x80000000u ^ g_gateway_inmp441_samples ^ HAL_GetTick() ^
               s_alarm_next_id++;
    if (alarm_id == 0u) {
        alarm_id = 1u;
    }
    if (s_alarm_next_id == 0u) {
        s_alarm_next_id = 1u;
    }
    return alarm_id;
}

/* 上报一次告警状态切换。 */
static void gateway_alarm_publish_transition(uint32_t alarm_id,
                                             uint16_t alarm_type, uint8_t state,
                                             uint32_t value, uint32_t threshold,
                                             uint32_t timestamp_ms)
{
    uint8_t payload[GW_V3_ALARM_SIZE];
    gw_v3_alarm_t alarm;

    memset(&alarm, 0, sizeof(alarm));
    alarm.alarm_id = alarm_id;
    alarm.timestamp_ms = timestamp_ms;
    alarm.alarm_type = alarm_type;
    alarm.level = 2u;
    alarm.state = state;
    alarm.value = (int32_t)value;
    alarm.threshold = (int32_t)threshold;
    if (gw_v3_alarm_encode(&alarm, payload, sizeof(payload)) == GW_OK) {
        gw_status_t status = GW_ERR_NOT_READY;
        if ((g_gateway_mqtt_status == GW_OK) && (s_v3_registered != 0u) &&
            (s_runtime_network_publish_enabled != 0u)) {
            status = gateway_v3_publish(GW_V3_FLAG_ACK_REQUIRED,
                                        GW_V3_CMD_ALARM,
                                        payload, sizeof(payload), NULL);
            gateway_mqtt_record_publish_result(status);
        }
        if (status != GW_OK) {
            (void)gateway_offline_queue_record(GW_OFFLINE_RECORD_ALARM,
                                               GW_V3_CMD_ALARM,
                                               timestamp_ms, 0u,
                                               payload, sizeof(payload));
        }
    }
}

/* 通知后端指定录音请求失败并附结果码。 */
static void gateway_audio_publish_capture_failed(void)
{
    uint32_t capture_id = s_audio_alarm_capture_id;

    if (capture_id == 0u) {
        return;
    }
    gateway_alarm_publish_transition(capture_id, 2u, 0u,
                                     g_gateway_inmp441_rms_pcm,
                                     s_runtime_audio_threshold_pcm,
                                     HAL_GetTick());
    /* 保持 s_audio_alarm_active，直到声级回落，避免持续强声反复触发。 */
    s_audio_alarm_capture_id = 0u;
}

#if !GW_FUSION_EVENT_ENABLE
/* 按当前监测特征更新阈值报警状态。 */
static void gateway_alarm_service(const gateway_telemetry_snapshot_t *snapshot)
{
    uint32_t vibration_mg =
        (uint32_t)(snapshot->vibration.rms_total_g * 1000.0f + 0.5f);
    uint32_t audio_pcm = (uint32_t)snapshot->audio.rms_pcm;
    uint32_t threshold = s_runtime_vibration_threshold_mg;

    if (threshold != 0u) {
        if ((s_vibration_alarm_active == 0u) && (vibration_mg >= threshold)) {
            s_vibration_alarm_active = 1u;
            gateway_alarm_publish_transition(gateway_alarm_allocate_id(),
                                             1u, 1u, vibration_mg, threshold,
                                             snapshot->timestamp_ms);
        } else if ((s_vibration_alarm_active != 0u) &&
                   (vibration_mg < ((threshold * 9u) / 10u))) {
            s_vibration_alarm_active = 0u;
            gateway_alarm_publish_transition(gateway_alarm_allocate_id(),
                                             1u, 0u, vibration_mg, threshold,
                                             snapshot->timestamp_ms);
        }
    } else {
        s_vibration_alarm_active = 0u;
    }

    threshold = s_runtime_audio_threshold_pcm;
    if (threshold != 0u) {
        if ((s_audio_alarm_active == 0u) && (audio_pcm >= threshold)) {
            uint32_t alarm_id = gateway_alarm_allocate_id();
            gw_status_t capture_status;

            capture_status = gateway_audio_start_capture(
                alarm_id, GATEWAY_AUDIO_CAPTURE_DURATION_MS);
            if (capture_status == GW_OK) {
                s_audio_alarm_active = 1u;
                s_audio_alarm_capture_id = alarm_id;
                console_write_line("AUDIO alarm auto capture accepted (10s)");
                gateway_alarm_publish_transition(alarm_id,
                                                 2u, 1u, audio_pcm, threshold,
                                                 snapshot->timestamp_ms);
            } else {
                /* 不创建一个永远等不到 PCM 的后台记录。下一周期可以再次尝试。 */
                console_write_line("AUDIO alarm auto capture unavailable");
            }
        } else if ((s_audio_alarm_active != 0u) &&
                   (audio_pcm < ((threshold * 9u) / 10u)) &&
                   (s_audio_capture_collecting == 0u) &&
                   (s_audio_capture_persisting == 0u) &&
                   (s_audio_capture_active == 0u)) {
            /*
             * 录音和可靠上传未结束前保持告警锁定。否则声级在阈值附近波动时会
             * 反复触发，而 SRAM/Flash 忙时无法启动新采集。
             */
            s_audio_alarm_active = 0u;
            if (s_audio_alarm_capture_id != 0u) {
                gateway_alarm_publish_transition(s_audio_alarm_capture_id,
                                                 2u, 0u, audio_pcm, threshold,
                                                 snapshot->timestamp_ms);
                s_audio_alarm_capture_id = 0u;
            }
        }
    } else {
        s_audio_alarm_active = 0u;
    }
}

#else
/* NetworkTask 保留告警 ID，并调用现有录音入口；PCM 到达后服务端才建立记录。 */
static void gateway_fusion_alarm_service(void)
{
    static uint32_t alarm_id;
    gateway_fusion_event_t event;
    if (xQueueReceive(s_fusion_event_queue, &event, 0u) != pdPASS) return;
    if (event.raised != 0u) {
        alarm_id = gateway_alarm_allocate_id();
        if (gateway_audio_start_capture(alarm_id, GATEWAY_AUDIO_CAPTURE_DURATION_MS) == GW_OK) {
            console_write_line("FUSION alarm auto capture accepted (10s)");
        } else {
            console_write_line("FUSION alarm auto capture unavailable");
            (void)gateway_fault_log(GATEWAY_FAULT_SIGNAL_FUSION, GATEWAY_FAULT_SEVERITY_WARNING,
                                    "FUSION capture unavailable");
        }
        gateway_alarm_publish_transition(alarm_id, 3u, 1u, event.score_centi,
            (uint32_t)(GW_FUSION_ALARM_SCORE * 100.0f), event.timestamp_ms);
    } else if (alarm_id != 0u) {
        gateway_alarm_publish_transition(alarm_id, 3u, 0u, event.score_centi,
            (uint32_t)(GW_FUSION_RECOVERY_SCORE * 100.0f), event.timestamp_ms);
        alarm_id = 0u;
    }
}

/* 处理声振融合报警与恢复切换，受事件编译开关控制。 */
static void gateway_fusion_report_transition(const gateway_signal_window_snapshot_t *snapshot)
{
    const gw_fusion_result_t *fusion = &snapshot->fusion;
    const gw_signal_window_result_t *window = &snapshot->window;
    gateway_fusion_event_t event;
    char line[160];
    if (!fusion->raised && !fusion->cleared) return;
    event.timestamp_ms = window->end_ms;
    event.score_centi = (uint32_t)(fusion->fusion_score * 100.0f + 0.5f);
    event.raised = fusion->raised;
    (void)snprintf(line, sizeof(line),
        "FUSION w=%lu state=%u score_x100=%lu rms_pcm=%lu vib_mg=%lu p2p_mg=%lu",
        (unsigned long)window->window_id, (unsigned)fusion->state,
        (unsigned long)event.score_centi, (unsigned long)(window->audio_rms * 32768.0f),
        (unsigned long)(window->vibration.total_rms_g * 1000.0f),
        (unsigned long)(window->vibration.maximum_p2p_g * 1000.0f));
    (void)gateway_fault_log(GATEWAY_FAULT_SIGNAL_FUSION, fusion->raised ? GATEWAY_FAULT_SEVERITY_WARNING :
                           GATEWAY_FAULT_SEVERITY_INFO, line);
    if (xQueueSend(s_fusion_event_queue, &event, 0u) != pdPASS) {
        (void)gateway_fault_log(GATEWAY_FAULT_SIGNAL_FUSION, GATEWAY_FAULT_SEVERITY_WARNING,
                                "FUSION transition queue full");
    }
}
#endif

/* 订阅旧录音命令 Topic。 */
static gw_status_t gateway_mqtt_subscribe_audio_command(void)
{
    if (s_audio_cmd_topic[0] == '\0') {
        return GW_ERR_NOT_READY;
    }

    return gw_esp8266_mqtt_subscribe(&s_esp8266, s_audio_cmd_topic, 1u);
}

/**
 * @brief 订阅 OTA 下行主题。
 *
 * 与音频命令主题分开：OTA 载荷是二进制，必须走长度解析路径；
 * 混在同一主题上会让"按键选择"退化成正则嗅探，因此约定独立主题。
 */
static gw_status_t gateway_mqtt_subscribe_ota_down(void)
{
    if (s_ota_down_topic[0] == '\0') {
        return GW_ERR_NOT_READY;
    }

    return gw_esp8266_mqtt_subscribe(&s_esp8266, s_ota_down_topic, 0u);
}

/* 订阅设备 V3 下行 Topic。 */
static gw_status_t gateway_mqtt_subscribe_v3_down(void)
{
    return (s_v3_down_topic[0] == '\0') ? GW_ERR_NOT_READY :
           gw_esp8266_mqtt_subscribe(&s_esp8266, s_v3_down_topic, 1u);
}

/* 从轻量命令载荷中提取字符串字段。 */
static uint8_t gateway_json_copy_string(const char *json, const char *key, char *out, size_t out_size)
{
    const char *key_pos;
    const char *colon;
    const char *start;
    const char *end;
    size_t len;

    if ((json == 0) || (key == 0) || (out == 0) || (out_size == 0u)) {
        return 0u;
    }

    key_pos = strstr(json, key);
    if (key_pos == 0) {
        return 0u;
    }
    colon = strchr(key_pos, ':');
    if (colon == 0) {
        return 0u;
    }
    start = strchr(colon, '"');
    if (start == 0) {
        return 0u;
    }
    start++;
    end = strchr(start, '"');
    if (end == 0) {
        return 0u;
    }

    len = (size_t)(end - start);
    if (len >= out_size) {
        len = out_size - 1u;
    }
    memcpy(out, start, len);
    out[len] = '\0';
    return (len > 0u) ? 1u : 0u;
}

/* 从轻量命令载荷中提取无符号整数字段。 */
static uint8_t gateway_json_copy_u32(const char *json, const char *key, uint32_t *value)
{
    const char *key_pos;
    const char *colon;
    char *end;
    unsigned long parsed;

    if ((json == 0) || (key == 0) || (value == 0)) {
        return 0u;
    }
    key_pos = strstr(json, key);
    if (key_pos == 0) {
        return 0u;
    }
    colon = strchr(key_pos, ':');
    if (colon == 0) {
        return 0u;
    }
    parsed = strtoul(colon + 1, &end, 10);
    if ((end == (colon + 1)) || (parsed > 0xFFFFFFFFul)) {
        return 0u;
    }
    *value = (uint32_t)parsed;
    return 1u;
}

/* 读取录音上传阶段测时使用的周期计数。 */
static uint32_t gateway_audio_cycles(void)
{
#ifdef GW_HOST_TEST
    return HAL_GetTick() * 168000u;
#else
    return DWT->CYCCNT;
#endif
}

/* 汇总输出一次录音上传的分段耗时统计。 */
static void gateway_audio_report_metrics(void)
{
    static const char *names[6] = {"queue_cmd", "cmd_prompt", "data_tx", "tx_response", "send_ack", "tx_end_ack"};
    uint32_t divisor = SystemCoreClock / 1000000u;
    uint8_t i;
    if (!s_audio_report_pending || !divisor) return;
    s_audio_report_pending = 0u;
    for (i = 0u; i < 6u; ++i) {
        gw_audio_stage_t *p = &s_audio_stages[i];
        (void)snprintf(s_audio_metrics_line, sizeof(s_audio_metrics_line),
            "AUDIO UP stage=%s min=%lu avg=%lu max=%lu n=%lu skip=%lu us",
            names[i], (unsigned long)(p->minimum / divisor),
            (unsigned long)(p->count ? p->sum / p->count / divisor : 0u),
            (unsigned long)(p->maximum / divisor), (unsigned long)p->count,
            (unsigned long)p->rejected);
        console_write_line(s_audio_metrics_line);
    }
}

/* 按录音对象、V3 序号和分包号核对业务 ACK。 */
static uint8_t gateway_audio_accept_ack(const gw_v3_ack_t *ack)
{
    uint8_t slot;
    uint32_t now = HAL_GetTick();
    if (!s_audio_capture_active || !s_audio_window_ready || s_audio_window.paused) return 0u;
    if (ack->original_command == GW_V3_CMD_AUDIO_CHUNK) {
        if (ack->object_id != s_audio_capture_id || ack->ack_type != 1u ||
            ack->result_code > GW_V3_RESULT_DUPLICATE || s_audio_end_pending) return 0u;
        slot = (uint8_t)(ack->packet_seq % s_audio_window.window);
        if (ack->packet_seq >= s_audio_window.base && ack->packet_seq < s_audio_window.next_new &&
            s_audio_window.slot[slot].inflight && s_audio_slot_packet[slot] == ack->packet_seq &&
            s_audio_slot_sequence[slot] == ack->original_sequence) {
            uint32_t elapsed = now - s_audio_slot_tick[slot];
            uint32_t end = gateway_audio_cycles();
            gw_audio_stage_add(&s_audio_stages[4], s_audio_slot_cycles[slot], end, elapsed);
            if (s_audio_tx_publish_in_progress && s_audio_publishing_slot == slot && (s_audio_at_trace.valid & 4u))
                gw_audio_stage_add(&s_audio_stages[5], s_audio_at_trace.data_end, end, elapsed);
            else if (s_audio_slot_data_valid[slot])
                gw_audio_stage_add(&s_audio_stages[5], s_audio_slot_data_end[slot], end, elapsed);
            g_gateway_audio_tx_acks++;
            g_gateway_audio_tx_ack_ms += elapsed;
            if (elapsed > g_gateway_audio_tx_ack_max_ms) g_gateway_audio_tx_ack_max_ms = elapsed;
            if (s_audio_tx_publish_in_progress) g_gateway_audio_tx_early_acks++;
            (void)auw_on_ack(&s_audio_window, (uint16_t)ack->packet_seq);
            s_audio_capture_next_chunk = auw_acked_count(&s_audio_window);
            return 1u;
        }
        return 0u;
    }
    if (!s_audio_end_pending || !s_audio_waiting_ack || ack->ack_type != 0u ||
        ack->original_command != GW_V3_CMD_AUDIO_END || ack->object_id != s_audio_capture_id ||
        ack->original_sequence != s_audio_pending_sequence) return 0u;
    if (ack->result_code == GW_V3_RESULT_SEQUENCE_ERROR && ack->packet_seq < s_audio_window.total) {
        /* END reports missing durable data: replay from zero with the supplied module API. */
        (void)auw_init(&s_audio_window, (uint16_t)s_audio_capture_total_chunks,
                       GW_AUDIO_UPLOAD_WINDOW, GATEWAY_AUDIO_ACK_TIMEOUT_MS, GATEWAY_AUDIO_MAX_RETRIES);
        s_audio_end_pending = s_audio_waiting_ack = s_audio_retry_count = 0u;
        return 1u;
    }
    if (ack->result_code <= GW_V3_RESULT_DUPLICATE && ack->packet_seq == s_audio_window.total) {
        uint32_t id = s_audio_capture_id;
        s_audio_capture_active = s_audio_end_pending = s_audio_waiting_ack = 0u;
        (void)xQueueOverwrite(s_audio_manual_complete_queue, &id);
        g_gateway_audio_tx_elapsed_ms = now - s_audio_tx_started_ms;
        s_audio_report_pending = 1u;
        console_write_line("AUDIO V3 upload complete");
        return 1u;
    }
    return 0u;
}

/* 按线上大端 PCM16 字节顺序计算整段录音 CRC32。 */
static uint32_t gateway_audio_pcm_be_crc32(const volatile int16_t *samples,
                                           uint32_t sample_count)
{
    uint8_t be[2];
    uint32_t crc = GW_CRC32_INIT;
    uint32_t index;

    for (index = 0u; index < sample_count; ++index) {
        uint16_t raw = (uint16_t)samples[index];
        be[0] = (uint8_t)(raw >> 8u);
        be[1] = (uint8_t)raw;
        crc = gw_crc32_update(crc, be, sizeof(be));
    }
    return gw_crc32_finalize(crc);
}

/* 从录音持久化区恢复待上传快照及上传状态。 */
static void gateway_audio_restore_persisted_capture(void)
{
    volatile uint16_t *snapshot_region = NULL;
    audio_event_descriptor_t descriptor;

    if (s_audio_recovery_ready == 0u) {
        return;
    }
    descriptor = s_audio_recovery_descriptor;
    s_audio_recovery_ready = 0u;
    if ((descriptor.record_kind != AUDIO_EVENT_KIND_MANUAL_CAPTURE) ||
        (descriptor.upload_state != AUDIO_EVENT_UPLOAD_PENDING) ||
        (bsp_ext_sram_map16(BSP_EXT_SRAM_AUDIO_SNAPSHOT_OFFSET,
                            descriptor.sample_count, &snapshot_region) != GW_OK)) {
        console_write_line("AUDIO V3 recovery metadata invalid");
        return;
    }

    s_audio_capture_pcm = (volatile int16_t *)snapshot_region;
    s_audio_capture_id = descriptor.event_id;
    s_audio_capture_requested_samples = descriptor.sample_count;
    s_audio_capture_samples = descriptor.sample_count;
    s_audio_capture_total_chunks =
        (descriptor.sample_count + GATEWAY_AUDIO_CHUNK_SAMPLES - 1u) /
        GATEWAY_AUDIO_CHUNK_SAMPLES;
    /* Restart at packet zero; the server's (capture_id, packet_seq) key is idempotent. */
    s_audio_capture_next_chunk = 0u;
    s_audio_window_ready = 0u;
    s_audio_capture_collecting = 0u;
    s_audio_capture_persisting = 0u;
    s_audio_capture_active = 1u;
    s_audio_waiting_ack = 0u;
    s_audio_end_pending = 0u;
    s_audio_retry_count = 0u;
    s_audio_pcm_crc32 = gateway_audio_pcm_be_crc32(s_audio_capture_pcm,
                                                   s_audio_capture_samples);
    console_write_line("AUDIO V3 recovered from flash; upload ready");
}

/* 处理录音开始请求并占用当前录音会话。 */
static gw_status_t gateway_audio_start_capture(uint32_t capture_id, uint32_t duration_ms)
{
    volatile uint16_t *snapshot_region = NULL;
    uint32_t requested_samples;
    gw_status_t status;

    if (capture_id == 0u) {
        return GW_ERR_INVALID_ARG;
    }
    if ((s_audio_capture_collecting != 0u) || (s_audio_capture_active != 0u) ||
        (s_audio_capture_persisting != 0u)) {
        console_write_line("AUDIO PCM capture busy");
        return GW_ERR_BUSY;
    }
    if (duration_ms != GATEWAY_AUDIO_CAPTURE_DURATION_MS) {
        console_write_line("AUDIO PCM unsupported duration (10s only)");
        return GW_ERR_UNSUPPORTED;
    }

    requested_samples = (duration_ms / 1000u) * GW_INMP441_SAMPLE_RATE_HZ;
    if ((requested_samples == 0u) ||
        ((requested_samples * sizeof(int16_t)) > BSP_EXT_SRAM_AUDIO_SNAPSHOT_BYTES)) {
        console_write_line("AUDIO PCM capture exceeds SRAM snapshot");
        return GW_ERR_OVERFLOW;
    }

    s_audio_capture_id = capture_id;

    status = bsp_ext_sram_map16(BSP_EXT_SRAM_AUDIO_SNAPSHOT_OFFSET,
                                requested_samples,
                                &snapshot_region);
    if (status == GW_OK) {
        s_audio_capture_pcm = (volatile int16_t *)snapshot_region;
        status = gw_inmp441_capture_begin(&s_inmp441,
                                          s_audio_capture_pcm,
                                           requested_samples);
    }
    if (status != GW_OK) {
        s_audio_capture_collecting = 0u;
        s_audio_capture_active = 0u;
        console_write_line("AUDIO PCM capture start ERR");
        return status;
    }

    s_audio_capture_requested_samples = requested_samples;
    s_audio_capture_samples = 0u;
    s_audio_capture_total_chunks = 0u;
    s_audio_capture_next_chunk = 0u;
    s_audio_window_ready = 0u;
    s_audio_capture_collecting = 1u;
    s_audio_capture_active = 0u;
    s_audio_capture_persisting = 0u;
    s_audio_waiting_ack = 0u;
    s_audio_end_pending = 0u;
    s_audio_retry_count = 0u;
    s_audio_pcm_crc32 = 0u;
    console_write_line("AUDIO PCM 10s capture started");
    return GW_OK;
}

/* 推进录音、持久化与待上传之间的状态。 */
static void gateway_audio_update_capture(void)
{
    gw_inmp441_capture_status_t status = {0};
    gw_status_t persist_status;

    gateway_audio_restore_persisted_capture();
    if (s_audio_capture_persisting != 0u) {
        if (xQueueReceive(s_audio_manual_persist_result_queue, &persist_status, 0u) == pdPASS) {
            s_audio_capture_persisting = 0u;
            if (persist_status == GW_OK) {
                s_audio_capture_active = 1u;
                console_write_line("AUDIO PCM flash verified; V3 upload ready");
            } else {
                s_audio_capture_active = 0u;
                gateway_audio_publish_capture_failed();
                console_write_line("AUDIO PCM flash persist ERR");
            }
        }
        return;
    }

    if (s_audio_capture_collecting == 0u) {
        return;
    }
    gw_inmp441_capture_get_status(&s_inmp441, &status);
    if (status.active != 0u) {
        return;
    }

    s_audio_capture_collecting = 0u;
    if ((status.complete == 0u) || (status.valid == 0u) ||
        (status.captured_samples != s_audio_capture_requested_samples)) {
        s_audio_capture_active = 0u;
        gateway_audio_publish_capture_failed();
        console_write_line("AUDIO PCM capture invalid");
        return;
    }

    s_audio_capture_samples = status.captured_samples;
    s_audio_capture_total_chunks =
        (s_audio_capture_samples + GATEWAY_AUDIO_CHUNK_SAMPLES - 1u) /
        GATEWAY_AUDIO_CHUNK_SAMPLES;
    s_audio_capture_next_chunk = 0u;
    s_audio_window_ready = 0u;
    {
        uint8_t le[2];
        uint32_t flash_crc = GW_CRC32_INIT;
        audio_event_descriptor_t descriptor;
        s_audio_pcm_crc32 = gateway_audio_pcm_be_crc32(s_audio_capture_pcm,
                                                       s_audio_capture_samples);
        for (uint32_t index = 0u; index < s_audio_capture_samples; ++index) {
            uint16_t raw = (uint16_t)s_audio_capture_pcm[index];
            le[0] = (uint8_t)raw;
            le[1] = (uint8_t)(raw >> 8u);
            flash_crc = gw_crc32_update(flash_crc, le, sizeof(le));
        }
        memset(&descriptor, 0, sizeof(descriptor));
        descriptor.event_id = s_audio_capture_id;
        descriptor.trigger_timestamp_ms = HAL_GetTick();
        descriptor.sample_rate_hz = GW_INMP441_SAMPLE_RATE_HZ;
        descriptor.sample_count = s_audio_capture_samples;
        descriptor.data_crc32 = gw_crc32_finalize(flash_crc);
        descriptor.record_kind = AUDIO_EVENT_KIND_MANUAL_CAPTURE;
        descriptor.upload_state = AUDIO_EVENT_UPLOAD_PENDING;
        descriptor.upload_cursor = 0u;
        if (xQueueOverwrite(s_audio_manual_persist_queue, &descriptor) != pdPASS) {
            gateway_audio_publish_capture_failed();
            console_write_line("AUDIO PCM persist queue ERR");
            return;
        }
    }
    s_audio_capture_persisting = 1u;
    s_audio_capture_active = 0u;
    console_write_line("AUDIO PCM 10s ready; persisting flash");
}

/* 检查请求时长是否在振动原始采集支持的范围内。 */
static uint8_t gateway_vibration_duration_supported(uint32_t duration_ms)
{
    return ((duration_ms == 5000u) || (duration_ms == 10000u) ||
            (duration_ms == 30000u) || (duration_ms == 60000u)) ? 1u : 0u;
}

/* 对线上大端 XYZ 样本顺序计算整段 CRC32。 */
static uint32_t gateway_vibration_xyz_be_crc32(const volatile int16_t *samples,
                                               uint32_t sample_count)
{
    uint8_t xyz_be[6];
    uint32_t crc = GW_CRC32_INIT;
    uint32_t index;

    for (index = 0u; index < sample_count; ++index) {
        uint16_t x = (uint16_t)samples[index * 3u];
        uint16_t y = (uint16_t)samples[index * 3u + 1u];
        uint16_t z = (uint16_t)samples[index * 3u + 2u];
        xyz_be[0] = (uint8_t)(x >> 8u);
        xyz_be[1] = (uint8_t)x;
        xyz_be[2] = (uint8_t)(y >> 8u);
        xyz_be[3] = (uint8_t)y;
        xyz_be[4] = (uint8_t)(z >> 8u);
        xyz_be[5] = (uint8_t)z;
        crc = gw_crc32_update(crc, xyz_be, sizeof(xyz_be));
    }
    return gw_crc32_finalize(crc);
}

/* 建立原始 XYZ 采集会话并准备存放样本。 */
static gw_status_t gateway_vibration_start_capture(uint32_t capture_id,
                                                   uint32_t duration_ms)
{
    volatile uint16_t *region = NULL;
    uint32_t requested_samples;
    gw_status_t status;

    if ((capture_id == 0u) ||
        (gateway_vibration_duration_supported(duration_ms) == 0u)) {
        return GW_ERR_INVALID_ARG;
    }
    if ((s_vibration_capture_collecting != 0u) ||
        (s_vibration_capture_active != 0u)) {
        return GW_ERR_BUSY;
    }
    if ((xEventGroupGetBits(s_system_events) & GATEWAY_EVT_SRAM_VALIDATED) == 0u) {
        return GW_ERR_NOT_READY;
    }

    requested_samples = (duration_ms / 1000u) * GW_ADXL345_DEFAULT_ODR_HZ;
    if ((requested_samples == 0u) ||
        ((requested_samples * 3u * sizeof(int16_t)) > BSP_EXT_SRAM_VIBRATION_BYTES)) {
        return GW_ERR_OVERFLOW;
    }
    status = bsp_ext_sram_map16(BSP_EXT_SRAM_VIBRATION_OFFSET,
                                requested_samples * 3u, &region);
    if (status != GW_OK) {
        return status;
    }

    taskENTER_CRITICAL();
    s_vibration_capture_xyz = (volatile int16_t *)region;
    s_vibration_capture_id = capture_id;
    s_vibration_capture_requested_samples = requested_samples;
    s_vibration_capture_samples = 0u;
    s_vibration_capture_total_chunks = 0u;
    s_vibration_capture_next_chunk = 0u;
    s_vibration_capture_crc32 = 0u;
    s_vibration_capture_overrun_start = gw_adxl345_get_fifo_overrun_count(&s_adxl345);
    s_vibration_capture_flags = 0u;
    s_vibration_waiting_ack = 0u;
    s_vibration_end_pending = 0u;
    s_vibration_retry_count = 0u;
    s_vibration_capture_active = 0u;
    /* This flag is written last so SensorTask never observes partial metadata. */
    s_vibration_capture_collecting = 1u;
    taskEXIT_CRITICAL();
    console_write_line("VIB raw capture started");
    return GW_OK;
}

/* 向当前会话追加 XYZ 样本，按剩余容量限制写入。 */
static void gateway_vibration_capture_append(const gw_adxl345_raw_sample_t *samples,
                                             uint16_t count)
{
    uint32_t available;
    uint32_t copy_count;
    uint32_t base;
    uint32_t index;

    if ((samples == NULL) || (count == 0u) ||
        (s_vibration_capture_collecting == 0u) ||
        (s_vibration_capture_xyz == NULL)) {
        return;
    }
    base = s_vibration_capture_samples;
    if (base >= s_vibration_capture_requested_samples) {
        return;
    }
    available = s_vibration_capture_requested_samples - base;
    copy_count = ((uint32_t)count < available) ? (uint32_t)count : available;
    for (index = 0u; index < copy_count; ++index) {
        s_vibration_capture_xyz[(base + index) * 3u] = samples[index].x;
        s_vibration_capture_xyz[(base + index) * 3u + 1u] = samples[index].y;
        s_vibration_capture_xyz[(base + index) * 3u + 2u] = samples[index].z;
    }
    s_vibration_capture_samples = base + copy_count;

    if (s_vibration_capture_samples == s_vibration_capture_requested_samples) {
        uint32_t overruns = gw_adxl345_get_fifo_overrun_count(&s_adxl345);
        if (overruns != s_vibration_capture_overrun_start) {
            s_vibration_capture_flags |= GW_V3_VIBRATION_FLAG_FIFO_OVERRUN;
        }
        s_vibration_capture_total_chunks =
            (s_vibration_capture_samples + GW_V3_VIBRATION_MAX_SAMPLES - 1u) /
            GW_V3_VIBRATION_MAX_SAMPLES;
        s_vibration_capture_crc32 =
            gateway_vibration_xyz_be_crc32(s_vibration_capture_xyz,
                                           s_vibration_capture_samples);
        /* active is the release marker consumed by NetworkTask. */
        s_vibration_capture_collecting = 0u;
        s_vibration_capture_active = 1u;
        console_write_line("VIB raw capture complete; V3 upload ready");
    }
}

/**
 * @brief 处理一条音频 JSON 命令载荷。
 *
 * 载荷来自 gw_mqtt_rx 解析出的、已经按长度切好的 MQTT 报文，不再是拼接的
 * ESP-AT 异步文本；JSON 不含 0x00，可在长度校验后作为字符串处理。
 */
static void gateway_audio_handle_command_payload(const uint8_t *payload, uint32_t length)
{
    char text[GATEWAY_AUDIO_COMMAND_BYTES];
    char capture_id[40];
    uint32_t duration_ms;

    if ((payload == 0) || (length == 0u) || (length >= (uint32_t)sizeof(text))) {
        return;
    }

    memcpy(text, payload, length);
    text[length] = '\0';

    if (strstr(text, "audio_capture") == 0) {
        return;
    }
    if (gateway_json_copy_string(text, "\"capture_id\"", capture_id, sizeof(capture_id)) == 0u) {
        return;
    }
    if (gateway_json_copy_u32(text, "\"duration_ms\"", &duration_ms) == 0u) {
        return;
    }

    console_write_line("AUDIO CMD RX");
    (void)gateway_audio_start_capture((uint32_t)strtoul(capture_id, NULL, 10), duration_ms);
}

/* 构造 V3 业务 ACK 并排队交给网络发送。 */
static gw_status_t gateway_v3_queue_ack(const gw_v3_frame_t *received,
                                        uint8_t ack_type,
                                        uint8_t result_code,
                                        uint64_t object_id,
                                        uint32_t packet_seq)
{
    uint8_t payload[GW_V3_ACK_SIZE];
    size_t frame_length = 0u;
    gw_v3_ack_t ack;
    gateway_ota_response_t response;
    gw_status_t status;

    ack.original_command = received->command;
    ack.original_sequence = received->sequence;
    ack.ack_type = ack_type;
    ack.result_code = result_code;
    ack.object_id = object_id;
    ack.packet_seq = packet_seq;
    status = gw_v3_ack_encode(&ack, payload, sizeof(payload));
    if (status == GW_OK) {
        status = gw_v3_frame_encode(GW_V3_FLAG_RESPONSE, GATEWAY_V3_DEVICE_ID,
                                    gateway_mqtt_next_sequence(), GW_V3_CMD_ACK,
                                    payload, sizeof(payload), response.frame, sizeof(response.frame),
                                    &frame_length);
    }
    if (status == GW_OK) {
        response.length = (uint32_t)frame_length;
        status = (xQueueSend(s_v3_response_queue, &response, 0u) == pdPASS) ?
                 GW_OK : GW_ERR_BUSY;
    }
    return status;
}

/* 构造 V3 错误反馈并排队交给网络发送。 */
static gw_status_t gateway_v3_queue_error(const gw_v3_frame_t *received,
                                          uint16_t error_code)
{
    uint8_t payload[GW_V3_ERROR_SIZE];
    size_t frame_length = 0u;
    gw_v3_error_t error_value;
    gateway_ota_response_t response;
    gw_status_t status;

    error_value.original_command = received->command;
    error_value.original_sequence = received->sequence;
    error_value.error_code = error_code;
    status = gw_v3_error_encode(&error_value, payload, sizeof(payload));
    if (status == GW_OK) {
        status = gw_v3_frame_encode(GW_V3_FLAG_RESPONSE | GW_V3_FLAG_ERROR,
                                    GATEWAY_V3_DEVICE_ID, gateway_mqtt_next_sequence(),
                                    GW_V3_CMD_ERROR, payload, sizeof(payload),
                                    response.frame, sizeof(response.frame),
                                    &frame_length);
    }
    if (status == GW_OK) {
        response.length = (uint32_t)frame_length;
        status = (xQueueSend(s_v3_response_queue, &response, 0u) == pdPASS) ?
                 GW_OK : GW_ERR_BUSY;
    }
    return status;
}

static void gateway_v3_submit_ota(const gw_v3_frame_t *frame);

/* 应用设备运行控制命令并返回 V3 处理结果。 */
static uint8_t gateway_v3_apply_run_control(const gw_v3_run_control_t *request)
{
    uint8_t known_targets = GW_V3_TARGET_SENSOR | GW_V3_TARGET_AUDIO |
                            GW_V3_TARGET_NETWORK;

    if ((request->target_mask != GW_V3_TARGET_ALL) &&
        ((request->target_mask & (uint8_t)~known_targets) != 0u)) {
        return GW_V3_RESULT_BAD_PAYLOAD;
    }
    if (request->action == GW_V3_RUN_ACTION_RESET) {
        if (request->target_mask != GW_V3_TARGET_ALL) {
            return GW_V3_RESULT_BAD_PAYLOAD;
        }
        s_control_reset_at_ms = HAL_GetTick() + 250u;
        return GW_V3_RESULT_OK;
    }
    if ((request->action != GW_V3_RUN_ACTION_START) &&
        (request->action != GW_V3_RUN_ACTION_STOP)) {
        return GW_V3_RESULT_BAD_PAYLOAD;
    }
    {
        uint8_t enabled = (request->action == GW_V3_RUN_ACTION_START) ? 1u : 0u;
        uint8_t targets = (request->target_mask == GW_V3_TARGET_ALL) ?
                          known_targets : request->target_mask;
        if ((targets & GW_V3_TARGET_SENSOR) != 0u) {
            s_runtime_sensor_enabled = enabled;
        }
        if ((targets & GW_V3_TARGET_AUDIO) != 0u) {
            s_runtime_audio_enabled = enabled;
        }
        if ((targets & GW_V3_TARGET_NETWORK) != 0u) {
            /* Keep the MQTT control plane alive; this flag only gates business uplinks. */
            s_runtime_network_publish_enabled = enabled;
        }
    }
    return GW_V3_RESULT_OK;
}

/* 检查下行配置并更新可在运行期调整的参数。 */
static uint8_t gateway_v3_apply_config(const gw_v3_config_t *request)
{
    if ((request->telemetry_period_ms < GATEWAY_DHT_SAMPLE_PERIOD_MS) ||
        (request->telemetry_period_ms > 60000u) ||
        (request->vibration_odr_hz != GW_ADXL345_DEFAULT_ODR_HZ) ||
        (request->vibration_watermark != GW_ADXL345_FIFO_WATERMARK) ||
        (request->flags != 0u)) {
        return GW_V3_RESULT_BAD_PAYLOAD;
    }
    s_runtime_telemetry_period_ms = request->telemetry_period_ms;
    s_runtime_vibration_threshold_mg = request->vibration_threshold_mg;
    s_runtime_audio_threshold_pcm = request->audio_threshold_pcm;
    return GW_V3_RESULT_OK;
}

/* 解码 V3 下行并按命令分派至控制、录音、OTA 或确认路径。 */
/* V3 下行分派
 * 协议层校验帧头、长度和 CRC，命令号决定后续处理路径。
 * 业务处理结果经 ACK 或错误帧返回。
 */
static void gateway_v3_handle_downlink(const uint8_t *payload, uint32_t length)
{
    gw_v3_frame_t frame;
    gw_status_t status = gw_v3_frame_decode(payload, length, &frame);

    if ((status != GW_OK) || (frame.device_id != GATEWAY_V3_DEVICE_ID)) {
        console_write_line("V3 RX invalid");
        return;
    }
    if(frame.command==GW_V3_CMD_SIGNAL_CALIBRATION) {
#if GW_FUSION_DETECT_ENABLE
        gateway_calibration_request_t request;
        uint8_t result=gw_signal_calibration_decode(frame.payload,frame.payload_length,s_v3_boot_id,&request.windows);
        if(result==GW_V3_RESULT_OK) {
            if(s_calibration_seen && frame.sequence==s_calibration_sequence) {
                if (request.windows != s_calibration_windows) {
                    (void)gateway_v3_queue_ack(&frame, 0u, GW_V3_RESULT_BAD_PAYLOAD, s_v3_boot_id, 0u);
                    return;
                }
                if(s_calibration_done) (void)gateway_v3_queue_ack(&frame,0u,
                    s_calibration_result==GW_V3_RESULT_OK?GW_V3_RESULT_DUPLICATE:s_calibration_result,s_v3_boot_id,0u);
                return;
            }
            if(s_calibration_seen && !s_calibration_done) result=GW_V3_RESULT_BUSY;
            else {
                request.sequence=frame.sequence;request.boot_id=s_v3_boot_id;
                taskENTER_CRITICAL();
                s_calibration_sequence=frame.sequence;s_calibration_windows=request.windows;
                s_calibration_seen=1u;s_calibration_done=0u;
                taskEXIT_CRITICAL();
                if(xQueueSend(s_calibration_queue,&request,0u)==pdPASS)return;
                s_calibration_result=GW_V3_RESULT_BUSY;s_calibration_done=1u;
                result=GW_V3_RESULT_BUSY;
            }
        }
        (void)gateway_v3_queue_ack(&frame,0u,result,s_v3_boot_id,0u);
#else
        (void)gateway_v3_queue_ack(&frame,0u,GW_V3_RESULT_UNSUPPORTED_COMMAND,s_v3_boot_id,0u);
#endif
        return;
    }
    if (frame.command == GW_V3_CMD_AUDIO_REQUEST) {
        gw_v3_audio_request_t request;
        uint8_t result = GW_V3_RESULT_BAD_PAYLOAD;
        if ((gw_v3_audio_request_decode(frame.payload, frame.payload_length, &request) == GW_OK) &&
            (request.sample_rate_hz == GW_INMP441_SAMPLE_RATE_HZ) &&
            (request.sample_format == 1u) && (request.channels == 1u)) {
            if ((request.capture_id == s_audio_capture_id) &&
                ((s_audio_capture_collecting != 0u) || (s_audio_capture_persisting != 0u) ||
                 (s_audio_capture_active != 0u))) {
                result = GW_V3_RESULT_DUPLICATE;
            } else {
                status = gateway_audio_start_capture(request.capture_id, request.duration_ms);
                result = (status == GW_OK) ? GW_V3_RESULT_OK :
                         ((status == GW_ERR_BUSY) ? GW_V3_RESULT_BUSY : GW_V3_RESULT_BAD_PAYLOAD);
            }
            (void)gateway_v3_queue_ack(&frame, 0u, result, request.capture_id, 0u);
        } else {
            (void)gateway_v3_queue_ack(&frame, 0u, result, 0u, 0u);
        }
        return;
    }
    if ((frame.command == GW_V3_CMD_OTA_START) ||
        (frame.command == GW_V3_CMD_OTA_CHUNK) ||
        (frame.command == GW_V3_CMD_OTA_END)) {
        gateway_v3_submit_ota(&frame);
        return;
    }
    if (frame.command == GW_V3_CMD_RUN_CONTROL) {
        gw_v3_run_control_t request;
        uint8_t result = GW_V3_RESULT_BAD_PAYLOAD;
        if (gw_v3_run_control_decode(frame.payload, frame.payload_length,
                                     &request) == GW_OK) {
            result = gateway_v3_apply_run_control(&request);
        }
        (void)gateway_v3_queue_ack(&frame, 0u, result, 0u, 0u);
        return;
    }
    if (frame.command == GW_V3_CMD_CONFIG) {
        gw_v3_config_t request;
        uint8_t result = GW_V3_RESULT_BAD_PAYLOAD;
        if (gw_v3_config_decode(frame.payload, frame.payload_length,
                                &request) == GW_OK) {
            result = gateway_v3_apply_config(&request);
        }
        (void)gateway_v3_queue_ack(&frame, 0u, result, 0u, 0u);
        return;
    }
    if (frame.command == GW_V3_CMD_VIBRATION_REQUEST) {
        gw_v3_vibration_request_t request = {0};
        uint8_t result = GW_V3_RESULT_BAD_PAYLOAD;
        status = gw_v3_vibration_request_decode(frame.payload,
                                                frame.payload_length,
                                                &request);
        if ((status == GW_OK) &&
            (request.sample_rate_hz == GW_ADXL345_DEFAULT_ODR_HZ) &&
            (request.range_g == 16u) && (request.sample_format == 1u)) {
            if ((request.capture_id == s_vibration_capture_id) &&
                ((s_vibration_capture_collecting != 0u) ||
                 (s_vibration_capture_active != 0u))) {
                result = GW_V3_RESULT_DUPLICATE;
            } else {
                status = gateway_vibration_start_capture(request.capture_id,
                                                         request.duration_ms);
                result = (status == GW_OK) ? GW_V3_RESULT_OK :
                         ((status == GW_ERR_BUSY) ? GW_V3_RESULT_BUSY :
                          ((status == GW_ERR_NOT_READY) ? GW_V3_RESULT_NOT_READY :
                           GW_V3_RESULT_BAD_PAYLOAD));
            }
        }
        (void)gateway_v3_queue_ack(&frame, 0u, result, request.capture_id, 0u);
        return;
    }
    if (frame.command == GW_V3_CMD_HISTORY_QUERY) {
        gw_v3_history_query_t request = {0};
        uint8_t result = GW_V3_RESULT_BAD_PAYLOAD;
        if ((gw_v3_history_query_decode(frame.payload, frame.payload_length,
                                        &request) == GW_OK) &&
            (request.limit != 0u) && (request.limit <= 1000u) &&
            ((request.to_timestamp_ms == 0u) ||
             (request.to_timestamp_ms >= request.from_timestamp_ms))) {
            gateway_offline_request_t offline_request;
            memset(&offline_request, 0, sizeof(offline_request));
            offline_request.kind = GATEWAY_OFFLINE_HISTORY_QUERY;
            offline_request.history = request;
            result = (xQueueSend(s_offline_request_queue, &offline_request, 0u) == pdPASS) ?
                     GW_V3_RESULT_OK : GW_V3_RESULT_BUSY;
        }
        (void)gateway_v3_queue_ack(&frame, 0u, result, 0u, request.cursor);
        return;
    }
    if (frame.command == GW_V3_CMD_OFFLINE_COMPLETE) {
        gw_v3_offline_complete_t value = {0};
        uint8_t result = GW_V3_RESULT_BAD_PAYLOAD;
        if ((gw_v3_offline_complete_decode(frame.payload,
                                           frame.payload_length,
                                           &value) == GW_OK) &&
            (value.result_code == GW_V3_RESULT_OK) &&
            (value.missing_count == 0u) &&
            (value.record_type != 0u) &&
            (value.confirmed_record_id != 0u)) {
            gateway_offline_request_t offline_request;
            memset(&offline_request, 0, sizeof(offline_request));
            offline_request.kind = GATEWAY_OFFLINE_CONFIRM_THROUGH;
            offline_request.record_type = value.record_type;
            offline_request.record_id = value.confirmed_record_id;
            result = (xQueueSend(s_offline_request_queue, &offline_request, 0u) == pdPASS) ?
                     GW_V3_RESULT_OK : GW_V3_RESULT_BUSY;
        }
        (void)gateway_v3_queue_ack(&frame, 2u, result, value.confirmed_record_id, 0u);
        return;
    }
    if (frame.command == GW_V3_CMD_ACK) {
        gw_v3_ack_t ack;
        if (gw_v3_ack_decode(frame.payload, frame.payload_length, &ack) != GW_OK) {
            return;
        }
        if ((ack.original_command == GW_V3_CMD_REGISTER) &&
            (ack.result_code <= GW_V3_RESULT_DUPLICATE)) {
            s_v3_registered = 1u;
            console_write_line("V3 REGISTER ACK");
            return;
        }
        if (gateway_audio_accept_ack(&ack) != 0u) {
            return;
        }
        if ((s_vibration_waiting_ack != 0u) &&
            (ack.original_sequence == s_vibration_pending_sequence) &&
            (ack.object_id == s_vibration_capture_id) &&
            (ack.result_code <= GW_V3_RESULT_DUPLICATE) &&
            (((s_vibration_end_pending == 0u) &&
              (ack.original_command == GW_V3_CMD_VIBRATION_CHUNK)) ||
             ((s_vibration_end_pending != 0u) &&
              (ack.original_command == GW_V3_CMD_VIBRATION_END)))) {
            s_vibration_waiting_ack = 0u;
            s_vibration_retry_count = 0u;
            if (s_vibration_end_pending != 0u) {
                s_vibration_capture_active = 0u;
                s_vibration_end_pending = 0u;
                console_write_line("VIB V3 upload complete");
            } else {
                s_vibration_capture_next_chunk++;
            }
            return;
        }
        if ((s_offline_waiting_ack == 1u) &&
            (ack.original_command == GW_V3_CMD_HISTORY_DATA) &&
            (ack.original_sequence == s_offline_pending_sequence) &&
            (ack.object_id == s_offline_pending_record_id) &&
            (ack.result_code <= GW_V3_RESULT_DUPLICATE)) {
            gateway_offline_request_t offline_request;
            memset(&offline_request, 0, sizeof(offline_request));
            offline_request.kind = GATEWAY_OFFLINE_CONFIRM;
            offline_request.record_id = ack.object_id;
            offline_request.flags = s_offline_pending_is_query;
            offline_request.record_type = s_offline_pending_record_type;
            if (xQueueSend(s_offline_request_queue, &offline_request, 0u) == pdPASS) {
                s_offline_waiting_ack = 2u;
            }
        }
        return;
    }
    (void)gateway_v3_queue_error(&frame, GW_V3_RESULT_UNSUPPORTED_COMMAND);
}

/** 把一条下行载荷投递给 StorageTask（OTA 数据面唯一所有者）。 */
static void gateway_ota_submit_frame(const uint8_t *payload, uint32_t length)
{
    if ((payload == 0) || (length == 0u) || (length > (uint32_t)GW_OTA_PROTOCOL_MAX_FRAME)) {
        g_gateway_ota_rx_dropped++;
        return;
    }

    memset(&s_ota_pending, 0, sizeof(s_ota_pending));
    s_ota_pending.length = length;
    memcpy(s_ota_pending.payload, payload, length);

    /*
     * 覆盖写而不是阻塞投递：OTA 是"服务器可重传"的协议，队列里的旧帧被覆盖
     * 比让 NetworkTask 卡住（进而拖垮 MQTT 心跳与遥测）安全得多。
     * 队列会复制内容，因此投递成功后 s_ota_pending 可以立刻被复用。
     */
    (void)xQueueOverwrite(s_ota_request_queue, &s_ota_pending);
    g_gateway_ota_rx_frames++;
}

/** Translate a normative V3 OTA command into the proven V1 OTA state machine input. */
static void gateway_v3_submit_ota(const gw_v3_frame_t *frame)
{
    const uint8_t *inner_payload = NULL;
    uint16_t inner_length = 0u;
    uint8_t inner_type;
    uint32_t transfer_id;
    uint32_t packet_seq = 0u;
    uint32_t offset = 0u;
    size_t encoded_length = 0u;
    gw_status_t status;

    memset(&s_ota_pending, 0, sizeof(s_ota_pending));
    if (frame->command == GW_V3_CMD_OTA_START) {
        gw_v3_ota_start_t start;
        status = gw_v3_ota_start_decode(frame->payload, frame->payload_length, &start);
        if (status != GW_OK) {
            (void)gateway_v3_queue_ack(frame, 3u, GW_V3_RESULT_BAD_PAYLOAD, 0u, 0u);
            return;
        }
        inner_type = GW_OTA_CMD_START;
        transfer_id = start.transfer_id;
        inner_payload = start.manifest;
        inner_length = GW_V3_OTA_MANIFEST_SIZE;
    } else if (frame->command == GW_V3_CMD_OTA_CHUNK) {
        gw_v3_ota_chunk_t chunk;
        status = gw_v3_ota_chunk_decode(frame->payload, frame->payload_length, &chunk);
        if (status != GW_OK) {
            (void)gateway_v3_queue_ack(frame, 3u, GW_V3_RESULT_BAD_PAYLOAD, 0u, 0u);
            return;
        }
        inner_type = GW_OTA_CMD_DATA;
        transfer_id = chunk.transfer_id;
        packet_seq = chunk.packet_seq;
        offset = chunk.offset;
        inner_payload = chunk.data;
        inner_length = chunk.data_length;
    } else {
        gw_v3_ota_end_t end;
        status = gw_v3_ota_end_decode(frame->payload, frame->payload_length, &end);
        if (status != GW_OK) {
            (void)gateway_v3_queue_ack(frame, 3u, GW_V3_RESULT_BAD_PAYLOAD, 0u, 0u);
            return;
        }
        inner_type = GW_OTA_CMD_FINISH;
        transfer_id = end.transfer_id;
        packet_seq = 0u;
        offset = end.firmware_size;
    }

    status = gw_ota_protocol_encode(inner_type, transfer_id, packet_seq, offset,
                                    inner_payload, inner_length,
                                    s_ota_pending.payload, sizeof(s_ota_pending.payload),
                                    &encoded_length);
    if (status != GW_OK) {
        (void)gateway_v3_queue_ack(frame, 3u, GW_V3_RESULT_BAD_PAYLOAD,
                                   transfer_id, packet_seq);
        return;
    }
    s_ota_pending.length = (uint32_t)encoded_length;
    s_ota_pending.origin_v3 = 1u;
    s_ota_pending.original_command = frame->command;
    s_ota_pending.original_sequence = frame->sequence;
    s_ota_pending.object_id = transfer_id;
    (void)xQueueOverwrite(s_ota_request_queue, &s_ota_pending);
    g_gateway_ota_rx_frames++;
}

/* NetworkTask 下行路由：OTA 二进制帧交给 StorageTask，音频命令按 JSON 解析。
 * TCP +IPD 无主题，依帧魔数区分二进制与文本。
 * 载荷允许 0x0D/0x0A，不能按行或 strstr 截断。
 */
static void gateway_mqtt_rx_callback(void *context, const gw_mqtt_rx_message_t *message)
{
    (void)context;

    if (message->truncated != 0u) {
        /* 声明长度超过缓冲：帧必然不完整，只有服务器重传才能恢复。 */
        g_gateway_ota_rx_dropped++;
        console_write_line("OTA RX frame too long");
        return;
    }

    if (message->source == GW_MQTT_RX_SOURCE_IPD) {
        /* 单连接透传：没有主题，只能按内容嗅探。 */
        if (gw_ota_transport_looks_like_frame(message->payload, message->payload_length) != 0u) {
            gateway_ota_submit_frame(message->payload, message->payload_length);
        } else if ((message->payload_length >= 3u) &&
                   (message->payload[0] == GW_V3_MAGIC_0) &&
                   (message->payload[1] == GW_V3_MAGIC_1) &&
                   (message->payload[2] == GW_V3_VERSION)) {
            gateway_v3_handle_downlink(message->payload, message->payload_length);
        } else {
            gateway_audio_handle_command_payload(message->payload, message->payload_length);
        }
        return;
    }

    if (strcmp(message->topic, s_ota_down_topic) == 0) {
        gateway_ota_submit_frame(message->payload, message->payload_length);
        return;
    }

    if (strcmp(message->topic, s_audio_cmd_topic) == 0) {
        gateway_audio_handle_command_payload(message->payload, message->payload_length);
        return;
    }
    if (strcmp(message->topic, s_v3_down_topic) == 0) {
        gateway_v3_handle_downlink(message->payload, message->payload_length);
        return;
    }

    /* 其它主题：本设备未订阅，属于配置漂移，只丢弃不报错。 */
}

/**
 * @brief AT 命令等待期间同步旁路 MQTT URC，防止下行包被 OK 等待逻辑吞掉。
 */
static uint8_t gateway_mqtt_rx_observer(void *context, uint8_t byte)
{
    gw_mqtt_rx_stats_t before;
    gw_mqtt_rx_stats_t after;
    uint8_t was_in_message;

    (void)context;
    was_in_message = gw_mqtt_rx_in_message(&s_mqtt_rx);
    gw_mqtt_rx_get_stats(&s_mqtt_rx, &before);
    gw_mqtt_rx_feed_byte(&s_mqtt_rx, byte);
    gw_mqtt_rx_get_stats(&s_mqtt_rx, &after);

    return ((was_in_message != 0u) ||
            (gw_mqtt_rx_in_message(&s_mqtt_rx) != 0u) ||
            (after.messages != before.messages)) ? 1u : 0u;
}

/**
 * @brief 排空 ESP8266 环形缓冲的原始字节并喂给长度驱动解析器。
 *
 * 直接读原始字节而不是走 gw_esp8266_poll 的 384 字节文本缓冲：
 * 文本缓冲会在第一个 0x00 处截断，二进制 OTA 帧无法通过它。
 */
static void gateway_mqtt_drain_rx(void)
{
    uint8_t chunk[GATEWAY_OTA_DRAIN_BYTES];
    uint32_t got;

    /* 限制每轮取串口原始字节的次数，留出时间服务网络任务的其他分支。 */
    for (uint32_t guard = 0u; guard < 8u; ++guard) {
        got = gw_esp8266_rx_read(&s_esp8266, chunk, (uint32_t)sizeof(chunk));
        if (got == 0u) {
            break;
        }
        gw_mqtt_rx_feed(&s_mqtt_rx, chunk, got);
    }
}

/** 发送 StorageTask 产出的上行 OTA 帧（ACK/STATUS）。 */
static void gateway_ota_publish_pending(void)
{
    gateway_ota_response_t response;

    while (xQueueReceive(s_ota_response_queue, &response, 0u) == pdPASS) {
        gw_status_t status = gw_esp8266_mqtt_publish_binary(&s_esp8266,
                                                            s_ota_up_topic,
                                                            response.frame,
                                                            response.length,
                                                            0u,
                                                            0u,
                                                            5000u);
        gateway_mqtt_record_publish_result(status);
        if (status == GW_OK) {
            g_gateway_ota_tx_frames++;
        } else {
            g_gateway_ota_tx_fail++;
        }
    }
}

/* 把排队中的 V3 响应发往上行 Topic。 */
static void gateway_v3_publish_pending(void)
{
    gateway_ota_response_t response;

    while (xQueueReceive(s_v3_response_queue, &response, 0u) == pdPASS) {
        gw_status_t status = gw_esp8266_mqtt_publish_binary(&s_esp8266,
                                                            s_v3_up_topic,
                                                            response.frame,
                                                            response.length,
                                                            1u, 0u, 5000u);
        gateway_mqtt_record_publish_result(status);
    }
}

/* 推进录音滑动窗口，发送新包、重发超时包或等待结束确认。 */
/* 录音分包发送
 * 按包号读取录音快照中的样本，并转换成协议规定的大端 PCM。
 * 分包 ACK 推进滑动窗口，AUDIO_END 的 ACK 确认整段上传完成。
 */
static gw_status_t gateway_audio_publish_next_chunk(void)
{
    static uint8_t payload[GW_V3_MAX_PAYLOAD], frame[GW_V3_MAX_FRAME];
    static uint8_t pcm_be[GW_V3_AUDIO_SAMPLES_PER_CHUNK * 2u];
    uint16_t payload_length = 0u, packet = 0u;
    uint8_t slot = 0u, retry = 0u, is_data = 0u;
    uint32_t offset, remain, now = HAL_GetTick(), queued;
    size_t frame_length = 0u;
    gw_status_t status;
    auw_action_t action;
    if (!s_audio_capture_active) return GW_ERR_NOT_READY;
    if (!s_audio_window_ready) {
        if (auw_init(&s_audio_window, (uint16_t)s_audio_capture_total_chunks,
                      GW_AUDIO_UPLOAD_WINDOW, GATEWAY_AUDIO_ACK_TIMEOUT_MS, GATEWAY_AUDIO_MAX_RETRIES) != 0)
            return GW_ERR_INVALID_ARG;
        s_audio_window_ready = 1u;
        s_audio_paused_reported = 0u;
        s_audio_tx_started_ms = now;
        memset(s_audio_stages, 0, sizeof(s_audio_stages));
        g_gateway_audio_tx_attempts = g_gateway_audio_tx_failures = g_gateway_audio_tx_retries = 0u;
        g_gateway_audio_tx_publish_ms = g_gateway_audio_tx_publish_max_ms = 0u;
        g_gateway_audio_tx_ack_ms = g_gateway_audio_tx_ack_max_ms = g_gateway_audio_tx_acks = 0u;
        g_gateway_audio_tx_early_acks = g_gateway_audio_tx_elapsed_ms = 0u;
    }
    action = auw_poll(&s_audio_window, now);
    packet = action.packet_seq;
    slot = (uint8_t)(packet % s_audio_window.window);
    if (action.kind == AUW_ACT_PAUSE) {
        if (!s_audio_paused_reported) {
            s_audio_paused_reported = s_audio_report_pending = 1u;
            console_write_line("AUDIO V3 upload paused: ACK timeout; flash retained");
        }
        return GW_ERR_NOT_READY;
    }
    if (action.kind == AUW_ACT_NONE) return GW_ERR_NOT_READY;
    queued = gateway_audio_cycles();
    if (action.kind == AUW_ACT_DONE) {
        gw_v3_audio_end_t end;
        if (s_audio_waiting_ack) {
            if ((uint32_t)(now - s_audio_sent_ms) < GW_AUDIO_END_ACK_TIMEOUT_MS) return GW_ERR_NOT_READY;
            if (s_audio_retry_count >= GATEWAY_AUDIO_MAX_RETRIES) {
                s_audio_window.paused = 1u;
                s_audio_paused_reported = 1u;
                s_audio_report_pending = 1u;
                console_write_line("AUDIO V3 END paused: ACK timeout; flash retained");
                return GW_ERR_NOT_READY;
            }
            ++s_audio_retry_count;
        } else {
            s_audio_retry_count = 0u;
            s_audio_pending_sequence = gateway_mqtt_next_sequence();
        }
        retry = s_audio_retry_count;
        end.capture_id = s_audio_capture_id; end.total_packets = s_audio_capture_total_chunks;
        end.total_samples = s_audio_capture_samples; end.pcm_bytes = s_audio_capture_samples * 2u;
        end.pcm_crc32 = s_audio_pcm_crc32;
        status = gw_v3_audio_end_encode(&end, payload, sizeof(payload));
        payload_length = GW_V3_AUDIO_END_SIZE;
        s_audio_end_pending = s_audio_waiting_ack = 1u;
        s_audio_sent_ms = now;
    } else {
        gw_v3_audio_chunk_t chunk;
        uint16_t i, count;
        is_data = 1u;
        retry = (action.kind == AUW_ACT_RESEND);
        if (!retry) s_audio_slot_sequence[slot] = gateway_mqtt_next_sequence();
        s_audio_slot_packet[slot] = packet;
        s_audio_slot_data_valid[slot] = 0u;
        s_audio_publishing_slot = slot;
        s_audio_pending_sequence = s_audio_slot_sequence[slot];
        offset = (uint32_t)packet * GATEWAY_AUDIO_CHUNK_SAMPLES;
        remain = s_audio_capture_samples - offset;
        count = (uint16_t)((remain > GATEWAY_AUDIO_CHUNK_SAMPLES) ? GATEWAY_AUDIO_CHUNK_SAMPLES : remain);
        for (i = 0u; i < count; ++i) {
            uint16_t raw = (uint16_t)s_audio_capture_pcm[offset + i];
            pcm_be[i * 2u] = (uint8_t)(raw >> 8u); pcm_be[i * 2u + 1u] = (uint8_t)raw;
        }
        chunk.capture_id = s_audio_capture_id; chunk.packet_seq = packet;
        chunk.total_packets = (uint16_t)s_audio_capture_total_chunks;
        chunk.sample_rate_hz = GW_INMP441_SAMPLE_RATE_HZ; chunk.sample_format = 1u;
        chunk.channels = 1u; chunk.sample_count = count; chunk.pcm_be = pcm_be;
        status = gw_v3_audio_chunk_encode(&chunk, payload, sizeof(payload), &payload_length);
        s_audio_slot_cycles[slot] = gateway_audio_cycles();
        s_audio_slot_tick[slot] = now;
    }
    if (status == GW_OK) status = gw_v3_frame_encode(
        (uint8_t)(GW_V3_FLAG_ACK_REQUIRED | (retry ? GW_V3_FLAG_RETRANSMIT : 0u)),
        GATEWAY_V3_DEVICE_ID, s_audio_pending_sequence,
        is_data ? GW_V3_CMD_AUDIO_CHUNK : GW_V3_CMD_AUDIO_END,
        payload, payload_length, frame, sizeof(frame), &frame_length);
    if (status != GW_OK) return status;
    if (is_data) {
        s_audio_slot_cycles[slot] = gateway_audio_cycles();
        s_audio_slot_tick[slot] = HAL_GetTick();
    }
    memset(&s_audio_at_trace, 0, sizeof(s_audio_at_trace));
    s_esp8266.audio_trace = &s_audio_at_trace;
    s_audio_tx_publish_in_progress = 1u;
    ++g_gateway_audio_tx_attempts;
    if (retry) ++g_gateway_audio_tx_retries;
    status = gw_esp8266_mqtt_publish_binary(&s_esp8266, s_v3_up_topic, frame,
                                           (uint32_t)frame_length, 0u, 0u, 5000u);
    s_audio_tx_publish_in_progress = 0u;
    s_esp8266.audio_trace = 0;
    if (is_data) {
        uint32_t elapsed = HAL_GetTick() - now;
        if (s_audio_at_trace.valid & 1u) gw_audio_stage_add(&s_audio_stages[0], queued, s_audio_at_trace.command, elapsed);
        if (s_audio_at_trace.valid & 2u) gw_audio_stage_add(&s_audio_stages[1], s_audio_at_trace.command, s_audio_at_trace.prompt, elapsed);
        if (s_audio_at_trace.valid & 4u) gw_audio_stage_add(&s_audio_stages[2], s_audio_at_trace.data_begin, s_audio_at_trace.data_end, elapsed);
        if (s_audio_at_trace.valid & 8u) gw_audio_stage_add(&s_audio_stages[3], s_audio_at_trace.data_end, s_audio_at_trace.response, elapsed);
        s_audio_slot_data_end[slot] = s_audio_at_trace.data_end;
        s_audio_slot_data_valid[slot] = (s_audio_at_trace.valid & 4u) != 0u;
    }
    {
        uint32_t ms = HAL_GetTick() - now;
        g_gateway_audio_tx_publish_ms += ms;
        if (ms > g_gateway_audio_tx_publish_max_ms) g_gateway_audio_tx_publish_max_ms = ms;
    }
    if (status != GW_OK) ++g_gateway_audio_tx_failures;
    return status;
}

/* 按当前采集会话进度发送振动数据或结束帧。 */
static gw_status_t gateway_vibration_publish_next_chunk(void)
{
    uint8_t payload[GW_V3_MAX_PAYLOAD];
    uint8_t frame[GW_V3_MAX_FRAME];
    uint8_t xyz_be[GW_V3_VIBRATION_MAX_SAMPLES * 6u];
    size_t frame_length = 0u;
    uint16_t payload_length = 0u;
    uint32_t offset_samples;
    uint32_t remain_samples;
    uint16_t chunk_samples;
    uint32_t now = HAL_GetTick();
    gw_status_t status;

    if (s_vibration_capture_active == 0u) {
        return GW_ERR_NOT_READY;
    }
    if (s_vibration_waiting_ack != 0u) {
        if ((uint32_t)(now - s_vibration_sent_ms) < GATEWAY_VIBRATION_ACK_TIMEOUT_MS) {
            return GW_ERR_NOT_READY;
        }
        if (s_vibration_retry_count >= GATEWAY_VIBRATION_MAX_RETRIES) {
            s_vibration_sent_ms = now;
            console_write_line("VIB V3 upload paused: ACK timeout");
            return GW_ERR_TIMEOUT;
        }
        s_vibration_retry_count++;
    }

    offset_samples = s_vibration_capture_next_chunk * GW_V3_VIBRATION_MAX_SAMPLES;
    if (offset_samples >= s_vibration_capture_samples) {
        gw_v3_vibration_end_t end;
        end.capture_id = s_vibration_capture_id;
        end.total_packets = s_vibration_capture_total_chunks;
        end.total_samples = s_vibration_capture_samples;
        end.data_bytes = s_vibration_capture_samples * 6u;
        end.data_crc32 = s_vibration_capture_crc32;
        status = gw_v3_vibration_end_encode(&end, payload, sizeof(payload));
        if (status == GW_OK) {
            if (s_vibration_waiting_ack == 0u) {
                s_vibration_pending_sequence = gateway_mqtt_next_sequence();
            }
            status = gw_v3_frame_encode(
                (uint8_t)(GW_V3_FLAG_ACK_REQUIRED |
                          ((s_vibration_retry_count != 0u) ? GW_V3_FLAG_RETRANSMIT : 0u)),
                GATEWAY_V3_DEVICE_ID, s_vibration_pending_sequence,
                GW_V3_CMD_VIBRATION_END, payload, GW_V3_VIBRATION_END_SIZE,
                frame, sizeof(frame), &frame_length);
        }
        s_vibration_end_pending = 1u;
    } else {
        gw_v3_vibration_chunk_t chunk;
        uint16_t index;
        remain_samples = s_vibration_capture_samples - offset_samples;
        chunk_samples = (uint16_t)((remain_samples > GW_V3_VIBRATION_MAX_SAMPLES) ?
                                   GW_V3_VIBRATION_MAX_SAMPLES : remain_samples);
        for (index = 0u; index < chunk_samples; ++index) {
            uint16_t x = (uint16_t)s_vibration_capture_xyz[(offset_samples + index) * 3u];
            uint16_t y = (uint16_t)s_vibration_capture_xyz[(offset_samples + index) * 3u + 1u];
            uint16_t z = (uint16_t)s_vibration_capture_xyz[(offset_samples + index) * 3u + 2u];
            xyz_be[index * 6u] = (uint8_t)(x >> 8u);
            xyz_be[index * 6u + 1u] = (uint8_t)x;
            xyz_be[index * 6u + 2u] = (uint8_t)(y >> 8u);
            xyz_be[index * 6u + 3u] = (uint8_t)y;
            xyz_be[index * 6u + 4u] = (uint8_t)(z >> 8u);
            xyz_be[index * 6u + 5u] = (uint8_t)z;
        }
        chunk.capture_id = s_vibration_capture_id;
        chunk.packet_seq = (uint16_t)s_vibration_capture_next_chunk;
        chunk.total_packets = (uint16_t)s_vibration_capture_total_chunks;
        chunk.sample_count = chunk_samples;
        chunk.flags = s_vibration_capture_flags;
        chunk.xyz_be = xyz_be;
        status = gw_v3_vibration_chunk_encode(&chunk, payload, sizeof(payload),
                                              &payload_length);
        if (status == GW_OK) {
            if (s_vibration_waiting_ack == 0u) {
                s_vibration_pending_sequence = gateway_mqtt_next_sequence();
            }
            status = gw_v3_frame_encode(
                (uint8_t)(GW_V3_FLAG_ACK_REQUIRED |
                          ((s_vibration_retry_count != 0u) ? GW_V3_FLAG_RETRANSMIT : 0u)),
                GATEWAY_V3_DEVICE_ID, s_vibration_pending_sequence,
                GW_V3_CMD_VIBRATION_CHUNK, payload, payload_length,
                frame, sizeof(frame), &frame_length);
        }
    }
    if (status != GW_OK) {
        return status;
    }
    status = gw_esp8266_mqtt_publish_binary(&s_esp8266, s_v3_up_topic,
                                             frame, (uint32_t)frame_length,
                                             1u, 0u, 5000u);
    if (status == GW_OK) {
        s_vibration_waiting_ack = 1u;
        s_vibration_sent_ms = now;
    }
    return status;
}

/* 在联网状态下发布最新遥测，使用现行协议配置。 */
static gw_status_t gateway_mqtt_publish_telemetry(const gw_dht11_sample_t *dht_sample,
                                                  uint8_t cpu_load,
                                                  const GwVibrationFeature *vib_feature,
                                                  const gw_inmp441_diag_t *audio_diag,
                                                  uint32_t uptime_ms)
{
    char topic[64];
    char payload[640];
    uint32_t seq;
    uint32_t audio_rms_pcm = 0u;
    int32_t audio_peak_pcm = 0;
    uint32_t audio_samples = 0u;
    int written;

    if ((dht_sample == 0) || (vib_feature == 0) || (audio_diag == 0)) {
        return GW_ERR_INVALID_ARG;
    }

    written = snprintf(topic, sizeof(topic), "gateway/%s/telemetry", GW_DEVICE_ID);
    if ((written <= 0) || ((size_t)written >= sizeof(topic))) {
        return GW_ERR_OVERFLOW;
    }

    seq = gateway_mqtt_next_sequence();
    g_gateway_mqtt_last_seq = seq;

    /* gateway/F407_1/telemetry 发送带单位的 JSON 字段，不传 C 结构体内存。
     * 水音 RMS 以 PCM16 幅值上传，由 PC 换算为 dBFS，保留原始值。
     */
    audio_rms_pcm = (uint32_t)audio_diag->rms_pcm;
    audio_peak_pcm = (int32_t)audio_diag->peak_pcm;
    audio_samples = audio_diag->sample_count;

    written = snprintf(payload,
                       sizeof(payload),
                       "{\"device_id\":\"%s\",\"seq\":%lu,\"uptime_ms\":%lu,\"temperature_c\":%u,\"humidity_pct\":%u,\"cpu_load_pct\":%u,\"noise_raw\":%ld,\"vibration_x_mg\":%ld,\"vibration_y_mg\":%ld,\"vibration_z_mg\":%ld,\"audio_rms_pcm\":%lu,\"audio_peak_pcm\":%ld,\"audio_samples\":%lu,\"audio_raw_nonzero\":%lu,\"audio_left_nonzero\":%lu,\"audio_right_nonzero\":%lu,\"audio_slot\":\"%c\",\"audio_decode_variant\":%lu,\"audio_i2s_error\":%lu,\"fw_version\":\"%s\",\"mock\":false}",
                       GW_DEVICE_ID,
                       (unsigned long)seq,
                       (unsigned long)uptime_ms,
                       (unsigned)dht_sample->temperature_c,
                       (unsigned)dht_sample->humidity_percent,
                       (unsigned)cpu_load,
                       (long)gateway_g_to_mg(vib_feature->rms_total_g),
                       (long)gateway_g_to_mg(vib_feature->rms_x_g),
                       (long)gateway_g_to_mg(vib_feature->rms_y_g),
                       (long)gateway_g_to_mg(vib_feature->rms_z_g),
                       (unsigned long)audio_rms_pcm,
                       (long)audio_peak_pcm,
                       (unsigned long)audio_samples,
                       (unsigned long)audio_diag->raw_nonzero_count,
                       (unsigned long)audio_diag->left_nonzero_count,
                       (unsigned long)audio_diag->right_nonzero_count,
                       (audio_diag->active_slot == 0u) ? 'L' : 'R',
                       (unsigned long)audio_diag->decode_variant,
                       (unsigned long)audio_diag->i2s_error_code,
                       GW_FIRMWARE_VERSION);
    if ((written <= 0) || ((size_t)written >= sizeof(payload))) {
        return GW_ERR_OVERFLOW;
    }

    return gw_esp8266_mqtt_publish(&s_esp8266, topic, payload, 1u, 0u, 5000u);
}

/* 把采集批次并入振动统计，保留各轴样本顺序。 */
static void gateway_vibration_append_samples(const gw_adxl345_raw_sample_t *samples, uint16_t count)
{
    if ((samples == 0) || (count == 0u)) {
        return;
    }

    for (uint16_t i = 0u; i < count; ++i) {
        if (s_vib_window_count < GATEWAY_VIB_WINDOW_MAX_SAMPLES) {
            s_vib_window[s_vib_window_count] = samples[i];
            s_vib_window_count++;
        } else {
            s_vib_window_overflow = 1u;
        }
    }
}

/* 由近期 XYZ 样本计算应用遥测使用的振动特征。 */
static void gateway_vibration_compute_feature(uint32_t timestamp_ms)
{
    float mean_x = 0.0f;
    float mean_y = 0.0f;
    float mean_z = 0.0f;
    float sum_sq_x = 0.0f;
    float sum_sq_y = 0.0f;
    float sum_sq_z = 0.0f;
    float peak_total_sq = 0.0f;
    float lsb_to_g = gw_adxl345_get_lsb_to_g(&s_adxl345);
    uint16_t count = s_vib_window_count;

    s_latest_vibration_feature.timestamp_ms = timestamp_ms;
    s_latest_vibration_feature.odr_hz = s_adxl345.odr_hz;
    s_latest_vibration_feature.sample_count = count;
    s_latest_vibration_feature.fifo_overrun_count = gw_adxl345_get_fifo_overrun_count(&s_adxl345);
    s_latest_vibration_feature.valid = 0u;

    if ((count == 0u) || (lsb_to_g <= 0.0f) || (s_vib_window_overflow != 0u)) {
        s_latest_vibration_feature.rms_x_g = 0.0f;
        s_latest_vibration_feature.rms_y_g = 0.0f;
        s_latest_vibration_feature.rms_z_g = 0.0f;
        s_latest_vibration_feature.rms_total_g = 0.0f;
        s_latest_vibration_feature.peak_total_g = 0.0f;
        s_vib_window_count = 0u;
        s_vib_window_overflow = 0u;
        return;
    }

    for (uint16_t i = 0u; i < count; ++i) {
        mean_x += (float)s_vib_window[i].x;
        mean_y += (float)s_vib_window[i].y;
        mean_z += (float)s_vib_window[i].z;
    }
    mean_x /= (float)count;
    mean_y /= (float)count;
    mean_z /= (float)count;

    /*
     * 窗口均值扣除直流与重力分量，会衰减极低频振动。
     * 限制: 该 RMS/峰值仅用于趋势监测，不提供频谱或低频精度指标。
     */
    for (uint16_t i = 0u; i < count; ++i) {
        float dx = ((float)s_vib_window[i].x - mean_x) * lsb_to_g;
        float dy = ((float)s_vib_window[i].y - mean_y) * lsb_to_g;
        float dz = ((float)s_vib_window[i].z - mean_z) * lsb_to_g;
        float total_sq = (dx * dx) + (dy * dy) + (dz * dz);

        sum_sq_x += dx * dx;
        sum_sq_y += dy * dy;
        sum_sq_z += dz * dz;
        if (total_sq > peak_total_sq) {
            peak_total_sq = total_sq;
        }
    }

    s_latest_vibration_feature.rms_x_g = sqrtf(sum_sq_x / (float)count);
    s_latest_vibration_feature.rms_y_g = sqrtf(sum_sq_y / (float)count);
    s_latest_vibration_feature.rms_z_g = sqrtf(sum_sq_z / (float)count);
    s_latest_vibration_feature.rms_total_g = sqrtf((s_latest_vibration_feature.rms_x_g * s_latest_vibration_feature.rms_x_g) +
                                                   (s_latest_vibration_feature.rms_y_g * s_latest_vibration_feature.rms_y_g) +
                                                   (s_latest_vibration_feature.rms_z_g * s_latest_vibration_feature.rms_z_g));
    s_latest_vibration_feature.peak_total_g = sqrtf(peak_total_sq);
    s_latest_vibration_feature.valid = 1u;

    s_vib_window_count = 0u;
    s_vib_window_overflow = 0u;
}

/* 轮询 ADXL345 FIFO，检测停滞并管理总线恢复。 */
static gw_status_t gateway_adxl_service(void)
{
    gw_adxl345_raw_sample_t fifo_samples[GW_ADXL345_FIFO_DEPTH];
    uint16_t count=0u;
    gw_status_t status;
#if GW_VIBRATION_FEATURE_ENABLE
    uint32_t previous_overrun=g_gateway_adxl_overrun_count;
    gw_vibration_batch_t vibration_batch;
#endif
    status=gw_adxl345_read_fifo(&s_adxl345,fifo_samples,GW_ADXL345_FIFO_DEPTH,&count);
    g_gateway_adxl_status=status;
    g_gateway_adxl_overrun_count=gw_adxl345_get_fifo_overrun_count(&s_adxl345);
    g_gateway_adxl_devid=gw_adxl345_get_last_devid(&s_adxl345);
    g_gateway_adxl_fifo_entries=gw_adxl345_get_last_fifo_entries(&s_adxl345);
#if GW_VIBRATION_FEATURE_ENABLE
    if(status!=GW_OK || previous_overrun!=g_gateway_adxl_overrun_count ||
       s_signal_vibration_recovery!=g_gateway_adxl_recovery_count) s_signal_vibration_fault_epoch++;
    s_signal_vibration_recovery=g_gateway_adxl_recovery_count;
#endif
    if(status==GW_OK && count>0u) {
        g_gateway_adxl_sample_count+=count;
        gateway_vibration_capture_append(fifo_samples,count);
#if GW_VIBRATION_FEATURE_ENABLE
        if (gw_vibration_batch_begin(&s_signal_vibration_clock, s_adxl345.fifo_status_ms,
                                     count, GW_ADXL345_DEFAULT_ODR_HZ,
                                     s_signal_vibration_fault_epoch, &vibration_batch)) {
            s_signal_vibration_fault_epoch++;
            s_signal_vibration_clock.epoch = s_signal_vibration_fault_epoch;
        }
#endif
        for(uint16_t i=0u;i<count;i++) {
#if GW_VIBRATION_FEATURE_ENABLE
            gateway_adxl_message_t message;
            message.sample=fifo_samples[i];
            message.timestamp_ms=gw_vibration_batch_timestamp(&vibration_batch,i);
            message.fault_epoch=s_signal_vibration_fault_epoch;
            message.lsb_to_g=gw_adxl345_get_lsb_to_g(&s_adxl345);
            if(xQueueSend(s_adxl_queue,&message,0u)!=pdPASS) {
                g_gateway_sensor_queue_drop_count++;s_signal_vibration_fault_epoch++;
            }
#else
            if(xQueueSend(s_adxl_queue,&fifo_samples[i],0u)!=pdPASS)g_gateway_sensor_queue_drop_count++;
#endif
        }
    }
    return status;
}

/* 刷新音频采样与 DMA 诊断快照。 */
static void gateway_audio_diag_update(const gw_inmp441_diag_t *audio_diag)
{
    if (audio_diag == NULL) {
        return;
    }

    g_gateway_inmp441_samples = audio_diag->sample_count;
    g_gateway_inmp441_half_irq = audio_diag->half_irq_count;
    g_gateway_inmp441_full_irq = audio_diag->full_irq_count;
    g_gateway_inmp441_error_irq = audio_diag->error_irq_count;
    g_gateway_inmp441_peak_pcm = audio_diag->peak_pcm;
    g_gateway_inmp441_rms_pcm = (uint32_t)audio_diag->rms_pcm;
    g_gateway_inmp441_active_slot = audio_diag->active_slot;
    g_gateway_inmp441_decode_variant = audio_diag->decode_variant;
    g_gateway_inmp441_raw_nonzero = audio_diag->raw_nonzero_count;
    g_gateway_inmp441_raw_hi = audio_diag->last_raw_hi;
    g_gateway_inmp441_raw_lo = audio_diag->last_raw_lo;
    g_gateway_inmp441_left_nonzero = audio_diag->left_nonzero_count;
    g_gateway_inmp441_right_nonzero = audio_diag->right_nonzero_count;
    g_gateway_inmp441_i2s_error = audio_diag->i2s_error_code;
    g_gateway_inmp441_effective_rate = audio_diag->effective_sample_rate_hz;
    g_gateway_inmp441_event_drop = audio_diag->event_drop_count;
    g_gateway_inmp441_overwritten = audio_diag->overwritten_block_count;
    g_gateway_inmp441_max_wakeup_cycles = audio_diag->max_wakeup_cycles;
    g_gateway_inmp441_max_process_cycles = audio_diag->max_process_cycles;
    g_gateway_inmp441_recovery_count = audio_diag->recovery_count;
    g_gateway_inmp441_restart_fail = audio_diag->restart_fail_count;
}

/* 将解码的 PCM 写入历史环，并按块池所有权规则交接处理数据。 */
/* PCM 分流与块所有权
 * 历史环保留原始样本，EventRecorder 按绝对样本序号读取录音区间。
 * xQueueSend 接收 &block，从变量 block 复制指针，PCM 留在块池。
 * 移交所有权后，入队失败由发送方归还，入队成功由 ProcessTask 归还。
 */
static void gateway_audio_pcm_sink(const int16_t *pcm,
                                   uint16_t sample_count,
                                   uint32_t block_sequence,
                                   uint32_t timestamp_ms,
                                   void *context)
{
    audio_block_t *block;
    audio_block_pool_stats_t pool_stats;
    audio_ring_stats_t ring_stats;

    (void)context;
    if (s_audio_history_ready != 0u) {
        if (audio_ring_append(&s_audio_history_ring, pcm, sample_count) != GW_OK) {
            g_gateway_audio_ring_write_failures++;
        } else {
            audio_ring_get_stats(&s_audio_history_ring, &ring_stats);
            g_gateway_audio_ring_write_samples = (uint32_t)ring_stats.write_sample_seq;
            g_gateway_audio_ring_overwrite_samples = (uint32_t)ring_stats.overwrite_samples;
        }
    }

    /* 传感器上电诊断期间历史环仍由 AudioTask 写入。 */
    if (s_audio_dsp_enabled == 0u) {
        return;
    }

    block = audio_block_pool_try_alloc();
    if (block == NULL) {
        audio_block_pool_get_stats(&pool_stats);
        g_gateway_audio_pool_alloc_failures = pool_stats.alloc_failures;
        return;
    }
    audio_block_pool_get_stats(&pool_stats);
    g_gateway_audio_pool_peak_used = pool_stats.peak_used;
    if (sample_count > AUDIO_BLOCK_SAMPLES) {
        (void)audio_block_pool_release(block, AUDIO_BLOCK_OWNER_CAPTURE);
        g_gateway_audio_dsp_queue_drops++;
        return;
    }

    memcpy(block->pcm, pcm, (size_t)sample_count * sizeof(int16_t));
    block->valid_samples = sample_count;
    block->sequence = block_sequence;
    block->timestamp_ms = timestamp_ms;
    if ((audio_block_pool_set_owner(block,
                                    AUDIO_BLOCK_OWNER_CAPTURE,
                                    AUDIO_BLOCK_OWNER_DSP) != GW_OK) ||
        (xQueueSend(s_audio_block_queue, &block, 0u) != pdPASS)) {
        if (block->owner == AUDIO_BLOCK_OWNER_DSP) {
            (void)audio_block_pool_release(block, AUDIO_BLOCK_OWNER_DSP);
        }
        g_gateway_audio_dsp_queue_drops++;
    }
}

/* 格式化当前传感器及链路状态，供现场串口诊断。 */
static void gateway_log_telemetry(const gateway_telemetry_snapshot_t *snapshot,
                                  gw_status_t esp_status,
                                  const char *mqtt_text)
{
    char line[GATEWAY_LOG_LINE_BYTES];

    if (snapshot == NULL) {
        return;
    }

    if (snapshot->dht_status == GW_OK) {
        (void)snprintf(line,
                       sizeof(line),
                       "CPU=%u%% TEMP=%uC HUM=%u%% VIB=%.3fg VIBX=%.3fg VIBY=%.3fg VIBZ=%.3fg VIB_VALID=%u ADXL=%d DEVID=0x%02lX FIFO=%lu OVR=%lu ADXL_REC=%lu/%lu I2CERR=0x%lX BUS=%lu/%lu AUD_RMS=%lu AUD_PEAK=%ld AUD_SAMPLES=%lu AUD_IRQ=%lu/%lu AUD_RATE=%lu AUD_DROP=%lu AUD_STALE=%lu AUD_LAT=%lu AUD_PROC=%lu AUD_REC=%lu/%lu P2CAP=%lu/%lu/%lu AUD_ERR=%lu AUD_I2SERR=%lu AUD_SLOT=%c AUD_DEC=%lu AUD_RAWNZ=%lu AUD_LNZ=%lu AUD_RNZ=%lu AUD_RAW=%04lX/%04lX AUD_SDGPIO=%lu/%lu/%lu WIFI=%s MQTT=%s",
                       (unsigned)snapshot->cpu_load,
                       (unsigned)snapshot->dht.temperature_c,
                       (unsigned)snapshot->dht.humidity_percent,
                       (double)snapshot->vibration.rms_total_g,
                       (double)snapshot->vibration.rms_x_g,
                       (double)snapshot->vibration.rms_y_g,
                       (double)snapshot->vibration.rms_z_g,
                       (unsigned)snapshot->vibration.valid,
                       (int)g_gateway_adxl_status,
                       (unsigned long)g_gateway_adxl_devid,
                       (unsigned long)g_gateway_adxl_fifo_entries,
                       (unsigned long)g_gateway_adxl_overrun_count,
                       (unsigned long)g_gateway_adxl_recovery_count,
                       (unsigned long)g_gateway_adxl_recovery_fail_count,
                       (unsigned long)g_gateway_adxl_last_i2c_error,
                       (unsigned long)g_gateway_adxl_scl_level,
                       (unsigned long)g_gateway_adxl_sda_level,
                       (unsigned long)snapshot->audio.rms_pcm,
                       (long)snapshot->audio.peak_pcm,
                       (unsigned long)snapshot->audio.sample_count,
                       (unsigned long)snapshot->audio.half_irq_count,
                       (unsigned long)snapshot->audio.full_irq_count,
                       (unsigned long)snapshot->audio.effective_sample_rate_hz,
                       (unsigned long)snapshot->audio.event_drop_count,
                       (unsigned long)snapshot->audio.overwritten_block_count,
                       (unsigned long)snapshot->audio.max_wakeup_cycles,
                       (unsigned long)snapshot->audio.max_process_cycles,
                       (unsigned long)snapshot->audio.recovery_count,
                       (unsigned long)snapshot->audio.restart_fail_count,
                       (unsigned long)g_gateway_inmp441_p2_capture_complete,
                       (unsigned long)g_gateway_inmp441_p2_capture_valid,
                       (unsigned long)g_gateway_inmp441_p2_capture_samples,
                       (unsigned long)snapshot->audio.error_irq_count,
                       (unsigned long)snapshot->audio.i2s_error_code,
                       (snapshot->audio.active_slot == 0u) ? 'L' : 'R',
                       (unsigned long)snapshot->audio.decode_variant,
                       (unsigned long)snapshot->audio.raw_nonzero_count,
                       (unsigned long)snapshot->audio.left_nonzero_count,
                       (unsigned long)snapshot->audio.right_nonzero_count,
                       (unsigned long)snapshot->audio.last_raw_hi,
                       (unsigned long)snapshot->audio.last_raw_lo,
                       (unsigned long)g_gateway_inmp441_sd_gpio_np,
                       (unsigned long)g_gateway_inmp441_sd_gpio_pu,
                       (unsigned long)g_gateway_inmp441_sd_gpio_pd,
                       (esp_status == GW_OK) ? "OK" : "ERR",
                       mqtt_text);
    } else {
        (void)snprintf(line,
                       sizeof(line),
                       "CPU=%u%% DHT_ERR=%d VIB=%.3fg VIB_VALID=%u ADXL=%d ADXL_REC=%lu/%lu I2CERR=0x%lX BUS=%lu/%lu AUD_RMS=%lu AUD_SAMPLES=%lu WIFI=%s MQTT=%s",
                       (unsigned)snapshot->cpu_load,
                       (int)snapshot->dht_status,
                       (double)snapshot->vibration.rms_total_g,
                       (unsigned)snapshot->vibration.valid,
                       (int)g_gateway_adxl_status,
                       (unsigned long)g_gateway_adxl_recovery_count,
                       (unsigned long)g_gateway_adxl_recovery_fail_count,
                       (unsigned long)g_gateway_adxl_last_i2c_error,
                       (unsigned long)g_gateway_adxl_scl_level,
                       (unsigned long)g_gateway_adxl_sda_level,
                       (unsigned long)snapshot->audio.rms_pcm,
                       (unsigned long)snapshot->audio.sample_count,
                       (esp_status == GW_OK) ? "OK" : "ERR",
                       mqtt_text);
    }
    console_write_line(line);
}

/* 由 I²S DMA 通知驱动，处理音频半区并更新采集心跳。 */
/* I²S 音频采集任务
 * DMA 填满半区后由中断记录事件并发出任务通知。
 * AudioTask 在任务上下文解码 PCM，DMA 同时可继续填充另一半区。
 */
static void gateway_audio_task(void *argument)
{
    gw_inmp441_diag_t diag = {0};
    gw_inmp441_capture_status_t capture_status = {0};
    volatile uint16_t *p2_capture_region = NULL;
    volatile uint8_t *history_region = NULL;
    gw_status_t status;
    gw_status_t history_status = GW_ERR_NOT_READY;
    EventBits_t sram_bits;
    uint32_t last_diag_ms = 0u;
    uint8_t p2_capture_pending = 0u;

    (void)argument;
    gateway_wait_for_start();
    gw_gateway_emergency_write("TASK Audio enter\r\n");
    gateway_heartbeat(GATEWAY_HB_AUDIO);

    /*
     * SRAM 上电自检会抽查地址 0 和各地址线，必须在 AudioTask 开始写历史环前完成。
     * AudioTask 等待自检结果期间仍刷新心跳，避免任务失活误报。
     */
    while ((xEventGroupGetBits(s_system_events) &
            (GATEWAY_EVT_SRAM_VALIDATED | GATEWAY_EVT_SRAM_FAILED)) == 0u) {
        gateway_heartbeat(GATEWAY_HB_AUDIO);
        vTaskDelay(pdMS_TO_TICKS(10u));
    }

    status = gw_inmp441_init(&s_inmp441, s_audio_i2s);
    sram_bits = xEventGroupGetBits(s_system_events);
    if ((sram_bits & GATEWAY_EVT_SRAM_VALIDATED) != 0u) {
        history_status = bsp_ext_sram_map8(0u,
                                           AUDIO_RING_HISTORY_BYTES,
                                           &history_region);
        if (history_status == GW_OK) {
            history_status = audio_ring_init(&s_audio_history_ring,
                                             history_region,
                                             AUDIO_RING_HISTORY_SAMPLES);
        }
        if (history_status == GW_OK) {
            s_audio_history_ready = 1u;
        }
    } else {
        console_write_line("AUDIO history disabled: external SRAM self-test failed");
    }
    if (status == GW_OK) {
        status = gw_inmp441_set_pcm_sink(&s_inmp441,
                                         gateway_audio_pcm_sink,
                                         NULL);
    }
    if (status == GW_OK) {
        status = gw_inmp441_bind_task(&s_inmp441, xTaskGetCurrentTaskHandle());
    }
    if (status == GW_OK) {
        status = gw_inmp441_start(&s_inmp441);
    }
    g_gateway_inmp441_status = status;
    gw_gateway_emergency_write((status == GW_OK) ? "TASK Audio DMA ready\r\n"
                                                  : "TASK Audio DMA error\r\n");
    if (status == GW_OK) {
        (void)xEventGroupSetBits(s_system_events, GATEWAY_EVT_AUDIO_RUNNING);
    } else {
        (void)xEventGroupClearBits(s_system_events, GATEWAY_EVT_AUDIO_RUNNING);
    }
    gw_inmp441_get_diag(&s_inmp441, &diag);
    console_write_inmp441_status("INMP441 start", status, &diag);

    /*
     * 上电采集连续 1 秒 PCM16 到外部 SRAM 快照区。
     * AudioTask 只记录完成数量和连续性，不遍历 32 KiB
     * 波形；Web/MQTT 导出仍由低优先级 NetworkTask 分片执行。
     */
    if ((GATEWAY_AUDIO_P2_CAPTURE_TEST_ON_BOOT != 0u) && (status == GW_OK) &&
        (bsp_ext_sram_map16(BSP_EXT_SRAM_AUDIO_SNAPSHOT_OFFSET,
                            GATEWAY_AUDIO_CAPTURE_SAMPLES,
                            &p2_capture_region) == GW_OK) &&
        (gw_inmp441_capture_begin(&s_inmp441,
                                  (volatile int16_t *)p2_capture_region,
                                  GATEWAY_AUDIO_CAPTURE_SAMPLES) == GW_OK)) {
        p2_capture_pending = 1u;
        console_write_line("AUDIO P2 1s capture started");
    }

    for (;;) {
        uint32_t now;

        /* DMA 回调直接唤醒本任务；20 ms 超时只用于故障状态下维持健康诊断。 */
        /* DMA 事件唤醒
         * 任务通知负责唤醒，半区编号和序号由驱动的事件队列保存。
         * pdTRUE 清零已取的通知计数，超时 20 ms 后也会继续执行任务循环。
         */
        (void)ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(20u));
        now = HAL_GetTick();
        if ((s_runtime_audio_enabled == 0u) &&
            ((xEventGroupGetBits(s_system_events) & GATEWAY_EVT_AUDIO_RUNNING) != 0u)) {
            status = gw_inmp441_stop(&s_inmp441);
            g_gateway_inmp441_status = status;
            (void)xEventGroupClearBits(s_system_events, GATEWAY_EVT_AUDIO_RUNNING);
            console_write_line((status == GW_OK) ? "INMP441 stopped by V3" :
                                                    "INMP441 stop ERR");
        } else if ((s_runtime_audio_enabled != 0u) &&
                   ((xEventGroupGetBits(s_system_events) & GATEWAY_EVT_AUDIO_RUNNING) == 0u)) {
            status = gw_inmp441_start(&s_inmp441);
            g_gateway_inmp441_status = status;
            if (status == GW_OK) {
                (void)xEventGroupSetBits(s_system_events, GATEWAY_EVT_AUDIO_RUNNING);
                console_write_line("INMP441 restarted by V3");
            }
        }
        if ((status == GW_OK) && (s_runtime_audio_enabled != 0u)) {
            gw_inmp441_service(&s_inmp441, now);
        }
        if (p2_capture_pending != 0u) {
            gw_inmp441_capture_get_status(&s_inmp441, &capture_status);
            if (capture_status.active == 0u) {
                g_gateway_inmp441_p2_capture_complete = capture_status.complete;
                g_gateway_inmp441_p2_capture_valid = capture_status.valid;
                g_gateway_inmp441_p2_capture_samples = capture_status.captured_samples;
                p2_capture_pending = 0u;
            }
        }
        if ((uint32_t)(now - last_diag_ms) >= 1000u) {
            gw_inmp441_get_diag(&s_inmp441, &diag);
            gateway_audio_diag_update(&diag);
            last_diag_ms = now;
        }
        gateway_heartbeat(GATEWAY_HB_AUDIO);
    }
}

/* 复位 I²C1 并尝试释放 SDA，最后恢复引脚和外设配置。 */
static gw_status_t gateway_i2c1_bus_recover(I2C_HandleTypeDef *i2c)
{
    GPIO_InitTypeDef gpio = {0};
    uint8_t lines_released;
    uint8_t pulse;

    if ((i2c == NULL) || (i2c->Instance != I2C1)) {
        return GW_ERR_INVALID_ARG;
    }

    g_gateway_adxl_last_i2c_error = HAL_I2C_GetError(i2c);
    (void)HAL_I2C_DeInit(i2c);
    __HAL_RCC_I2C1_FORCE_RESET();
    gateway_busy_delay_ms(1u);
    __HAL_RCC_I2C1_RELEASE_RESET();

    __HAL_RCC_GPIOB_CLK_ENABLE();
    gpio.Pin = GPIO_PIN_8 | GPIO_PIN_9;
    gpio.Mode = GPIO_MODE_OUTPUT_OD;
    gpio.Pull = GPIO_PULLUP;
    gpio.Speed = GPIO_SPEED_FREQ_HIGH;
    HAL_GPIO_Init(GPIOB, &gpio);

    HAL_GPIO_WritePin(GPIOB, GPIO_PIN_8 | GPIO_PIN_9, GPIO_PIN_SET);
    HAL_Delay(1u);
    /* SDA 被从设备拉低时逐个补 SCL 脉冲，线路释放后停止。 */
    for (pulse = 0u;
         (pulse < 18u) && (HAL_GPIO_ReadPin(GPIOB, GPIO_PIN_9) == GPIO_PIN_RESET);
         ++pulse) {
        HAL_GPIO_WritePin(GPIOB, GPIO_PIN_8, GPIO_PIN_RESET);
        HAL_Delay(1u);
        HAL_GPIO_WritePin(GPIOB, GPIO_PIN_8, GPIO_PIN_SET);
        HAL_Delay(1u);
    }

    /* Generate an explicit STOP (SDA low -> SCL high -> SDA high). */
    HAL_GPIO_WritePin(GPIOB, GPIO_PIN_9, GPIO_PIN_RESET);
    HAL_Delay(1u);
    HAL_GPIO_WritePin(GPIOB, GPIO_PIN_8, GPIO_PIN_SET);
    HAL_Delay(1u);
    HAL_GPIO_WritePin(GPIOB, GPIO_PIN_9, GPIO_PIN_SET);
    HAL_Delay(1u);

    g_gateway_adxl_scl_level = (uint32_t)HAL_GPIO_ReadPin(GPIOB, GPIO_PIN_8);
    g_gateway_adxl_sda_level = (uint32_t)HAL_GPIO_ReadPin(GPIOB, GPIO_PIN_9);
    lines_released = (uint8_t)((g_gateway_adxl_scl_level != 0u) &&
                               (g_gateway_adxl_sda_level != 0u));

    /* HAL_I2C_Init invokes the MSP hook and restores PB8/PB9 to I2C AF mode. */
    if (HAL_I2C_Init(i2c) != HAL_OK) {
        g_gateway_adxl_last_i2c_error = HAL_I2C_GetError(i2c);
        return GW_ERR_IO;
    }
    return (lines_released != 0u) ? GW_OK : GW_ERR_NOT_READY;
}

/* 按固定周期服务传感器，转交快照和振动采样批次。 */
/* 传感器采集任务
 * ADXL345 自行按 ODR 采样，SensorTask 周期性批读 FIFO。
 * DHT11 按独立周期采集，两个数据源经各自队列交给 ProcessTask。
 */
static void gateway_sensor_task(void *argument)
{
    gw_adxl345_diag_t adxl_diag = {0};
    gateway_dht_message_t dht_message = {{0}, GW_ERR_NOT_READY};
    gw_status_t dht_init_status;
    gw_status_t adxl_status;
    TickType_t last_wake;
    uint32_t last_dht_ms;
    uint32_t last_adxl_recovery_ms = 0u;
    uint32_t last_adxl_progress_ms;
    uint32_t last_adxl_sample_count = 0u;
    uint8_t adxl_failure_count = 0u;
    uint8_t startup_attempt;

    (void)argument;
    gateway_wait_for_start();
    gw_gateway_emergency_write("TASK Sensor enter\r\n");
    gateway_heartbeat(GATEWAY_HB_SENSOR);

    dht_init_status = gw_dht11_init(&s_dht11, DHT11_DQ_GPIO_Port, DHT11_DQ_Pin);
    if (dht_init_status == GW_OK) {
        dht_init_status = gw_dht11_set_timing_hooks(&s_dht11,
                                                    gateway_dht11_timing_enter,
                                                    gateway_dht11_timing_exit,
                                                    NULL);
    }
    console_write_line((dht_init_status == GW_OK) ? "DHT init OK" : "DHT init ERR");

    /*
     * ADXL345 can power up a little later than the MCU, and a reset in the middle
     * of an I2C byte may leave SDA asserted.  Check readiness before the 100-read
     * diagnostic; otherwise every diagnostic read waits for the HAL timeout and a
     * healthy module can be declared absent for the rest of the boot.
     */
    HAL_Delay(20u);
    for (startup_attempt = 0u; startup_attempt < GATEWAY_ADXL_STARTUP_RETRIES; ++startup_attempt) {
        if (HAL_I2C_IsDeviceReady(s_board_i2c,
                                  (uint16_t)(GW_ADXL345_I2C_ADDR_LOW << 1),
                                  2u,
                                  20u) == HAL_OK) {
            break;
        }
        (void)gateway_i2c1_bus_recover(s_board_i2c);
        HAL_Delay(20u);
    }
    console_write_line("ADXL345 I2C DIAG START addr=0x53");
    if (HAL_I2C_IsDeviceReady(s_board_i2c,
                              (uint16_t)(GW_ADXL345_I2C_ADDR_LOW << 1),
                              2u,
                              20u) == HAL_OK) {
        adxl_status = gw_adxl345_diag_run(&s_adxl345,
                                          s_board_i2c,
                                          GW_ADXL345_I2C_ADDR_LOW,
                                          &adxl_diag);
    } else {
        adxl_diag.i2c_addr_7bit = GW_ADXL345_I2C_ADDR_LOW;
        adxl_diag.last_status = GW_ERR_NOT_READY;
        adxl_status = GW_ERR_NOT_READY;
    }
    g_gateway_adxl_diag_status = adxl_status;
    g_gateway_adxl_diag_id_ok = adxl_diag.id_ok_count;
    g_gateway_adxl_diag_id_fail = adxl_diag.id_fail_count;
    g_gateway_adxl_diag_x = adxl_diag.raw_x;
    g_gateway_adxl_diag_y = adxl_diag.raw_y;
    g_gateway_adxl_diag_z = adxl_diag.raw_z;
    g_gateway_adxl_devid = adxl_diag.last_id;
    console_write_adxl_diag(&adxl_diag, adxl_status);

    adxl_status = GW_ERR_NOT_READY;
    for (startup_attempt = 0u; startup_attempt < GATEWAY_ADXL_STARTUP_RETRIES; ++startup_attempt) {
        adxl_status = gw_adxl345_init(&s_adxl345,
                                      s_board_i2c,
                                      GW_ADXL345_I2C_ADDR_LOW,
                                      GW_ADXL345_DEFAULT_ODR_HZ);
        if (adxl_status == GW_OK) {
            break;
        }
        (void)gateway_i2c1_bus_recover(s_board_i2c);
        HAL_Delay(20u);
    }
    g_gateway_adxl_status = adxl_status;
    console_write_line((adxl_status == GW_OK) ? "ADXL345 I2C OK" : "ADXL345 I2C ERR");
    console_write_adxl_status("ADXL345 init", adxl_status);
    if ((dht_init_status == GW_OK) || (adxl_status == GW_OK)) {
        (void)xEventGroupSetBits(s_system_events, GATEWAY_EVT_SENSOR_READY);
        s_audio_dsp_enabled = 1u;
    } else {
        (void)xEventGroupClearBits(s_system_events, GATEWAY_EVT_SENSOR_READY);
        s_audio_dsp_enabled = (GW_AUDIO_FFT_ENABLE != 0u) ? 1u : 0u;
    }

    last_wake = xTaskGetTickCount();
    last_dht_ms = HAL_GetTick() - GATEWAY_DHT_SAMPLE_PERIOD_MS;
    last_adxl_progress_ms = HAL_GetTick();
    last_adxl_sample_count = g_gateway_adxl_sample_count;
    for (;;) {
        uint32_t now = HAL_GetTick();

        if ((s_runtime_sensor_enabled != 0u) && (s_adxl345.initialized != 0u)) {
            adxl_status = gateway_adxl_service();
            if (adxl_status == GW_OK) {
                if (g_gateway_adxl_sample_count != last_adxl_sample_count) {
                    last_adxl_sample_count = g_gateway_adxl_sample_count;
                    last_adxl_progress_ms = now;
                    adxl_failure_count = 0u;
                } else if ((uint32_t)(now - last_adxl_progress_ms) >=
                           GATEWAY_ADXL_STALE_TIMEOUT_MS) {
                    /* I2C ACK without FIFO progress is still a dead sensor path. */
                    adxl_status = GW_ERR_NOT_READY;
                    g_gateway_adxl_status = adxl_status;
                    adxl_failure_count = GATEWAY_ADXL_RECOVERY_FAILURES;
                    s_latest_vibration_feature.valid = 0u;
                }
            } else if (adxl_failure_count < UINT8_MAX) {
                adxl_failure_count++;
            }
        } else if (adxl_failure_count < UINT8_MAX) {
            /* Also recover a bus that was already stuck during cold-start probing. */
            adxl_failure_count++;
        }
        if ((s_runtime_sensor_enabled != 0u) &&
            (adxl_failure_count >= GATEWAY_ADXL_RECOVERY_FAILURES) &&
            ((uint32_t)(now - last_adxl_recovery_ms) >= GATEWAY_ADXL_RECOVERY_BACKOFF_MS)) {
            /*
             * A HAL I2C timeout/error can leave the peripheral state machine busy.
             * SensorTask is the only I2C1 owner after startup, so it can safely reset
             * the peripheral and reapply the ADXL345 configuration in place.  An
             * active raw capture keeps its SRAM buffer and resumes on the next batch.
             */
            last_adxl_recovery_ms = now;
            if (gateway_i2c1_bus_recover(s_board_i2c) == GW_OK) {
                adxl_status = gw_adxl345_init(&s_adxl345,
                                              s_board_i2c,
                                              GW_ADXL345_I2C_ADDR_LOW,
                                              GW_ADXL345_DEFAULT_ODR_HZ);
            } else {
                adxl_status = GW_ERR_IO;
            }
            g_gateway_adxl_status = adxl_status;
            if (adxl_status == GW_OK) {
                adxl_failure_count = 0u;
                last_adxl_progress_ms = now;
                last_adxl_sample_count = g_gateway_adxl_sample_count;
                g_gateway_adxl_recovery_count++;
                console_write_line("ADXL345 recover OK");
            } else {
                g_gateway_adxl_recovery_fail_count++;
                s_latest_vibration_feature.valid = 0u;
                console_write_line("ADXL345 recover ERR");
            }
        }
        if ((s_runtime_sensor_enabled != 0u) &&
            ((uint32_t)(now - last_dht_ms) >= GATEWAY_DHT_SAMPLE_PERIOD_MS)) {
            if (dht_init_status == GW_OK) {
                dht_message.status = gw_dht11_read(&s_dht11, &dht_message.sample, now);
            } else {
                dht_message.status = dht_init_status;
            }
            (void)xQueueOverwrite(s_dht_queue, &dht_message);
            last_dht_ms = now;
        }
        gateway_heartbeat(GATEWAY_HB_SENSOR);
        /* 周期采集
         * 下次唤醒以计划时刻为基准。采集和处理耗时计入当前周期，避免累积到下一轮。
         */
        vTaskDelayUntil(&last_wake, pdMS_TO_TICKS(GATEWAY_ADXL_SERVICE_PERIOD_MS));
    }
}

#if GW_AUDIO_FFT_ENABLE
/* ProcessTask 独占计数；分摊串口输出，每 10 s 只输出一个阶段。 */
static void gateway_signal_log_dsp(uint32_t now)
{
    static const char * const names[] = {"normalize", "rms", "hann", "fft", "bands", "process"};
    static uint32_t last_ms;
    static unsigned stage;
    char line[112];
    const gw_signal_metric_t *metric;
    if ((uint32_t)(now - last_ms) < 10000u) return;
    last_ms = now;
    metric = &gw_audio_dsp_metrics()[stage];
    if (metric->count != 0u) {
        (void)snprintf(line, sizeof(line),
            "DSP %s cycles min=%lu avg=%lu max=%lu n=%lu", names[stage],
            (unsigned long)metric->min_cycles,
            (unsigned long)(metric->total_cycles / metric->count),
            (unsigned long)metric->max_cycles, (unsigned long)metric->count);
        console_write_line(line);
    }
    stage = (stage + 1u) % GW_DSP_METRIC_COUNT;
}
#endif

/* 消费采集数据，计算 RMS、FFT 和对齐后的声振融合结果。 */
/* 特征计算任务
 * 接收音频块和传感器样本，生成遥测 RMS、FFT 快照和对齐窗口。
 * 声振融合取同一设备时间窗口内的两路特征。
 */
static void gateway_process_task(void *argument)
{
    gateway_adxl_message_t sample;
    gateway_dht_message_t dht_message;
    uint32_t last_vib_ms = 0u;

    (void)argument;
    gateway_wait_for_start();
    gw_gateway_emergency_write("TASK Process enter\r\n");
#if GW_AUDIO_FFT_ENABLE
    s_signal_dsp_ready = (uint8_t)gw_audio_dsp_init(GW_AUDIO_FFT_INTERVAL_MS, gateway_audio_cycles);
    console_write_line(s_signal_dsp_ready ? "AUDIO DSP 512 ready" : "AUDIO DSP init ERR");
#endif
#if GW_AUDIO_FFT_ENABLE || GW_VIBRATION_FEATURE_ENABLE
    gw_signal_windows_init(&s_signal_windows,HAL_GetTick(),GW_ADXL345_DEFAULT_ODR_HZ,
        (uint16_t)((1000u/GW_AUDIO_FFT_INTERVAL_MS)>1u?1000u/GW_AUDIO_FFT_INTERVAL_MS-1u:1u));
#endif
#if GW_FUSION_DETECT_ENABLE
    {
        gw_fusion_config_t config;
        gw_fusion_default_config(&config);
        s_fusion_ready = (uint8_t)gw_fusion_init(&s_fusion_detector, &config);
        configASSERT(s_fusion_ready != 0u);
    }
#endif
    gateway_heartbeat(GATEWAY_HB_PROCESS);

    for (;;) {
        uint32_t now;
        audio_block_t *audio_block;
#if GW_FUSION_DETECT_ENABLE
        gateway_calibration_request_t calibration;
        if(xQueueReceive(s_calibration_queue,&calibration,0u)==pdPASS) {
            gw_v3_frame_t ack_frame;
            uint8_t result=s_fusion_ready && gw_fusion_start_calibration(&s_fusion_detector,calibration.windows)?
                GW_V3_RESULT_OK:GW_V3_RESULT_BUSY;
            memset(&ack_frame,0,sizeof(ack_frame));ack_frame.command=GW_V3_CMD_SIGNAL_CALIBRATION;
            ack_frame.sequence=calibration.sequence;ack_frame.device_id=GATEWAY_V3_DEVICE_ID;
            taskENTER_CRITICAL();s_calibration_result=result;s_calibration_done=1u;taskEXIT_CRITICAL();
            (void)gateway_v3_queue_ack(&ack_frame,0u,result,calibration.boot_id,0u);
        }
#endif
#if GW_AUDIO_FFT_ENABLE
        uint32_t audio_blocks_processed=0u;
#endif
#if GW_AUDIO_FFT_ENABLE || GW_VIBRATION_FEATURE_ENABLE
        gw_signal_windows_tick(&s_signal_windows,HAL_GetTick());
#endif

        /* 本轮先排空已就绪的音频块。处理结束后按块池约定归还。 */
        while (xQueueReceive(s_audio_block_queue, &audio_block, 0u) == pdPASS) {
#if GW_AUDIO_FFT_ENABLE
            if (s_signal_dsp_ready != 0u) {
                uint32_t gaps=gw_audio_dsp_latest()->gap_count;
                uint32_t sampled_end=gw_signal_windows_audio(&s_signal_windows,audio_block->pcm,
                    audio_block->valid_samples,audio_block->sequence,audio_block->timestamp_ms);
                int produced=gw_audio_dsp_push(audio_block->pcm, audio_block->valid_samples,
                    audio_block->sequence, sampled_end);
                if(produced)gw_signal_windows_fft(&s_signal_windows,gw_audio_dsp_latest());
                if(produced || gaps!=gw_audio_dsp_latest()->gap_count)
                    (void)xQueueOverwrite(s_signal_audio_queue, gw_audio_dsp_latest());
            }
#endif
            if (audio_block_pool_release(audio_block,
                                         AUDIO_BLOCK_OWNER_DSP) == GW_OK) {
                g_gateway_audio_dsp_blocks++;
            }
#if GW_AUDIO_FFT_ENABLE
            if(++audio_blocks_processed>=GATEWAY_AUDIO_BLOCK_QUEUE_LENGTH)break;
#endif
        }

        /*
         * I2S DMA 约每 8 ms 产生一块；阻塞等待 ADXL 队列会耗尽音频块池。
         * 两个队列均采用非阻塞取数，处理后短暂让出 CPU。
         */
        if (xQueueReceive(s_adxl_queue, &sample, 0u) == pdPASS) {
            do {
#if GW_VIBRATION_FEATURE_ENABLE
                float xyz[3];
                gateway_vibration_append_samples(&sample.sample,1u);
                xyz[0]=sample.sample.x*sample.lsb_to_g;
                xyz[1]=sample.sample.y*sample.lsb_to_g;
                xyz[2]=sample.sample.z*sample.lsb_to_g;
                gw_signal_windows_vibration(&s_signal_windows,xyz,sample.timestamp_ms,sample.fault_epoch);
#else
                gateway_vibration_append_samples(&sample,1u);
#endif
            } while(xQueueReceive(s_adxl_queue,&sample,0u)==pdPASS);
        }

        now = HAL_GetTick();
#if GW_AUDIO_FFT_ENABLE
        if (s_signal_dsp_ready) gateway_signal_log_dsp(now);
#endif
        if ((uint32_t)(now - last_vib_ms) >= GATEWAY_VIB_FEATURE_PERIOD_MS) {
            gateway_vibration_compute_feature(now);
            s_oled_vibration_valid = 0u;
            if (s_latest_vibration_feature.valid != 0u) {
                s_oled_vibration_mg =
                    (uint32_t)(s_latest_vibration_feature.rms_total_g * 1000.0f + 0.5f);
                s_oled_vibration_updated_ms = now;
                s_oled_vibration_valid = 1u;
            }
            last_vib_ms = now;
        }

#if GW_AUDIO_FFT_ENABLE || GW_VIBRATION_FEATURE_ENABLE
        if(gw_signal_windows_poll(&s_signal_windows,HAL_GetTick(),&s_signal_last_snapshot.window)) {
#if GW_FUSION_DETECT_ENABLE
            uint8_t eligible=1u;
            if(s_runtime_audio_threshold_pcm && s_signal_last_snapshot.window.audio_rms*32768.0f>=s_runtime_audio_threshold_pcm)eligible=0u;
            if(s_runtime_vibration_threshold_mg && s_signal_last_snapshot.window.vibration.total_rms_g*1000.0f>=s_runtime_vibration_threshold_mg)eligible=0u;
            if (s_fusion_ready) {
                gw_fusion_update(&s_fusion_detector, &s_signal_last_snapshot.window,
                                 eligible, &s_signal_last_snapshot.fusion);
#if GW_FUSION_EVENT_ENABLE
                gateway_fusion_report_transition(&s_signal_last_snapshot);
#endif
            }
#endif
            (void)xQueueOverwrite(s_signal_window_queue,&s_signal_last_snapshot);
        }
#endif
        if (xQueueReceive(s_dht_queue, &dht_message, 0u) == pdPASS) {
            gateway_telemetry_snapshot_t snapshot;

            (void)memset(&snapshot, 0, sizeof(snapshot));
            snapshot.dht = dht_message.sample;
            snapshot.dht_status = dht_message.status;
            s_oled_dht_valid = 0u;
            if (dht_message.status == GW_OK) {
                s_oled_temperature_c = dht_message.sample.temperature_c;
                s_oled_humidity_pct = dht_message.sample.humidity_percent;
                s_oled_dht_updated_ms = now;
                s_oled_dht_valid = 1u;
            }
            snapshot.vibration = s_latest_vibration_feature;
            snapshot.timestamp_ms = now;
            snapshot.cpu_load = gw_runtime_stats_get_cpu_load_percent();
            gw_inmp441_get_diag(&s_inmp441, &snapshot.audio);
            (void)xQueueOverwrite(s_telemetry_queue, &snapshot);
        }
        gateway_heartbeat(GATEWAY_HB_PROCESS);
        vTaskDelay(pdMS_TO_TICKS(1u));
    }
}

/* 统一处理 ESP-AT、MQTT 收发、注册、录音上传和下行协议。 */
/* 网络任务
 * 通过 ESP8266 接入 MQTT Broker，管理连接、待发队列和录音上传状态。
 * 服务器命令在任务中解码。需要持久化的请求提交给 StorageTask。
 */
static void gateway_network_task(void *argument)
{
    gateway_telemetry_snapshot_t snapshot;
    gw_status_t esp_status;
    uint32_t last_status_ms = 0u;
    uint32_t last_reconnect_ms = 0u;
    uint32_t last_telemetry_ms = 0u;
    uint8_t mqtt_reconnect_failures = 0u;
    uint8_t at_probe_failures = 0u;
    uint8_t previous_wifi_up = 0xFFu;
    uint8_t previous_mqtt_up = 0xFFu;

    (void)argument;
    gateway_wait_for_start();
    gateway_heartbeat(GATEWAY_HB_NETWORK);

    if (s_esp_uart == NULL) {
        g_gateway_esp_status = GW_ERR_INVALID_ARG;
        console_write_line("ESP UART missing");
        esp_status = GW_ERR_INVALID_ARG;
    } else {
        (void)gateway_esp_hardware_reset("boot", 1u);
        console_write_line("ESP WIFI START ssid=" GW_WIFI_SSID);
        esp_status = gateway_esp_connect_wifi_auto_baud(s_esp_uart);
        console_write_line((esp_status == GW_OK) ? "ESP WIFI OK" : "ESP WIFI ERR");
        console_write_line(s_esp8266.last_response);
    }
    gateway_heartbeat(GATEWAY_HB_NETWORK);

    if (esp_status == GW_OK) {
        /*
         * 先记录 AT 固件版本。ESP-AT 的 MQTT 命令集与参数个数随固件版本变化，
         * 一旦 MQTT 退回 TCP 自封装，必须靠这条日志区分"固件不支持"
         * 还是"参数写错"，否则只能拆机手动敲 AT+GMR。
         */
        (void)gw_esp8266_query_at_version(&s_esp8266);
        console_write_line("ESP AT VER");
        console_write_line(s_esp8266.last_response);
        gateway_heartbeat(GATEWAY_HB_NETWORK);

        console_write_line("ESP MQTT START host=" GW_MQTT_HOST);
        (void)gateway_mqtt_connect_and_announce(HAL_GetTick());
        console_write_line((g_gateway_mqtt_status == GW_OK) ? "ESP MQTT OK" : "ESP MQTT ERR");
        console_write_line(s_esp8266.last_response);
        if (g_gateway_mqtt_status == GW_OK) {
            gw_status_t audio_sub = gateway_mqtt_subscribe_audio_command();
            gw_status_t ota_sub = gateway_mqtt_subscribe_ota_down();
            gw_status_t v3_sub = gateway_mqtt_subscribe_v3_down();

            console_write_line((audio_sub == GW_OK) ? "AUDIO SUB OK" : "AUDIO SUB ERR");
            console_write_line((ota_sub == GW_OK) ? "OTA SUB OK" : "OTA SUB ERR");
            console_write_line((v3_sub == GW_OK) ? "V3 SUB OK" : "V3 SUB ERR");
            if ((audio_sub == GW_OK) && (ota_sub == GW_OK) && (v3_sub == GW_OK)) {
                gw_esp8266_set_rx_observer(&s_esp8266, gateway_mqtt_rx_observer, NULL);
            } else {
                /* 连接成功但订阅失败不能标成可用，否则网页命令会永久丢失且不重试。 */
                g_gateway_mqtt_status = (audio_sub != GW_OK) ? audio_sub :
                                        ((ota_sub != GW_OK) ? ota_sub : v3_sub);
            }
        }
    }
    gateway_sync_network_event_bits(esp_status);
    gateway_heartbeat(GATEWAY_HB_NETWORK);
    at_probe_failures = s_esp_at_probe_failed;
    last_reconnect_ms = HAL_GetTick();

    for (;;) {
        uint32_t now = HAL_GetTick();

        gateway_heartbeat(GATEWAY_HB_NETWORK);
        /* 初次 AT/WiFi 探测失败后每 10 s 重试自动波特率和入网。
         * 入网成功仍置 MQTT=NOT_READY，下一轮再连接和订阅。
         */
        if ((esp_status != GW_OK) &&
            ((uint32_t)(now - last_reconnect_ms) >= 10000u)) {
            console_write_line("ESP WIFI recovery start");
            esp_status = gateway_esp_connect_wifi_auto_baud(s_esp_uart);
            if (s_esp_at_probe_failed != 0u) {
                if (at_probe_failures < 2u) {
                    at_probe_failures++;
                }
                if (at_probe_failures >= 2u &&
                    gateway_esp_hardware_reset("AT timeout", 0u) != 0u) {
                    gateway_fault_log(GATEWAY_FAULT_ESP_RESET,
                                      GATEWAY_FAULT_SEVERITY_WARNING,
                                      "ESP hardware reset after AT silence");
                    at_probe_failures = 0u;
                    esp_status = gateway_esp_connect_wifi_auto_baud(s_esp_uart);
                }
            } else {
                at_probe_failures = 0u;
            }
            g_gateway_esp_status = esp_status;
            if (esp_status == GW_OK) {
                g_gateway_mqtt_status = GW_ERR_NOT_READY;
                mqtt_reconnect_failures = 0u;
                console_write_line("ESP recovery WIFI OK");
            } else {
                console_write_line("ESP recovery WIFI ERR");
            }
            last_reconnect_ms = HAL_GetTick();
            gateway_sync_network_event_bits(esp_status);
            gateway_heartbeat(GATEWAY_HB_NETWORK);
        }

        now = HAL_GetTick();
        if ((esp_status == GW_OK) && (g_gateway_mqtt_status != GW_OK) &&
            ((uint32_t)(now - last_reconnect_ms) >= 10000u)) {
            /* MQTT/TCP 握手须消费 +IPD CONNACK，重连期间关闭 URC 旁路。 */
            gw_esp8266_set_rx_observer(&s_esp8266, NULL, NULL);
            s_v3_registered = 0u;
            (void)gateway_mqtt_connect_and_announce(now);
            if (g_gateway_mqtt_status == GW_OK) {
                gw_status_t audio_sub = gateway_mqtt_subscribe_audio_command();
                gw_status_t ota_sub = gateway_mqtt_subscribe_ota_down();
                gw_status_t v3_sub = gateway_mqtt_subscribe_v3_down();

                if ((audio_sub == GW_OK) && (ota_sub == GW_OK) && (v3_sub == GW_OK)) {
                    s_audio_retry_count = 0u;
                    mqtt_reconnect_failures = 0u;
                    gw_mqtt_rx_init(&s_mqtt_rx, gateway_mqtt_rx_callback, NULL);
                    gw_esp8266_set_rx_observer(&s_esp8266, gateway_mqtt_rx_observer, NULL);
                } else {
                    g_gateway_mqtt_status = (audio_sub != GW_OK) ? audio_sub :
                                            ((ota_sub != GW_OK) ? ota_sub : v3_sub);
                }
            }
            if (g_gateway_mqtt_status != GW_OK) {
                if (mqtt_reconnect_failures < 0xFFu) {
                    mqtt_reconnect_failures++;
                }
                if (mqtt_reconnect_failures >= 3u) {
                    gw_status_t reset_status;

                    console_write_line("ESP MQTT recovery reset");
                    reset_status = gw_esp8266_reset(&s_esp8266, 7000u);
                    {
                        char line[112];
                        (void)snprintf(line, sizeof(line),
                                       "ESP AT reset result=%d uart=0x%lX rxovr=%lu rsp=%u",
                                       (int)reset_status,
                                       (unsigned long)HAL_UART_GetError(s_esp_uart),
                                       (unsigned long)s_esp8266.rx_overflow_count,
                                       (unsigned)s_esp8266.last_response_len);
                        console_write_line(line);
                    }
                    if (reset_status == GW_OK) {
                        esp_status = gw_esp8266_connect_wifi(&s_esp8266,
                                                             GW_WIFI_SSID,
                                                             GW_WIFI_PASSWORD,
                                                             25000u);
                        g_gateway_esp_status = esp_status;
                        console_write_line((esp_status == GW_OK) ?
                                           "ESP recovery WIFI OK" :
                                           "ESP recovery WIFI ERR");
                    } else if (gateway_esp_hardware_reset("AT reset failed", 0u) != 0u) {
                        gateway_fault_log(GATEWAY_FAULT_ESP_RESET,
                                          GATEWAY_FAULT_SEVERITY_WARNING,
                                          "ESP hardware reset after software reset failed");
                        esp_status = gateway_esp_connect_wifi_auto_baud(s_esp_uart);
                        g_gateway_esp_status = esp_status;
                        at_probe_failures = s_esp_at_probe_failed;
                        console_write_line((esp_status == GW_OK) ?
                                           "ESP recovery WIFI OK" : "ESP recovery WIFI ERR");
                    } else {
                        esp_status = reset_status;
                        g_gateway_esp_status = reset_status;
                        console_write_line("ESP recovery reset ERR");
                    }
                    /* A successful Wi-Fi recovery reconnects MQTT on the next loop. */
                    mqtt_reconnect_failures = 0u;
                    gateway_sync_network_event_bits(esp_status);
                }
            }
            last_reconnect_ms = HAL_GetTick();
            gateway_heartbeat(GATEWAY_HB_NETWORK);
        }

        now = HAL_GetTick();
        if (xQueueReceive(s_telemetry_queue, &snapshot, 0u) == pdPASS) {
            const char *mqtt_text = (g_gateway_mqtt_status == GW_OK) ? "OK" : "ERR";

            if ((snapshot.dht_status == GW_OK) &&
                ((uint32_t)(snapshot.timestamp_ms - last_telemetry_ms) >=
                 s_runtime_telemetry_period_ms)) {
                if ((s_runtime_network_publish_enabled != 0u) &&
                    (g_gateway_mqtt_status == GW_OK)) {
                    gw_status_t publish_status = (s_v3_registered != 0u) ?
                        gateway_v3_publish_telemetry(&snapshot) :
                        gateway_mqtt_publish_telemetry(&snapshot.dht,
                                                       snapshot.cpu_load,
                                                       &snapshot.vibration,
                                                       &snapshot.audio,
                                                       snapshot.timestamp_ms);
                    gateway_mqtt_record_publish_result(publish_status);
                    if (publish_status != GW_OK) {
                        mqtt_text = "ERR";
                        (void)gateway_offline_queue_telemetry(&snapshot);
                    }
                } else {
                    (void)gateway_offline_queue_telemetry(&snapshot);
                }
                last_telemetry_ms = snapshot.timestamp_ms;
#if !GW_FUSION_EVENT_ENABLE
                gateway_alarm_service(&snapshot);
#endif
            }
            gateway_log_telemetry(&snapshot, esp_status, mqtt_text);
            gateway_heartbeat(GATEWAY_HB_NETWORK);
        }

        if ((g_gateway_mqtt_status == GW_OK) && (s_v3_registered == 0u) &&
            ((s_v3_last_register_ms == 0u) ||
             ((uint32_t)(now - s_v3_last_register_ms) >= 5000u))) {
            gateway_mqtt_record_publish_result(gateway_v3_publish_register(now));
        }

        if ((g_gateway_mqtt_status == GW_OK) &&
            ((uint32_t)(now - last_status_ms) >= GW_MQTT_STATUS_PERIOD_MS)) {
            gw_status_t publish_status = gateway_mqtt_publish_status(now, esp_status);

            gateway_mqtt_record_publish_result(publish_status);
            if ((publish_status == GW_OK) && (s_v3_registered != 0u)) {
                gateway_mqtt_record_publish_result(gateway_v3_publish_heartbeat(now, esp_status));
            }
            last_status_ms = now;
            gateway_heartbeat(GATEWAY_HB_NETWORK);
        }
        /*
         * 下行统一由长度驱动解析器处理：无论音频 JSON 命令还是 OTA 二进制帧，
         * 都从同一个字节流解析后按主题路由，避免两个消费者互相抢串口字节。
         */
        gateway_mqtt_drain_rx();

        /* 把 StorageTask 产出的 ACK/STATUS 发出去。 */
        if (g_gateway_mqtt_status == GW_OK) {
            gateway_ota_publish_pending();
            gateway_v3_publish_pending();
        }

        gateway_audio_update_capture();
        if ((g_gateway_mqtt_status == GW_OK) && (s_v3_registered != 0u) &&
            (s_audio_capture_active != 0u)) {
            gw_status_t audio_status = gateway_audio_publish_next_chunk();

            if ((audio_status != GW_OK) && (audio_status != GW_ERR_NOT_READY)) {
                gateway_mqtt_record_publish_result(audio_status);
                console_write_line("AUDIO PCM upload ERR");
            } else if (audio_status == GW_OK) {
                gateway_mqtt_record_publish_result(GW_OK);
            }
        }
        /* END ACK may complete during RX drain, before the active-upload branch. */
        gateway_audio_report_metrics();
        if ((g_gateway_mqtt_status == GW_OK) && (s_v3_registered != 0u) &&
            (s_vibration_capture_active != 0u)) {
            gw_status_t vibration_status = gateway_vibration_publish_next_chunk();

            if ((vibration_status != GW_OK) &&
                (vibration_status != GW_ERR_NOT_READY)) {
                gateway_mqtt_record_publish_result(vibration_status);
                console_write_line("VIB raw upload ERR");
            } else if (vibration_status == GW_OK) {
                gateway_mqtt_record_publish_result(GW_OK);
            }
        }
        gateway_can_publish_next();
#if GW_FUSION_EVENT_ENABLE
        gateway_fusion_alarm_service();
#endif
#if GW_AUDIO_FFT_ENABLE && GW_FFT_WEB_STREAM_ENABLE
        gateway_signal_publish(HAL_GetTick());
#endif
        gateway_sync_network_event_bits(esp_status);
        {
            uint8_t wifi_up = (esp_status == GW_OK) ? 1u : 0u;
            uint8_t mqtt_up = (g_gateway_mqtt_status == GW_OK) ? 1u : 0u;

            if (wifi_up != previous_wifi_up) {
                gateway_fault_log(GATEWAY_FAULT_WIFI,
                                  wifi_up ? GATEWAY_FAULT_SEVERITY_INFO :
                                            GATEWAY_FAULT_SEVERITY_WARNING,
                                  wifi_up ? "WiFi connected" : "WiFi disconnected");
                previous_wifi_up = wifi_up;
            }
            if (mqtt_up != previous_mqtt_up) {
                gateway_fault_log(GATEWAY_FAULT_MQTT,
                                  mqtt_up ? GATEWAY_FAULT_SEVERITY_INFO :
                                            GATEWAY_FAULT_SEVERITY_WARNING,
                                  mqtt_up ? "MQTT connected" : "MQTT disconnected");
                if (!mqtt_up && s_audio_window_ready) s_audio_mqtt_interrupted = 1u;
                if (mqtt_up && s_audio_window_ready && s_audio_mqtt_interrupted) {
                    s_audio_mqtt_interrupted = 0u;
                    auw_resume(&s_audio_window);
                    s_audio_waiting_ack = 0u;
                    s_audio_retry_count = 0u;
                    s_audio_paused_reported = 0u;
                }
                previous_mqtt_up = mqtt_up;
            }
        }
        gateway_heartbeat(GATEWAY_HB_NETWORK);
        if ((s_control_reset_at_ms != 0u) &&
            ((int32_t)(now - s_control_reset_at_ms) >= 0) &&
            (uxQueueMessagesWaiting(s_v3_response_queue) == 0u)) {
            console_write_line("V3 controlled reset");
            NVIC_SystemReset();
        }
        /* 窗口上传保留一个 tick 的阻塞，缩短相邻 RAW 命令之间的调度空隙。 */
        vTaskDelay(gw_audio_upload_window_poll_ticks(GW_AUDIO_UPLOAD_WINDOW,
                                                    s_audio_capture_active,
                                                    g_gateway_mqtt_status == GW_OK,
                                                    pdMS_TO_TICKS(20u)));
    }
}

/* 按事件窗口拷贝历史 PCM，协调录音快照与持久化完成状态。 */
/* 事件录音任务
 * 按触发样本号从历史环取样，复制到独立快照区。
 * 快照提交给 StorageTask，持久化结果决定本次事件的结束状态。
 */
static void gateway_event_recorder_task(void *argument)
{
    volatile uint8_t *snapshot_region = NULL;
    audio_event_descriptor_t descriptor;
    gw_status_t persist_result;
    gw_status_t status;
    uint32_t next_event_id = 1u;
    uint8_t boot_test_triggered = 0u;

    (void)argument;
    gateway_wait_for_start();
    gw_gateway_emergency_write("TASK EventRecorder enter\r\n");
    gateway_heartbeat(GATEWAY_HB_EVENT_RECORDER);

    (void)xEventGroupWaitBits(s_system_events,
                              GATEWAY_EVT_SRAM_VALIDATED | GATEWAY_EVT_SRAM_FAILED,
                              pdFALSE,
                              pdFALSE,
                              portMAX_DELAY);
    if ((xEventGroupGetBits(s_system_events) & GATEWAY_EVT_SRAM_VALIDATED) == 0u) {
        g_gateway_audio_event_status = GW_ERR_IO;
        g_gateway_audio_event_state = AUDIO_EVENT_STATE_FAILED;
        console_write_line("AUDIO P4 disabled: external SRAM unavailable");
        for (;;) {
            gateway_heartbeat(GATEWAY_HB_EVENT_RECORDER);
            vTaskDelay(pdMS_TO_TICKS(500u));
        }
    }

    (void)xEventGroupWaitBits(s_system_events,
                              GATEWAY_EVT_AUDIO_RUNNING,
                              pdFALSE,
                              pdTRUE,
                              portMAX_DELAY);
    status = bsp_ext_sram_map8(BSP_EXT_SRAM_AUDIO_SNAPSHOT_OFFSET,
                               AUDIO_EVENT_PCM_BYTES,
                               &snapshot_region);
    if (status == GW_OK) {
        status = audio_event_recorder_init(&s_audio_event_recorder,
                                           &s_audio_history_ring,
                                           snapshot_region);
    }
    g_gateway_audio_event_status = status;
    if (status != GW_OK) {
        g_gateway_audio_event_state = AUDIO_EVENT_STATE_FAILED;
        console_write_line("AUDIO P4 recorder init failed");
    }

    for (;;) {
        if (xQueueReceive(s_audio_persist_result_queue, &persist_result, 0u) == pdPASS) {
            (void)audio_event_recorder_complete_persist(&s_audio_event_recorder,
                                                        persist_result);
            g_gateway_audio_event_status = persist_result;
        }

        if ((status == GW_OK) && (GATEWAY_AUDIO_P4_EVENT_TEST_ON_BOOT != 0u) &&
            (boot_test_triggered == 0u) &&
            (g_gateway_audio_ring_write_samples >= AUDIO_EVENT_PRE_SAMPLES)) {
            gw_status_t trigger_status = audio_event_recorder_trigger(&s_audio_event_recorder,
                                                                       next_event_id++,
                                                                       HAL_GetTick());
            if (trigger_status == GW_OK) {
                boot_test_triggered = 1u;
                console_write_line("AUDIO P4 trigger accepted pre=5s post=5s");
            }
            g_gateway_audio_event_status = trigger_status;
        }

        if ((s_audio_event_recorder.state == AUDIO_EVENT_STATE_TRIGGERED) ||
            (s_audio_event_recorder.state == AUDIO_EVENT_STATE_COLLECT_POST)) {
            gw_status_t copy_status = audio_event_recorder_service(&s_audio_event_recorder,
                                                                    AUDIO_EVENT_COPY_CHUNK_SAMPLES);
            if ((copy_status != GW_OK) && (copy_status != GW_ERR_NOT_READY) &&
                (copy_status != GW_ERR_BUSY)) {
                g_gateway_audio_event_status = copy_status;
            }
        }

        if (audio_event_recorder_take_persist_request(&s_audio_event_recorder,
                                                      &descriptor) != 0u) {
            if (xQueueSend(s_audio_persist_queue, &descriptor, 0u) != pdPASS) {
                (void)audio_event_recorder_complete_persist(&s_audio_event_recorder,
                                                            GW_ERR_BUSY);
                g_gateway_audio_event_status = GW_ERR_BUSY;
            } else {
                g_gateway_audio_event_crc32 = descriptor.data_crc32;
                console_write_line("AUDIO P4 snapshot complete samples=160000");
            }
        }

        g_gateway_audio_event_state = (uint32_t)s_audio_event_recorder.state;
        g_gateway_audio_event_copied_samples = s_audio_event_recorder.copied_samples;
        gateway_heartbeat(GATEWAY_HB_EVENT_RECORDER);
        vTaskDelay(pdMS_TO_TICKS(5u));
    }
}

/* 录音 NOR 操作期间刷新存储任务监督心跳。 */
static void gateway_audio_store_progress(void *context)
{
    (void)context;
    gateway_heartbeat(GATEWAY_HB_STORAGE);
}

/**
 * @brief 镜像搬运期间刷新 StorageTask 心跳。
 * 扇区擦除、写入和整段哈希可能阻塞任务循环接近 10 s。
 * Supervisor 以 2000 ms 判定任务失活，IWDG 约 8000 ms 复位。
 * 回调只刷新任务心跳；喂狗仍由 Supervisor 独占。
 */
static void gateway_ota_recovery_progress(void *context, uint32_t done, uint32_t total)
{
    (void)context;
    (void)done;
    (void)total;
    gateway_heartbeat(GATEWAY_HB_STORAGE);
}

/* StorageTask 独占 OTA 存储与传输状态。 */

static gw_status_t gateway_ota_nor_read(void *context,
                                        uint32_t address,
                                        uint8_t *buffer,
                                        uint32_t length)
{
    gw_status_t status = gw_spi_nor_read((gw_spi_nor_t *)context, address, buffer, length);
    if (status != GW_OK) {
        s_ota_nor_failed_op = 'R';
        s_ota_nor_failed_address = address;
        s_ota_nor_failed_length = length;
        s_ota_nor_failed_status = status;
    }
    return status;
}

/* 把 OTA 暂存擦除请求适配到 NOR 存储接口。 */
static gw_status_t gateway_ota_nor_erase(void *context, uint32_t address)
{
    gw_status_t status = gw_spi_nor_erase_sector((gw_spi_nor_t *)context, address);
    if (status != GW_OK) {
        s_ota_nor_failed_op = 'E';
        s_ota_nor_failed_address = address;
        s_ota_nor_failed_length = OTA_EXT_FLASH_SECTOR_SIZE;
        s_ota_nor_failed_status = status;
    }
    return status;
}

/* 把 OTA 暂存写入请求适配到 NOR 存储接口。 */
static gw_status_t gateway_ota_nor_write(void *context,
                                         uint32_t address,
                                         const uint8_t *buffer,
                                         uint32_t length)
{
    gw_status_t status = gw_spi_nor_write_erased((gw_spi_nor_t *)context, address, buffer, length);
    if (status != GW_OK) {
        s_ota_nor_failed_op = 'W';
        s_ota_nor_failed_address = address;
        s_ota_nor_failed_length = length;
        s_ota_nor_failed_status = status;
    }
    return status;
}

/**
 * @brief 将旧 OTA 结果码映射为 V3 应答结果码。
 */
static uint8_t gateway_v3_result_from_ota(uint8_t result)
{
    switch (result) {
    case GW_OTA_RESULT_OK: return GW_V3_RESULT_OK;
    case GW_OTA_RESULT_DUPLICATE: return GW_V3_RESULT_DUPLICATE;
    case GW_OTA_RESULT_NACK_BUSY: return GW_V3_RESULT_BUSY;
    case GW_OTA_RESULT_NACK_FLASH: return GW_V3_RESULT_STORAGE_ERROR;
    case GW_OTA_RESULT_NACK_SEQUENCE:
    case GW_OTA_RESULT_NACK_SESSION:
    case GW_OTA_RESULT_NACK_CONFLICT:
        return GW_V3_RESULT_SEQUENCE_ERROR;
    case GW_OTA_RESULT_NACK_CRC:
    case GW_OTA_RESULT_NACK_HASH:
        return GW_V3_RESULT_CRC_ERROR;
    case GW_OTA_RESULT_NACK_STATE:
        return GW_V3_RESULT_NOT_READY;
    default:
        return GW_V3_RESULT_BAD_PAYLOAD;
    }
}

/* 通过网关网络路径发布 OTA 响应。 */
static gw_status_t gateway_ota_publish(void *context, const uint8_t *frame, uint32_t length)
{
    gateway_ota_response_t response;

    (void)context;

    if ((frame == 0) || (length == 0u) || (length > (uint32_t)GATEWAY_OTA_RESPONSE_BYTES)) {
        return GW_ERR_OVERFLOW;
    }

    if (s_ota_response_v3 != 0u) {
        gw_ota_frame_t ota_frame;
        gw_v3_frame_t request;

        if (gw_ota_protocol_decode(frame, length, &ota_frame) != GW_OK) {
            return GW_ERR_INVALID_ARG;
        }
        if (ota_frame.type == GW_OTA_CMD_ACK) {
            gw_ota_ack_t ota_ack;
            if (gw_ota_ack_decode(ota_frame.payload, ota_frame.payload_length, &ota_ack) != GW_OK) {
                return GW_ERR_INVALID_ARG;
            }
            memset(&request, 0, sizeof(request));
            request.command = s_ota_response_command;
            request.sequence = s_ota_response_sequence;
            return gateway_v3_queue_ack(&request, 3u,
                                        gateway_v3_result_from_ota(ota_ack.result_code),
                                        s_ota_response_object_id,
                                        ota_ack.next_expected_seq);
        }
        /* STATUS has no dedicated V3 number; keep publishing it on ota/up for progress UI. */
    }

    response.length = length;
    memcpy(response.frame, frame, length);

    if (xQueueSend(s_ota_response_queue, &response, 0u) != pdPASS) {
        /*
         * 上行队列满时返回 BUSY。服务器重传该块后，设备按内容比对
         * 重复块并再次回 ACK。
         */
        return GW_ERR_BUSY;
    }
    return GW_OK;
}

/* 核对本次 OTA 与已持久化会话是否匹配。 */
static gw_status_t gateway_ota_resume_probe(void *context,
                                            const gw_ota_manifest_t *manifest,
                                            uint32_t *persisted_offset)
{
    (void)context;
    return gw_ota_store_match_resume(&s_ota_store, manifest, persisted_offset);
}

/* 把 OTA 传输事件转换为应用状态与诊断信息。 */
static void gateway_ota_event(void *context,
                              uint8_t event,
                              uint32_t transfer_id,
                              uint8_t result_code)
{
    (void)context;
    (void)transfer_id;

    g_gateway_ota_last_result = (int32_t)result_code;

    if (event == GW_OTA_TRANSPORT_EVENT_FINISHED) {
        /* staging 整镜像 SHA-256 通过后提交 DOWNLOAD_READY。
         * backup 在安装前准备，避免 FINISH 后 App 变化使回滚镜像过期。
         */
        (void)gw_ota_store_commit_state(&s_ota_store, OTA_STATE_DOWNLOAD_READY);
        console_write_line("OTA image ready");
    } else if (event == GW_OTA_TRANSPORT_EVENT_CANCELLED) {
        /*
         * 必须落盘 EMPTY：否则复位后 gw_ota_store_match_resume 会把已取消的
         * 会话当成可续传，服务器一发 START 就"接着下"，语义完全错误。
         */
        (void)gw_ota_store_commit_state(&s_ota_store, OTA_STATE_EMPTY);
        console_write_line("OTA session cancelled");
    }
}

/**
 * @brief 读取"当前运行的 App"镜像字节。
 *
 * 内部 Flash 按内存映射读取，先检查 App 区边界。
 * 回调隔离硬件访问，使 gw_ota_recovery 不依赖 HAL。
 */
static gw_status_t gateway_ota_recovery_source(void *context,
                                               uint32_t offset,
                                               uint8_t *buffer,
                                               uint32_t length)
{
    (void)context;

    if ((buffer == 0) || (length == 0u)) {
        return GW_ERR_INVALID_ARG;
    }
    if (ota_range_is_inside(OTA_APP_BASE, OTA_APP_MAX_SIZE, offset, length) == 0u) {
        return GW_ERR_OVERFLOW;
    }

    for (uint32_t i = 0u; i < length; ++i) {
        buffer[i] = *(volatile const uint8_t *)(OTA_APP_BASE + offset + i);
    }
    return GW_OK;
}

/* 由链接器边界取得当前 App 的镜像长度。
 * OTA_APP_MAX_SIZE 范围内可能残留旧镜像数据，不能以末尾非 0xFF 字节测长。
 */
static uint32_t gateway_ota_current_image_limit(void)
{
    uintptr_t base = (uintptr_t)&Load$$ER_IROM1$$Base;
    uintptr_t limit = (uintptr_t)&Load$$ER_IROM1$$Limit;
    uintptr_t rw1_limit = (uintptr_t)&Load$$RW_IRAM1$$Limit;
    uintptr_t rw2_limit = (uintptr_t)&Load$$RW_IRAM2$$Limit;

    if (rw1_limit > limit) {
        limit = rw1_limit;
    }
    if (rw2_limit > limit) {
        limit = rw2_limit;
    }

    if ((base != (uintptr_t)OTA_APP_BASE) || (limit <= base)) {
        return 0u;
    }
    if ((limit - base) > (uintptr_t)OTA_APP_MAX_SIZE) {
        return 0u;
    }
    return (uint32_t)(limit - base);
}

/* 安装前测量、备份、校验并提交 backup_*；仅 GW_OK 可继续安装。
 * 失败时禁止写 INSTALL_PENDING，避免 Bootloader 进入 INSTALL_BLOCKED。
 * 阻塞期间由 gateway_ota_recovery_progress 刷新 StorageTask 心跳。
 */
static gw_status_t gateway_ota_prepare_recovery(void)
{
    gw_ota_flash_ops_t flash_ops;
    gw_ota_recovery_result_t result;
    gw_status_t status;
    uint32_t image_limit;
    char line[176];

    flash_ops.context = &s_spi_nor;
    flash_ops.read = gateway_ota_nor_read;
    flash_ops.erase_sector = gateway_ota_nor_erase;
    flash_ops.write = gateway_ota_nor_write;
    s_ota_nor_failed_op = '-';
    s_ota_nor_failed_address = 0u;
    s_ota_nor_failed_length = 0u;
    s_ota_nor_failed_status = GW_OK;

    status = gw_ota_recovery_init(&s_ota_recovery,
                                  gateway_ota_recovery_source,
                                  NULL,
                                  &flash_ops,
                                  gateway_ota_recovery_progress,
                                  NULL);
    if (status != GW_OK) {
        g_gateway_ota_backup_status = status;
        return status;
    }

    image_limit = gateway_ota_current_image_limit();
    if (image_limit == 0u) {
        g_gateway_ota_backup_status = GW_ERR_NOT_READY;
        console_write_line("OTA RECOVERY invalid linker image range");
        return GW_ERR_NOT_READY;
    }

    status = gw_ota_prepare_recovery(&s_ota_recovery, &s_ota_store, image_limit, &result);
    g_gateway_ota_backup_status = status;
    g_gateway_ota_backup_size = result.backup_size;

    (void)snprintf(line,
                   sizeof(line),
                   "OTA RECOVERY status=%d limit=%lu size=%lu crc=0x%08lX",
                   (int)status,
                   (unsigned long)image_limit,
                   (unsigned long)result.backup_size,
                   (unsigned long)result.backup_crc32);
    console_write_line(line);
    if (status != GW_OK) {
        (void)snprintf(line,
                       sizeof(line),
                       "OTA NOR fail op=%c addr=0x%08lX len=%lu status=%ld hal=0x%08lX",
                       s_ota_nor_failed_op,
                       (unsigned long)s_ota_nor_failed_address,
                       (unsigned long)s_ota_nor_failed_length,
                       (long)s_ota_nor_failed_status,
                       (unsigned long)HAL_SPI_GetError(&hspi1));
        console_write_line(line);
    }
    return status;
}

/**
 * @brief 处理 PC -> MCU 的 OTA_INSTALL 请求。
 *
 * 校验下载状态、目标版本和恢复镜像；失败回 NACK，不提交安装状态。
 * 校验通过后提交 INSTALL_PENDING，并登记延迟复位。
 */
static gw_status_t gateway_ota_install_request(void *context,
                                               uint32_t target_version,
                                               gw_ota_ack_t *ack)
{
    ota_metadata_view_t progress;
    gw_status_t status;
    char line[176];

    (void)context;

    gw_ota_store_get_progress(&s_ota_store, &progress);

    /* 必须先有一份校验通过的下载结果。 */
    if (progress.state != OTA_STATE_DOWNLOAD_READY) {
        ack->result_code = GW_OTA_RESULT_NACK_STATE;
        return GW_OK;
    }
    /* 版本号不一致说明服务器串了会话：拒绝，绝不允许刷一份过期镜像。 */
    if (progress.target_version != target_version) {
        ack->result_code = GW_OTA_RESULT_NACK_SESSION;
        return GW_OK;
    }

    /*
     * 恢复镜像每次安装请求都重新准备，而不是复用上一轮留下的 backup：
     * 上一轮可能已经回滚过，backup 里存的是更旧的一份，未必等于"当前正在运行的镜像"。
     * 代价是每次安装多写约 70 KiB 到 NOR，相对一次 OTA 完全可以接受。
     */
    status = gateway_ota_prepare_recovery();
    if (status != GW_OK) {
        /*
         * recovery 阶段失败表示旧 App 的测长、NOR 擦写、写后读回或哈希验证失败，
         * 属于恢复镜像/Flash 路径，不是下发 manifest 的“元数据格式错误”。
         * 以前统一回 NACK_METADATA，网页会误导为 bin 元数据有问题。
         */
        ack->result_code = (status == GW_ERR_CRC)
                               ? GW_OTA_RESULT_NACK_HASH
                               : GW_OTA_RESULT_NACK_FLASH;
        (void)snprintf(line,
                       sizeof(line),
                       "OTA INSTALL refused: recovery status=%d size=%lu",
                       (int)status,
                       (unsigned long)g_gateway_ota_backup_size);
        console_write_line(line);
        return GW_OK;
    }

    status = gw_ota_store_commit_state(&s_ota_store, OTA_STATE_INSTALL_PENDING);
    if (status != GW_OK) {
        ack->result_code = GW_OTA_RESULT_NACK_METADATA;
        (void)snprintf(line,
                       sizeof(line),
                       "OTA INSTALL refused: metadata commit status=%d",
                       (int)status);
        console_write_line(line);
        return GW_OK;
    }

    ack->result_code = GW_OTA_RESULT_OK;
    g_gateway_ota_install_requests++;
    s_ota_reset_request_ms = HAL_GetTick();
    s_ota_reset_at_ms = s_ota_reset_request_ms + GATEWAY_OTA_INSTALL_RESET_DELAY_MS;

    (void)snprintf(line,
                   sizeof(line),
                   "OTA INSTALL accepted version=0x%08lX bytes=%lu reset_in=%lums",
                   (unsigned long)target_version,
                   (unsigned long)progress.downloaded_bytes,
                   (unsigned long)GATEWAY_OTA_INSTALL_RESET_DELAY_MS);
    console_write_line(line);
    return GW_OK;
}

/**
 * @brief 初始化 OTA 存储桥、会话管理器与传输层。
 *
 * 必须在 NOR 初始化成功之后调用；调用后 MQTT 会话即可开始收发。
 */
static void gateway_ota_session_init(void)
{
    gw_ota_flash_ops_t flash_ops;
    gw_ota_storage_ops_t storage_ops;
    ota_metadata_view_t progress;
    gw_status_t status;
    char line[176];

    flash_ops.context = &s_spi_nor;
    flash_ops.read = gateway_ota_nor_read;
    flash_ops.erase_sector = gateway_ota_nor_erase;
    flash_ops.write = gateway_ota_nor_write;

    if (gw_ota_store_init(&s_ota_store, &flash_ops) != GW_OK) {
        g_gateway_ota_recover_status = GW_ERR_IO;
        console_write_line("OTA store init ERR");
        return;
    }

    s_ota_store.commit_stride = GATEWAY_OTA_PROGRESS_COMMIT_STRIDE;

    /*
     * 上电先扫 A/B 元数据槽：这一步只读，不做任何擦写。
     * 结果 GW_ERR_NOT_READY 表示没有历史会话，属于正常冷启动。
     */
    g_gateway_ota_recover_status = gw_ota_store_recover(&s_ota_store);
    gw_ota_store_get_progress(&s_ota_store, &progress);
    g_gateway_ota_recovered_offset = progress.downloaded_bytes;
    g_gateway_ota_backup_size = progress.backup_size;

    status = gw_ota_store_make_ops(&s_ota_store, &storage_ops);
    if (status != GW_OK) {
        console_write_line("OTA store ops ERR");
        return;
    }
    (void)gw_ota_manager_init(&s_ota_manager, &storage_ops);

    gw_ota_transport_init(&s_ota_transport, &s_ota_manager, gateway_ota_publish, NULL);
    gw_ota_transport_set_resume_probe(&s_ota_transport, gateway_ota_resume_probe, NULL);
    gw_ota_transport_set_event_handler(&s_ota_transport, gateway_ota_event, NULL);
    gw_ota_transport_set_install_handler(&s_ota_transport, gateway_ota_install_request, NULL);

    /*
     * 试运行确认。
     *
     * 读到有效元数据且 StorageTask 已运行时，先提交 CONFIRMED。
     * BOOT_CONFIRM 仅通知服务器；网络不可用不影响本地启动确认。
     */
    if (progress.state == OTA_STATE_TRIAL_BOOT) {
        if (gw_ota_store_commit_state(&s_ota_store, OTA_STATE_CONFIRMED) == GW_OK) {
            s_ota_local_confirmed = 1u;
            s_ota_boot_confirm_pending = 1u;
            s_ota_boot_confirm_retries = 0u;
            s_ota_boot_confirm_version = progress.target_version;
            s_ota_boot_confirm_attempts = progress.trial_attempts;
            console_write_line("OTA trial boot confirmed");
        } else {
            /* 落盘失败：保持 TRIAL_BOOT，让 Bootloader 在超限时执行回滚。 */
            console_write_line("OTA trial confirm ERR");
        }
    } else if (progress.state == OTA_STATE_CONFIRMED) {
        s_ota_local_confirmed = 1u;
    }

    (void)snprintf(line,
                   sizeof(line),
                   "OTA INIT status=%d recover=%d state=%d bytes=%lu gen=%lu",
                   (int)status,
                   (int)g_gateway_ota_recover_status,
                   (int)progress.state,
                   (unsigned long)progress.downloaded_bytes,
                   (unsigned long)gw_ota_journal_generation(&s_ota_store.journal));
    console_write_line(line);
}

/** 上报 BOOT_CONFIRM；队列满时重试有限次，失败即放弃（不影响已生效的确认）。 */
static void gateway_ota_service_boot_confirm(void)
{
    if (s_ota_boot_confirm_pending == 0u) {
        return;
    }

    if (gw_ota_transport_publish_boot_confirm(&s_ota_transport,
                                              s_ota_boot_confirm_version,
                                              s_ota_boot_confirm_attempts) == GW_OK) {
        s_ota_boot_confirm_pending = 0u;
        g_gateway_ota_boot_confirms++;
        console_write_line("OTA BOOT_CONFIRM sent");
        return;
    }

    s_ota_boot_confirm_retries++;
    if (s_ota_boot_confirm_retries >= GATEWAY_OTA_BOOT_CONFIRM_RETRIES) {
        s_ota_boot_confirm_pending = 0u;
        console_write_line("OTA BOOT_CONFIRM dropped");
    }
}

/**
 * @brief 把持久化状态映射成上报给 PC 的阶段码。
 *
 * 复位之后 RAM 里的会话管理器是空的，安装/试运行/回滚这些状态只存在于元数据记录里，
 * 必须经此映射上报，服务器才可能知道设备停在哪一步。
 */
static uint8_t gateway_ota_phase_from_state(uint8_t state)
{
    switch (state) {
    case OTA_STATE_EMPTY:
        return GW_OTA_PHASE_EMPTY;
    case OTA_STATE_NORMAL:
    case OTA_STATE_CONFIRMED:
        return GW_OTA_PHASE_CONFIRMED;
    case OTA_STATE_DOWNLOADING:
        return GW_OTA_PHASE_RECEIVING;
    case OTA_STATE_DOWNLOAD_READY:
        return GW_OTA_PHASE_READY;
    case OTA_STATE_INSTALL_PENDING:
    case OTA_STATE_INSTALLING:
        return GW_OTA_PHASE_INSTALLING;
    case OTA_STATE_TRIAL_BOOT:
        return GW_OTA_PHASE_PENDING_CONFIRM;
    case OTA_STATE_ROLLBACK_REQUIRED:
    case OTA_STATE_RESTORING_BACKUP:
    case OTA_STATE_RECOVERY:
        return GW_OTA_PHASE_RECOVERING;
    default:
        return GW_OTA_PHASE_FAILED;
    }
}

/**
 * @brief 按持久化元数据上报一帧 STATUS。
 *
 * 只在"没有活跃 RAM 会话"时使用：有活跃会话时 manager 知道的信息比记录更多
 * （例如 transfer_id、当前期望序号）。
 */
static gw_status_t gateway_ota_publish_persisted_status(void)
{
    ota_metadata_view_t progress;

    gw_ota_store_get_progress(&s_ota_store, &progress);

    return gw_ota_transport_publish_status_fields(&s_ota_transport,
                                                 0u,
                                                 gateway_ota_phase_from_state(progress.state),
                                                 GW_OTA_RESULT_OK,
                                                 progress.downloaded_bytes,
                                                 progress.image_size,
                                                 progress.target_version);
}

/* OTA 数据面只在 StorageTask 运行，独占 transport、manager 和 store。
 * NetworkTask 经队列交付下行载荷并取走上行帧，不直接修改会话状态。
 */
static void gateway_ota_service(void)
{
    uint32_t now = HAL_GetTick();

    if (xQueueReceive(s_ota_request_queue, &s_ota_work, 0u) == pdPASS) {
        s_ota_response_v3 = s_ota_work.origin_v3;
        s_ota_response_command = s_ota_work.original_command;
        s_ota_response_sequence = s_ota_work.original_sequence;
        s_ota_response_object_id = s_ota_work.object_id;
        (void)gw_ota_transport_handle_payload(&s_ota_transport, s_ota_work.payload,
                                              s_ota_work.length);
        s_ota_response_v3 = 0u;

        g_gateway_ota_phase = gw_ota_manager_get_phase(&s_ota_manager);
        g_gateway_ota_committed_offset = s_ota_manager.committed_offset;
    }

    gateway_ota_service_boot_confirm();

    /* 有有效日志时周期上报可信进度；无 OTA 记录时保持静默。
     * 活跃会话取 manager 状态，复位后取 Flash 中的 INSTALL_PENDING/TRIAL_BOOT。
     */
    if ((gw_ota_journal_has_valid(&s_ota_store.journal) != 0u) &&
        ((uint32_t)(now - s_ota_status_ms) >= GATEWAY_OTA_STATUS_PERIOD_MS)) {
        s_ota_status_ms = now;

        if (gw_ota_manager_get_phase(&s_ota_manager) == GW_OTA_PHASE_EMPTY) {
            if (gateway_ota_publish_persisted_status() != GW_OK) {
                g_gateway_ota_tx_fail++;
            }
        } else if (gw_ota_transport_publish_status(&s_ota_transport) != GW_OK) {
            g_gateway_ota_tx_fail++;
        }
    }

    /* 安装命令后等待 NetworkTask 发送 ACK；到 s_ota_reset_at_ms 可复位。
     * 超过 GATEWAY_OTA_INSTALL_RESET_MAX_MS 强制复位，避免卡在 INSTALL_PENDING。
     */
    if (s_ota_reset_at_ms != 0u) {
        uint8_t ack_flushed = (uxQueueMessagesWaiting(s_ota_response_queue) == 0u) ? 1u : 0u;
        uint8_t grace_elapsed = ((int32_t)(now - s_ota_reset_at_ms) >= 0) ? 1u : 0u;
        uint8_t forced = ((now - s_ota_reset_request_ms) >=
                          GATEWAY_OTA_INSTALL_RESET_MAX_MS) ? 1u : 0u;

        if ((grace_elapsed != 0u) || (forced != 0u)) {
            if ((ack_flushed != 0u) || (forced != 0u)) {
                /*
                 * StorageTask 独占 SPI NOR，进入复位分支时 Flash 写入已经结束。
                 * 网络侧尚未发送的状态帧可能随复位丢失。
                 * 服务器可在设备重连后重查状态，复位等待受超时上限约束。
                 * INSTALL_PENDING 状态已持久化，Bootloader 根据它继续安装。
                 */
                console_write_line("OTA RESET for install");
                NVIC_SystemReset();
            }
        }
    }
}

/* 将离线记录编码为历史数据帧并提交发送。 */
static gw_status_t gateway_offline_queue_history_frame(
    const gw_offline_record_t *record, uint8_t from_query)
{
    uint8_t payload[GW_V3_HISTORY_DATA_HEADER_SIZE + GW_OFFLINE_RECORD_DATA_MAX + 4u];
    uint16_t payload_length = 0u;
    size_t frame_length = 0u;
    uint32_t sequence = gateway_mqtt_next_sequence();
    gw_v3_history_data_t history;
    uint8_t fault_data[GW_OFFLINE_RECORD_DATA_MAX + 4u];
    gateway_ota_response_t response;
    gw_status_t status;

    memset(&history, 0, sizeof(history));
    history.record_id = record->record_id;
    history.timestamp_ms = record->timestamp_ms;
    history.record_type = record->record_type;
    history.flags = record->flags;
    history.data_length = record->data_length;
    history.data = record->data;
    if (record->record_type == GW_OFFLINE_RECORD_FAULT) {
        /* Fault wire envelope: 'F', version 1, event code BE16, UTF-8 text. */
        fault_data[0] = 'F'; fault_data[1] = 1u;
        fault_data[2] = (uint8_t)(record->command >> 8u);
        fault_data[3] = (uint8_t)record->command;
        memcpy(fault_data + 4u, record->data, record->data_length);
        history.data = fault_data;
        history.data_length = record->data_length + 4u;
    }
    status = gw_v3_history_data_encode(&history, payload, sizeof(payload),
                                       &payload_length);
    if (status == GW_OK) {
        status = gw_v3_frame_encode(GW_V3_FLAG_ACK_REQUIRED | GW_V3_FLAG_OFFLINE,
                                    GATEWAY_V3_DEVICE_ID, sequence,
                                    GW_V3_CMD_HISTORY_DATA,
                                    payload, payload_length,
                                    response.frame, sizeof(response.frame),
                                    &frame_length);
    }
    if (status == GW_OK) {
        response.length = (uint32_t)frame_length;
        status = (xQueueSend(s_v3_response_queue, &response, 0u) == pdPASS) ?
                 GW_OK : GW_ERR_BUSY;
    }
    if (status == GW_OK) {
        s_offline_pending_sequence = sequence;
        s_offline_pending_record_id = record->record_id;
        s_offline_pending_record_type = record->record_type;
        s_offline_pending_is_query = from_query;
        s_offline_waiting_ack = 1u;
        s_offline_ack_started_ms = HAL_GetTick();
    }
    return status;
}

/* 提交离线补传进度供后端跟踪。 */
static void gateway_offline_queue_progress(uint8_t record_type,
                                           uint64_t first_record_id,
                                           uint32_t record_count)
{
    uint8_t payload[GW_V3_OFFLINE_QUERY_SIZE];
    size_t frame_length = 0u;
    gw_v3_offline_query_t progress;
    gateway_ota_response_t response;

    memset(&progress, 0, sizeof(progress));
    progress.record_type = record_type;
    progress.first_record_id = first_record_id;
    progress.record_count = record_count;
    if ((gw_v3_offline_query_encode(&progress, payload, sizeof(payload)) == GW_OK) &&
        (gw_v3_frame_encode(GW_V3_FLAG_ACK_REQUIRED | GW_V3_FLAG_OFFLINE,
                            GATEWAY_V3_DEVICE_ID, gateway_mqtt_next_sequence(),
                            GW_V3_CMD_OFFLINE_PROGRESS,
                            payload, sizeof(payload),
                            response.frame, sizeof(response.frame),
                            &frame_length) == GW_OK)) {
        response.length = (uint32_t)frame_length;
        (void)xQueueSend(s_v3_response_queue, &response, 0u);
    }
}

/* 处理离线记录补传、查询及确认状态。 */
static void gateway_offline_service(void)
{
    gateway_offline_request_t request;

    if (s_offline_store_ready == 0u) {
        return;
    }
    /* Bound flash work so an offline backlog cannot starve the OTA request queue. */
    if (xQueueReceive(s_offline_request_queue, &request, 0u) == pdPASS) {
        if (request.kind == GATEWAY_OFFLINE_APPEND) {
            (void)gw_offline_store_append(&s_offline_store,
                                          request.record_type,
                                          request.command,
                                          request.timestamp_ms,
                                          request.flags,
                                          request.data,
                                          request.data_length,
                                          NULL);
        } else if (request.kind == GATEWAY_OFFLINE_APPEND_FAULT) {
            if (gw_offline_store_append_fault(&s_offline_store,
                                              request.command,
                                              request.timestamp_ms,
                                              request.flags,
                                              request.data,
                                              request.data_length) != GW_OK) {
                s_fault_log_drop_count++;
            } else {
                s_fault_scan_due = 1u;
                s_fault_scan_budget = s_offline_store.sector_count *
                    ((s_offline_store.sector_size / GW_OFFLINE_SLOT_SIZE) - 1u);
            }
        } else if (request.kind == GATEWAY_OFFLINE_HISTORY_QUERY) {
            s_offline_query = request.history;
            s_offline_query_cursor = request.history.cursor;
            s_offline_query_sent = 0u;
            s_offline_query_active = 1u;
        } else if (request.kind == GATEWAY_OFFLINE_CONFIRM) {
            if (request.flags != 1u) {
                uint32_t replay_sector = s_offline_store.replay_sector;
                uint32_t replay_slot = s_offline_store.replay_slot;
                if (request.flags == 2u) {
                    s_offline_store.replay_sector = s_fault_replay_sector;
                    s_offline_store.replay_slot = s_fault_replay_slot;
                }
                if (gw_offline_store_confirm(&s_offline_store,
                                             request.record_id) == GW_OK) {
                    if (request.flags == 0u) {
                        gateway_offline_queue_progress(request.record_type,
                                                       request.record_id, 1u);
                    }
                }
                if (request.flags == 2u) {
                    s_fault_replay_sector = s_offline_store.replay_sector;
                    s_fault_replay_slot = s_offline_store.replay_slot;
                    s_offline_store.replay_sector = replay_sector;
                    s_offline_store.replay_slot = replay_slot;
                }
            } else {
                s_offline_query_cursor = request.record_id;
                s_offline_query_sent++;
            }
            s_offline_waiting_ack = 0u;
        } else if (request.kind == GATEWAY_OFFLINE_CONFIRM_THROUGH) {
            /* COMPLETE is terminal: replying with PROGRESS would solicit COMPLETE forever. */
            (void)gw_offline_store_confirm_through(&s_offline_store,
                                                   request.record_type,
                                                   request.record_id);
        }
        gateway_heartbeat(GATEWAY_HB_STORAGE);
    }

    s_offline_pending_count = gw_offline_store_pending(&s_offline_store);
    s_offline_overwritten_count = gw_offline_store_overwritten(&s_offline_store);
    s_offline_free_bytes = gw_offline_store_free_bytes(&s_offline_store);
    if ((s_offline_waiting_ack != 0u) &&
        ((uint32_t)(HAL_GetTick() - s_offline_ack_started_ms) >= 30000u)) {
        /* Keep the NOR record pending; a lost application ACK must not wedge replay. */
        s_offline_waiting_ack = 0u;
    }
    if ((s_offline_waiting_ack != 0u) || (s_v3_registered == 0u) ||
        (g_gateway_mqtt_status != GW_OK)) {
        return;
    }

    if (s_fault_scan_due != 0u) {
        gw_offline_record_t record;
        uint32_t replay_sector = s_offline_store.replay_sector;
        uint32_t replay_slot = s_offline_store.replay_slot;
        gw_status_t status;

        /* Independent cursor: prioritizing faults must not skip older telemetry. */
        s_offline_store.replay_sector = s_fault_replay_sector;
        s_offline_store.replay_slot = s_fault_replay_slot;
        status = gw_offline_store_peek_step(&s_offline_store, GW_OFFLINE_RECORD_FAULT, &record, 16u);
        s_fault_replay_sector = s_offline_store.replay_sector;
        s_fault_replay_slot = s_offline_store.replay_slot;
        s_offline_store.replay_sector = replay_sector;
        s_offline_store.replay_slot = replay_slot;
        if (status == GW_OK) {
            (void)gateway_offline_queue_history_frame(&record, 2u);
            return;
        }
        if (status == GW_ERR_NOT_READY) s_fault_scan_due = 0u;
        if (status == GW_ERR_BUSY) {
            s_fault_scan_budget = (s_fault_scan_budget > 16u) ? s_fault_scan_budget - 16u : 0u;
            if (s_fault_scan_budget == 0u) s_fault_scan_due = 0u;
            /* Yield to OTA and acquisition between slices, not to a 30-second ACK wait. */
            return;
        }
    }

    if (s_offline_query_active != 0u) {
        gw_offline_record_t record;
        gw_status_t status;

        if (s_offline_query_sent >= s_offline_query.limit) {
            s_offline_query_active = 0u;
            return;
        }
        status = gw_offline_store_find(&s_offline_store,
                                       s_offline_query.record_type,
                                       s_offline_query.from_timestamp_ms,
                                       s_offline_query.to_timestamp_ms,
                                       s_offline_query_cursor,
                                       &record);
        if (status == GW_OK) {
            (void)gateway_offline_queue_history_frame(&record, 1u);
        } else if (status == GW_ERR_NOT_READY) {
            s_offline_query_active = 0u;
        }
        return;
    }

    {
        gw_offline_record_t record;
        /* A full-ring scan can exceed the StorageTask heartbeat deadline. */
        if (gw_offline_store_peek_step(&s_offline_store, 0u, &record, 16u) == GW_OK) {
            (void)gateway_offline_queue_history_frame(&record, 0u);
        }
    }
}

/* 集中处理 NOR 持久化、历史补传及录音存储请求。 */
/* NOR 存储任务
 * 集中处理录音落盘、OTA 暂存和离线记录，串行执行 Flash 操作。
 * 启动恢复从 NOR 读取录音描述符和 PCM，并核对 CRC。
 */
static void gateway_storage_task(void *argument)
{
    bsp_ext_sram_capacity_report_t capacity_report;
    bsp_ext_sram_test_report_t sram_report;
    bsp_ext_sram_benchmark_report_t sram_benchmark;
    char sram_line[176];
    audio_event_descriptor_t stored_descriptor;
    uint32_t stored_generation = 0u;

    (void)argument;
    gateway_wait_for_start();
    gateway_heartbeat(GATEWAY_HB_STORAGE);

    /*
     * FSMC 在调度器启动前已完成配置。外部 SRAM 自检只访问文档规定的末尾
     * 4 KiB 保留区，由 StorageTask 独占，避开录音缓存并发访问。
     */
    (void)bsp_ext_sram_capacity_test(&capacity_report);
    (void)snprintf(sram_line,
                   sizeof(sram_line),
                   "EXT SRAM ATOM status=%d points=%lu capacity=%luKiB fail=0x%08lX exp=0x%02X got=0x%02X",
                   (int)capacity_report.status,
                   (unsigned long)capacity_report.tested_points,
                   (unsigned long)capacity_report.detected_kib,
                   (unsigned long)capacity_report.failed_offset,
                   (unsigned)capacity_report.expected,
                   (unsigned)capacity_report.actual);
    console_write_line(sram_line);

    (void)bsp_ext_sram_self_test(&sram_report);
    (void)snprintf(sram_line,
                   sizeof(sram_line),
                   "EXT SRAM status=%d tested=%lu samples=%lu fail=0x%08lX exp=0x%04X got=0x%04X",
                   (int)sram_report.status,
                   (unsigned long)sram_report.tested_words,
                   (unsigned long)sram_report.sampled_points,
                   (unsigned long)sram_report.failed_offset,
                   (unsigned)sram_report.expected,
                   (unsigned)sram_report.actual);
    console_write_line(sram_line);

    if (sram_report.status == GW_OK) {
        (void)bsp_ext_sram_benchmark(&sram_benchmark);
        (void)snprintf(sram_line,
                       sizeof(sram_line),
                       "EXT SRAM BENCH status=%d bytes=%lu write_cycles=%lu read_cycles=%lu hclk=%lu",
                       (int)sram_benchmark.status,
                       (unsigned long)sram_benchmark.bytes,
                       (unsigned long)sram_benchmark.write_cycles,
                       (unsigned long)sram_benchmark.read_cycles,
                       (unsigned long)SystemCoreClock);
        console_write_line(sram_line);
        (void)xEventGroupSetBits(s_system_events, GATEWAY_EVT_SRAM_VALIDATED);
    } else {
        /*
         * SRAM 未通过时只禁用依赖历史缓存的 P3/P4 功能。I2S 实时采集、传感器、
         * OLED 与网络仍可继续工作，避免一个可降级外设拖垮整个网关。
         */
        (void)xEventGroupSetBits(s_system_events, GATEWAY_EVT_SRAM_FAILED);
    }

    /* SPI1/W25Q128 只由本任务初始化和访问，避免 OTA 与离线存储并发操作 Flash。 */
    g_gateway_nor_status = gw_spi_nor_init(&s_spi_nor,
                                           &hspi1,
                                           NOR_FLASH_CS_GPIO_Port,
                                           NOR_FLASH_CS_Pin);
    g_gateway_nor_jedec_id = s_spi_nor.jedec_id;
    if (g_gateway_nor_status == GW_OK) {
        (void)xEventGroupSetBits(s_system_events, GATEWAY_EVT_STORAGE_READY);
    } else {
        (void)xEventGroupClearBits(s_system_events, GATEWAY_EVT_STORAGE_READY);
    }
    console_write_nor_status("NOR JEDEC", (gw_status_t)g_gateway_nor_status);
    if (g_gateway_nor_status == GW_OK) {
#if GATEWAY_NOR_SELF_TEST_ON_BOOT
        g_gateway_nor_test_status = gateway_nor_self_test(&s_spi_nor);
#else
        g_gateway_nor_test_status = GW_ERR_UNSUPPORTED;
#endif
        console_write_nor_test_status((gw_status_t)g_gateway_nor_test_status);
        if (audio_event_store_read_header(&s_spi_nor,
                                          &stored_descriptor,
                                          &stored_generation) == GW_OK) {
            g_gateway_audio_event_generation = stored_generation;
            if ((stored_descriptor.record_kind == AUDIO_EVENT_KIND_MANUAL_CAPTURE) &&
                (stored_descriptor.upload_state == AUDIO_EVENT_UPLOAD_PENDING) &&
                (sram_report.status == GW_OK)) {
                volatile uint8_t *snapshot_region = NULL;
                gw_status_t recovery_status = bsp_ext_sram_map8(
                    BSP_EXT_SRAM_AUDIO_SNAPSHOT_OFFSET,
                    AUDIO_EVENT_PCM_BYTES,
                    &snapshot_region);

                if (recovery_status == GW_OK) {
                    recovery_status = audio_event_store_read_pcm(
                        &s_spi_nor, &stored_descriptor, snapshot_region,
                        gateway_audio_store_progress, NULL);
                }
                if (recovery_status == GW_OK) {
                    s_audio_recovery_descriptor = stored_descriptor;
                    s_audio_recovery_ready = 1u;
                    console_write_line("AUDIO V3 pending record restored from flash");
                } else {
                    console_write_line("AUDIO V3 flash recovery ERR");
                }
            }
        }

        /* NOR 可用后才允许建立 OTA 存储桥：元数据扫描、暂存擦写都依赖它。 */
        gateway_ota_session_init();

        if (gw_offline_store_bind(&s_offline_store,
                                  gateway_ota_nor_read,
                                  gateway_ota_nor_erase,
                                  gateway_ota_nor_write,
                                  &s_spi_nor,
                                  OTA_OFFLINE_BASE,
                                  OTA_OFFLINE_SIZE,
                                  OTA_EXT_FLASH_SECTOR_SIZE) == GW_OK) {
            gw_offline_store_set_progress(&s_offline_store,
                                          gateway_audio_store_progress,
                                          NULL);
        }
        if ((s_offline_store.read != NULL) &&
            (gw_offline_store_init(&s_offline_store) == GW_OK)) {
            gw_offline_record_t previous_fault;
            uint32_t reset_reason = gw_watchdog_get_reset_reason();
            char line[112];

            s_offline_store_ready = 1u;
            s_fault_replay_sector = s_offline_store.replay_sector;
            s_fault_replay_slot = s_offline_store.replay_slot;
            s_fault_scan_due = 1u;
            s_fault_scan_budget = s_offline_store.sector_count *
                ((s_offline_store.sector_size / GW_OFFLINE_SLOT_SIZE) - 1u);
            console_write_line("OFFLINE store ready");
            if (gw_offline_store_latest_fault(&s_offline_store,
                                              &previous_fault) == GW_OK) {
                (void)snprintf(line, sizeof(line),
                               "FAULT last id=%lu code=%u severity=%u msg=%.*s",
                               (unsigned long)previous_fault.record_id,
                               (unsigned)previous_fault.command,
                               (unsigned)previous_fault.flags,
                               (int)previous_fault.data_length,
                               (const char *)previous_fault.data);
                console_write_line(line);
            }
            (void)snprintf(line, sizeof(line), "BOOT reset reason=0x%lX",
                           (unsigned long)reset_reason);
            if (gw_offline_store_append_fault(&s_offline_store,
                                              GATEWAY_FAULT_BOOT,
                                              HAL_GetTick(),
                                              (reset_reason & (GW_WATCHDOG_RESET_IWDG |
                                                               GW_WATCHDOG_RESET_WWDG)) ?
                                               GATEWAY_FAULT_SEVERITY_WARNING :
                                               GATEWAY_FAULT_SEVERITY_INFO,
                                              (const uint8_t *)line,
                                              (uint16_t)strlen(line)) != GW_OK) {
                s_fault_log_drop_count++;
            }
            s_offline_pending_count = gw_offline_store_pending(&s_offline_store);
            s_offline_overwritten_count = gw_offline_store_overwritten(&s_offline_store);
            s_offline_free_bytes = gw_offline_store_free_bytes(&s_offline_store);
        } else {
            console_write_line("OFFLINE store ERR");
        }
    }

    for (;;) {
        audio_event_descriptor_t request;

        /*
         * 等待录音持久化请求的超时采用 OTA 服务周期。
         * 队列无请求时按此周期返回，继续服务 OTA 下行。
         * 服务器重传预算需要覆盖队列等待和 Flash 写入耗时。
         */
        if (xQueueReceive(s_audio_persist_queue,
                          &request,
                          pdMS_TO_TICKS(GATEWAY_OTA_SERVICE_PERIOD_MS)) == pdPASS) {
            volatile uint8_t *snapshot_region = NULL;
            gw_status_t persist_status;
            uint32_t started_ms = HAL_GetTick();
            char event_line[176];

            persist_status = bsp_ext_sram_map8(BSP_EXT_SRAM_AUDIO_SNAPSHOT_OFFSET,
                                               AUDIO_EVENT_PCM_BYTES,
                                               &snapshot_region);
            if ((persist_status == GW_OK) && (g_gateway_nor_status == GW_OK)) {
                persist_status = audio_event_store_persist(&s_spi_nor,
                                                           &request,
                                                           (const volatile uint8_t *)snapshot_region,
                                                           g_gateway_audio_event_generation + 1u,
                                                           gateway_audio_store_progress,
                                                           NULL);
            } else if (g_gateway_nor_status != GW_OK) {
                persist_status = (gw_status_t)g_gateway_nor_status;
            }
            g_gateway_audio_event_persist_ms = HAL_GetTick() - started_ms;
            if (persist_status == GW_OK) {
                g_gateway_audio_event_generation++;
            }
            g_gateway_audio_event_status = persist_status;
            (void)snprintf(event_line,
                           sizeof(event_line),
                           "AUDIO P4 persist status=%d gen=%lu bytes=%lu crc=0x%08lX ms=%lu",
                           (int)persist_status,
                           (unsigned long)g_gateway_audio_event_generation,
                           (unsigned long)AUDIO_EVENT_PCM_BYTES,
                           (unsigned long)request.data_crc32,
                           (unsigned long)g_gateway_audio_event_persist_ms);
            console_write_line(event_line);
            (void)xQueueOverwrite(s_audio_persist_result_queue, &persist_status);
        }

        if (xQueueReceive(s_audio_manual_persist_queue, &request, 0u) == pdPASS) {
            volatile uint8_t *snapshot_region = NULL;
            gw_status_t persist_status;

            persist_status = bsp_ext_sram_map8(BSP_EXT_SRAM_AUDIO_SNAPSHOT_OFFSET,
                                               AUDIO_EVENT_PCM_BYTES,
                                               &snapshot_region);
            if ((persist_status == GW_OK) && (g_gateway_nor_status == GW_OK)) {
                persist_status = audio_event_store_persist(&s_spi_nor, &request,
                                                           snapshot_region,
                                                           g_gateway_audio_event_generation + 1u,
                                                           gateway_audio_store_progress, NULL);
            } else if (g_gateway_nor_status != GW_OK) {
                persist_status = (gw_status_t)g_gateway_nor_status;
            }
            if (persist_status == GW_OK) {
                g_gateway_audio_event_generation++;
            }
            (void)xQueueOverwrite(s_audio_manual_persist_result_queue, &persist_status);
        }

        {
            uint32_t completed_capture_id;
            if (xQueueReceive(s_audio_manual_complete_queue,
                              &completed_capture_id, 0u) == pdPASS) {
                gw_status_t complete_status = audio_event_store_mark_uploaded(
                    &s_spi_nor, completed_capture_id, AUDIO_EVENT_TOTAL_SAMPLES);
                console_write_line((complete_status == GW_OK) ?
                                   "AUDIO V3 flash record marked uploaded" :
                                   "AUDIO V3 flash completion mark ERR");
            }
        }

        /*
         * OTA 数据面同样由本任务串行处理：SPI1/W25Q128 是共享外设，
         * 音频事件存储与 OTA 暂存必须由同一个所有者排序，不能并发。
         */
        gateway_ota_service();
        gateway_offline_service();

        gateway_heartbeat(GATEWAY_HB_STORAGE);
    }
}

/* 调试器可读取；只有 UiMonitor 更新。 */
GatewayHeapDiagnostics_t g_gateway_heap_diagnostics;

#if GW_RX_CPU_MEASURE
extern void gw_rx_cpu_report(void (*write_line)(const char *));
#endif

/* 周期更新 OLED，按现有策略刷新变化行。 */
/* 本机显示与日志任务
 * 从日志队列取消息并经串口发送。
 * OLED 根据状态更新变化行，按周期执行全屏刷新。
 */
static void gateway_ui_task(void *argument)
{
    gateway_log_message_t message;
    gw_status_t oled_status;
    uint32_t last_oled_ms = 0u;
    uint32_t last_heap_ms = 0u;
    size_t reported_heap_failures = 0u;
    size_t reported_runtime_attempts = 0u;

    (void)argument;
    gateway_wait_for_start();
    gw_gateway_emergency_write("TASK UiMonitor enter\r\n");
    gateway_diag_led_init();
    gateway_diag_led_write(GATEWAY_LED0_GPIO_Port, GATEWAY_LED0_Pin, 1u);
    gateway_diag_led_write(GATEWAY_LED1_GPIO_Port, GATEWAY_LED1_Pin, 1u);
    gateway_oled_optional_reset_pulse();
    oled_status = gateway_oled_init_with_probe(s_board_i2c);
    console_write_line((oled_status == GW_OK) ? "OLED OK" : "OLED INIT ERR");
    console_write_status("OLED final", oled_status);
    gateway_heartbeat(GATEWAY_HB_UI);

    for (;;) {
        uint32_t now = HAL_GetTick();
#if GW_RX_CPU_MEASURE
        gw_rx_cpu_report(console_write_line);
#endif

        if (xQueueReceive(s_log_queue, &message, pdMS_TO_TICKS(100u)) == pdPASS) {
            (void)HAL_UART_Transmit(s_console_uart,
                                    (uint8_t *)message.text,
                                    (uint16_t)strlen(message.text),
                                    200u);
            (void)HAL_UART_Transmit(s_console_uart, (uint8_t *)"\r\n", 2u, 200u);
        }

        gateway_diag_led_write(GATEWAY_LED0_GPIO_Port,
                               GATEWAY_LED0_Pin,
                               (uint8_t)((now / 1000u) & 1u));
        gateway_diag_led_write(GATEWAY_LED1_GPIO_Port, GATEWAY_LED1_Pin,
                               gateway_ds1_level(now));

        if ((oled_status == GW_OK) && ((uint32_t)(now - last_oled_ms) >= 1000u)) {
            oled_show_status(now);
            last_oled_ms = now;
        }
        if ((uint32_t)(now - last_heap_ms) >= 30000u) {
            char line[160];
            vPortGetGatewayHeapDiagnostics(&g_gateway_heap_diagnostics);
            (void)snprintf(line, sizeof(line),
                "HEAP free=%lu min=%lu alloc=%lu free_n=%lu fail=%lu runtime=%lu req=%lu task=%s",
                (unsigned long)g_gateway_heap_diagnostics.xFreeBytes,
                (unsigned long)g_gateway_heap_diagnostics.xMinimumFreeBytes,
                (unsigned long)g_gateway_heap_diagnostics.xAllocations,
                (unsigned long)g_gateway_heap_diagnostics.xFrees,
                (unsigned long)g_gateway_heap_diagnostics.xFailures,
                (unsigned long)g_gateway_heap_diagnostics.xRuntimeAttempts,
                (unsigned long)g_gateway_heap_diagnostics.xLastFailedSize,
                g_gateway_heap_diagnostics.cLastFailedTask);
            console_write_line(line);
            if (g_gateway_heap_diagnostics.xFailures != reported_heap_failures ||
                g_gateway_heap_diagnostics.xRuntimeAttempts != reported_runtime_attempts) {
                /* 队列满时下次重试；分配器不直接访问 NOR 或日志队列。 */
                if (gateway_fault_log(GATEWAY_FAULT_HEALTH_SNAPSHOT,
                        GATEWAY_FAULT_SEVERITY_WARNING, line) != 0u) {
                    reported_heap_failures = g_gateway_heap_diagnostics.xFailures;
                    reported_runtime_attempts = g_gateway_heap_diagnostics.xRuntimeAttempts;
                }
            }
            last_heap_ms = now;
        }
        gateway_heartbeat(GATEWAY_HB_UI);
    }
}

/* 按任务心跳时间计算失活位图。 */
static uint32_t gateway_supervisor_stale_mask(uint32_t now)
{
    static const uint32_t max_age_ms[GATEWAY_HB_COUNT] = {
        100u, 1000u, 3000u, 1000u, 2000u, 35000u, 2000u, 3000u
    };
    uint32_t mask = 0u;

    for (uint32_t i = 0u; i < (uint32_t)GATEWAY_HB_COUNT; ++i) {
        if (i == (uint32_t)GATEWAY_HB_SUPERVISOR) {
            continue;
        }
        if ((s_task_heartbeat_ms[i] == 0u) ||
            ((uint32_t)(now - s_task_heartbeat_ms[i]) > max_age_ms[i])) {
            mask |= (1u << i);
        }
    }
    return mask;
}

/* 检查任务心跳和栈余量，并按健康状态管理看门狗。 */
/* 运行监督任务
 * 按距最近心跳的时间计算任务失活状态，并据此管理看门狗。
 * 栈水位记录该任务自启动以来的最小剩余栈。
 */
static void gateway_supervisor_task(void *argument)
{
    uint32_t boot_ms;
    uint32_t previous_stale = 0xFFFFFFFFu;
    uint32_t previous_fault_stale = 0u;
    uint32_t last_audio_stats_ms = 0u;
    uint32_t last_offline_stats_ms = 0u;
    uint32_t last_health_log_ms = 0u;
    uint8_t health_logged = 0u;
    uint8_t stack_reported_level[GATEWAY_HB_COUNT] = {0};
    static const char *const task_names[GATEWAY_HB_COUNT] = {
        "Audio", "Supervisor", "Sensor", "EventRecorder", "Process", "Network", "Storage", "UiMonitor"
    };

    (void)argument;
    gateway_wait_for_start();
    gw_gateway_emergency_write("TASK Supervisor enter\r\n");
    boot_ms = HAL_GetTick();
    gateway_heartbeat(GATEWAY_HB_SUPERVISOR);

    for (;;) {
        uint32_t now = HAL_GetTick();
        uint32_t stale = gateway_supervisor_stale_mask(now);
        uint32_t log_depth = (uint32_t)uxQueueMessagesWaiting(s_log_queue);
        uint32_t sensor_depth = (uint32_t)uxQueueMessagesWaiting(s_adxl_queue);
        EventBits_t event_bits = xEventGroupGetBits(s_system_events);

        if ((event_bits & GATEWAY_EVT_FATAL) != 0u) {
            stale |= 0x80000000u;
        }

        g_gateway_rtos_stale_mask = stale;
        g_gateway_system_event_bits = (uint32_t)event_bits;
        if (log_depth > g_gateway_log_queue_peak) {
            g_gateway_log_queue_peak = log_depth;
        }
        if (sensor_depth > g_gateway_sensor_queue_peak) {
            g_gateway_sensor_queue_peak = sensor_depth;
        }
        for (uint32_t i = 0u; i < (uint32_t)GATEWAY_HB_COUNT; ++i) {
            if (s_task_handles[i] != NULL) {
                uint32_t remaining = (uint32_t)uxTaskGetStackHighWaterMark(s_task_handles[i]);

                if ((g_gateway_task_stack_min_words[i] == 0u) ||
                    (remaining < g_gateway_task_stack_min_words[i])) {
                    g_gateway_task_stack_min_words[i] = remaining;
                }
                uint8_t level = gw_stack_severity(remaining);
                if (level > stack_reported_level[i]) {
                    char fault_line[200];
                    (void)snprintf(fault_line, sizeof(fault_line),
                        "STACK task=%s remaining=%luB warn=%uB critical=%uB free=%luB pending=%lu overwritten=%lu",
                        task_names[i], (unsigned long)(remaining * sizeof(StackType_t)),
                        (unsigned)(GW_STACK_WARNING_WORDS * sizeof(StackType_t)),
                        (unsigned)(GW_STACK_CRITICAL_WORDS * sizeof(StackType_t)),
                        (unsigned long)s_offline_free_bytes, (unsigned long)s_offline_pending_count,
                        (unsigned long)s_offline_overwritten_count);
                    if (gateway_fault_log(GATEWAY_FAULT_STACK_LOW, level, fault_line) != 0u) {
                        stack_reported_level[i] = level;
                        console_write_line(fault_line);
                    }
                }
            }
        }
        if (s_offline_store_ready != 0u &&
            (health_logged == 0u || (uint32_t)(now - last_health_log_ms) >= 900000u)) {
            char line[224];
            uint32_t minimum = 0xFFFFFFFFu;
            for (uint32_t i = 0u; i < (uint32_t)GATEWAY_HB_COUNT; ++i) {
                if (g_gateway_task_stack_min_words[i] < minimum) minimum = g_gateway_task_stack_min_words[i];
            }
            (void)snprintf(line, sizeof(line),
                "HEALTH free=%luB pending=%lu overwritten=%lu stack_min=%luB log=%lu/%lu sensor=%lu/%lu pool=%lu/%lu audio_drop=%lu fault_drop=%lu",
                (unsigned long)s_offline_free_bytes, (unsigned long)s_offline_pending_count,
                (unsigned long)s_offline_overwritten_count, (unsigned long)(minimum * sizeof(StackType_t)),
                (unsigned long)g_gateway_log_queue_peak, (unsigned long)g_gateway_log_drop_count,
                (unsigned long)g_gateway_sensor_queue_peak, (unsigned long)g_gateway_sensor_queue_drop_count,
                (unsigned long)g_gateway_audio_pool_peak_used, (unsigned long)g_gateway_audio_pool_alloc_failures,
                (unsigned long)g_gateway_audio_dsp_queue_drops, (unsigned long)s_fault_log_drop_count);
            if (gateway_fault_log(GATEWAY_FAULT_HEALTH_SNAPSHOT, GATEWAY_FAULT_SEVERITY_INFO, line) != 0u) {
                (void)snprintf(line, sizeof(line),
                    "STACK_WORDS Audio=%lu Supervisor=%lu Sensor=%lu EventRecorder=%lu Process=%lu Network=%lu Storage=%lu UiMonitor=%lu",
                    (unsigned long)g_gateway_task_stack_min_words[0], (unsigned long)g_gateway_task_stack_min_words[1],
                    (unsigned long)g_gateway_task_stack_min_words[2], (unsigned long)g_gateway_task_stack_min_words[3],
                    (unsigned long)g_gateway_task_stack_min_words[4], (unsigned long)g_gateway_task_stack_min_words[5],
                    (unsigned long)g_gateway_task_stack_min_words[6], (unsigned long)g_gateway_task_stack_min_words[7]);
                if (gateway_fault_log(GATEWAY_FAULT_HEALTH_SNAPSHOT, GATEWAY_FAULT_SEVERITY_INFO, line) != 0u) {
                    last_health_log_ms = now;
                    health_logged = 1u;
                }
            }
        }
        /* 试运行先完成本地启动确认；平时只有所有任务心跳正常才启动或刷新 IWDG。 */
        if (((gw_watchdog_boot_trial_guard_active() == 0u) &&
             ((uint32_t)(now - boot_ms) >= GATEWAY_BOOT_GRACE_MS)) ||
            ((gw_watchdog_boot_trial_guard_active() != 0u) &&
             (s_ota_local_confirmed != 0u))) {
            if ((gw_watchdog_is_started() == 0u) && (stale == 0u)) {
                g_gateway_watchdog_status = gw_watchdog_start(GATEWAY_WATCHDOG_TIMEOUT_MS);
                console_write_watchdog_status("Watchdog supervisor start",
                                              (gw_status_t)g_gateway_watchdog_status);
            }
            if ((gw_watchdog_is_started() != 0u) && (stale == 0u)) {
                gw_watchdog_kick();
            }
        }
        if (stale != previous_stale) {
            char line[96];

            (void)snprintf(line,
                           sizeof(line),
                           "RTOS health stale=0x%02lX tasks=%lu log_drop=%lu sensor_drop=%lu",
                           (unsigned long)stale,
                           (unsigned long)uxTaskGetNumberOfTasks(),
                           (unsigned long)g_gateway_log_drop_count,
                           (unsigned long)g_gateway_sensor_queue_drop_count);
            console_write_line(line);
            previous_stale = stale;
        }
        if ((uint32_t)(now - boot_ms) >= GATEWAY_BOOT_GRACE_MS &&
            stale != previous_fault_stale) {
            if (stale != 0u) {
                char fault_line[48];
                (void)snprintf(fault_line, sizeof(fault_line),
                               "RTOS stale mask=0x%lX", (unsigned long)stale);
                gateway_fault_log(GATEWAY_FAULT_TASK_STALE,
                                  GATEWAY_FAULT_SEVERITY_WARNING, fault_line);
            }
            previous_fault_stale = stale;
        }
        if ((uint32_t)(now - last_offline_stats_ms) >= 30000u) {
            char line[112];

            (void)snprintf(line, sizeof(line),
                           "OFFLINE ready=%u free=%luB unconfirmed=%lu overwritten=%lu fault_drop=%lu",
                           (unsigned)s_offline_store_ready,
                           (unsigned long)s_offline_free_bytes,
                           (unsigned long)s_offline_pending_count,
                           (unsigned long)s_offline_overwritten_count,
                           (unsigned long)s_fault_log_drop_count);
            console_write_line(line);
            last_offline_stats_ms = now;
        }
        if ((uint32_t)(now - last_audio_stats_ms) >= 10000u) {
            char audio_line[176];

            (void)snprintf(audio_line,
                           sizeof(audio_line),
                           "AUDIO P3/P4 hist=%lu overwrite=%lu ring_err=%lu pool_peak=%lu pool_fail=%lu queue_drop=%lu event=%lu copied=%lu",
                           (unsigned long)g_gateway_audio_ring_write_samples,
                           (unsigned long)g_gateway_audio_ring_overwrite_samples,
                           (unsigned long)g_gateway_audio_ring_write_failures,
                           (unsigned long)g_gateway_audio_pool_peak_used,
                           (unsigned long)g_gateway_audio_pool_alloc_failures,
                           (unsigned long)g_gateway_audio_dsp_queue_drops,
                           (unsigned long)g_gateway_audio_event_state,
                           (unsigned long)g_gateway_audio_event_copied_samples);
            console_write_line(audio_line);
            last_audio_stats_ms = now;
        }
        gateway_heartbeat(GATEWAY_HB_SUPERVISOR);
        vTaskDelay(pdMS_TO_TICKS(500u));
    }
}

/* 按当前构建配置创建业务任务并保存句柄。 */
/* 业务任务创建
 * 入口函数通过函数指针传入，栈大小按 word 配置。
 * 调度器从就绪任务中选取可运行任务。等待队列或通知时，任务可阻塞并让出 CPU。
 * 任务切回时从保存的执行位置继续，任务栈保存局部变量。
 */
static uint8_t gateway_create_task(TaskFunction_t function,
                                   const char *name,
                                   uint32_t stack_words,
                                   UBaseType_t priority,
                                   StackType_t *stack,
                                   StaticTask_t *tcb,
                                   TaskHandle_t *out_handle)
{
    TaskHandle_t handle = NULL;
#if GW_ALLOC_DYNAMIC
    (void)stack; (void)tcb;
    (void)xTaskCreate(function, name, stack_words, NULL, priority, &handle);
#else
    handle = xTaskCreateStatic(function, name, stack_words, NULL, priority, stack, tcb);
#endif

    if (handle == NULL) {
        g_gateway_rtos_create_failures++;
        return 0u;
    }
    g_gateway_rtos_task_count++;
    if (out_handle != NULL) {
        *out_handle = handle;
    }
    return 1u;
}

#ifdef GW_HEAP_BENCH
/* 运行隔离的堆分配实验负载并输出结果。 */
static void gateway_heap_bench_task(void *argument)
{
    (void)argument;
    /* Idle reclaims the deleted launcher stack before the heap is measured. */
    vTaskDelay(pdMS_TO_TICKS(50u));
    gw_heap_bench_run(s_console_uart);
    vPortMarkGatewayHeapRuntime();
    (void)xEventGroupSetBits(s_system_events, GATEWAY_EVT_START);
    vTaskDelete(NULL);
}
#endif

/* 创建运行资源与业务任务，成功后开放 START 屏障。 */
/* 网关运行资源初始化
 * 队列使用预留内存，任务按构建配置选择静态或动态创建。
 * 资源和任务创建成功后置位 START。
 */
void gw_gateway_app_run(I2C_HandleTypeDef *board_i2c,
                        UART_HandleTypeDef *console_uart,
                        UART_HandleTypeDef *esp_uart,
                        I2S_HandleTypeDef *audio_i2s)
{
    uint8_t create_ok = 1u;

    s_board_i2c = board_i2c;
    s_console_uart = console_uart;
    s_esp_uart = esp_uart;
    s_audio_i2s = audio_i2s;
    gw_runtime_stats_timer_init();

    /*
     * 此时八个业务任务尚未释放，USART1 没有并发访问者，可以直接输出检查点。
     * 它用于区分“未进入应用入口”和“UiMonitor 尚未获得调度”两类现场故障。
     */
    if (s_console_uart != NULL) {
        static const char init_line[] = "Gateway RTOS init\r\n";

        (void)HAL_UART_Transmit(s_console_uart,
                                (uint8_t *)init_line,
                                (uint16_t)(sizeof(init_line) - 1u),
                                200u);
    }

    s_system_events = xEventGroupCreateStatic(&s_system_events_storage);
    s_log_queue = xQueueCreateStatic(GATEWAY_LOG_QUEUE_LENGTH,
                                     sizeof(gateway_log_message_t),
                                     (uint8_t *)s_log_queue_storage,
                                     &s_log_queue_control);
    s_adxl_queue = xQueueCreateStatic(GATEWAY_ADXL_QUEUE_LENGTH,
                                      sizeof(gateway_adxl_message_t),
                                      (uint8_t *)s_adxl_queue_storage,
                                      &s_adxl_queue_control);
    s_dht_queue = xQueueCreateStatic(1u,
                                     sizeof(gateway_dht_message_t),
                                     (uint8_t *)s_dht_queue_storage,
                                     &s_dht_queue_control);
    /* 最新遥测快照
     * 深度为 1。ProcessTask 覆盖旧快照，NetworkTask 按自己的周期读取。
     */
    s_telemetry_queue = xQueueCreateStatic(1u,
                                           sizeof(gateway_telemetry_snapshot_t),
                                           (uint8_t *)s_telemetry_queue_storage,
                                           &s_telemetry_queue_control);
    /* 音频块交接
     * 队列元素是 PCM 块指针，入队只复制地址。
     * 实际数据由块池管理，归还前由当前所有者持有。
     */
    s_audio_block_queue = xQueueCreateStatic(GATEWAY_AUDIO_BLOCK_QUEUE_LENGTH,
                                             sizeof(audio_block_t *),
                                             (uint8_t *)s_audio_block_queue_storage,
                                             &s_audio_block_queue_control);
    s_audio_persist_queue = xQueueCreateStatic(1u,
                                               sizeof(audio_event_descriptor_t),
                                               (uint8_t *)s_audio_persist_queue_storage,
                                               &s_audio_persist_queue_control);
    s_audio_persist_result_queue = xQueueCreateStatic(1u,
                                                      sizeof(gw_status_t),
                                                      (uint8_t *)s_audio_persist_result_queue_storage,
                                                      &s_audio_persist_result_queue_control);
    s_audio_manual_persist_queue = xQueueCreateStatic(1u,
                                                      sizeof(audio_event_descriptor_t),
                                                      (uint8_t *)s_audio_manual_persist_queue_storage,
                                                      &s_audio_manual_persist_queue_control);
    s_audio_manual_persist_result_queue = xQueueCreateStatic(1u,
                                                             sizeof(gw_status_t),
                                                             (uint8_t *)s_audio_manual_persist_result_queue_storage,
                                                             &s_audio_manual_persist_result_queue_control);
    s_audio_manual_complete_queue = xQueueCreateStatic(1u,
                                                       sizeof(uint32_t),
                                                       (uint8_t *)s_audio_manual_complete_queue_storage,
                                                       &s_audio_manual_complete_queue_control);
    s_ota_request_queue = xQueueCreateStatic(GATEWAY_OTA_QUEUE_LENGTH,
                                             sizeof(gateway_ota_request_t),
                                             (uint8_t *)s_ota_request_queue_storage,
                                             &s_ota_request_queue_control);
    s_ota_response_queue = xQueueCreateStatic(GATEWAY_OTA_RESPONSE_QUEUE_LENGTH,
                                              sizeof(gateway_ota_response_t),
                                              (uint8_t *)s_ota_response_queue_storage,
                                              &s_ota_response_queue_control);
    s_v3_response_queue = xQueueCreateStatic(GATEWAY_OTA_RESPONSE_QUEUE_LENGTH,
                                             sizeof(gateway_ota_response_t),
                                             (uint8_t *)s_v3_response_queue_storage,
                                             &s_v3_response_queue_control);
    s_offline_request_queue = xQueueCreateStatic(
        GATEWAY_OFFLINE_QUEUE_LENGTH,
        sizeof(gateway_offline_request_t),
        (uint8_t *)s_offline_request_queue_storage,
        &s_offline_request_queue_control);
    s_can_queue = xQueueCreateStatic(GATEWAY_CAN_QUEUE_LENGTH,
                                     sizeof(gateway_can_message_t),
                                     (uint8_t *)s_can_queue_storage,
                                     &s_can_queue_control);
#if GW_AUDIO_FFT_ENABLE
    s_signal_audio_queue=xQueueCreateStatic(1u,sizeof(gw_audio_features_t),
        (uint8_t *)s_signal_audio_storage,&s_signal_audio_control);
    configASSERT(s_signal_audio_queue != NULL);
#endif
#if GW_AUDIO_FFT_ENABLE || GW_VIBRATION_FEATURE_ENABLE
    s_signal_window_queue=xQueueCreateStatic(1u,sizeof(gateway_signal_window_snapshot_t),
        (uint8_t *)s_signal_window_storage,&s_signal_window_control);
    configASSERT(s_signal_window_queue!=NULL);
#endif
#if GW_FUSION_DETECT_ENABLE
    s_calibration_queue=xQueueCreateStatic(1u,sizeof(gateway_calibration_request_t),
        (uint8_t *)s_calibration_storage,&s_calibration_control);
    configASSERT(s_calibration_queue!=NULL);
#if GW_FUSION_EVENT_ENABLE
    s_fusion_event_queue = xQueueCreateStatic(GATEWAY_FUSION_EVENT_DEPTH,
        sizeof(gateway_fusion_event_t), (uint8_t *)s_fusion_event_storage, &s_fusion_event_control);
    configASSERT(s_fusion_event_queue != NULL);
#endif
#endif
    audio_block_pool_init();

    /*
     * MQTT 下行解析器与主题在调度器启动前完成初始化：NetworkTask 第一次排空
     * 串口缓冲时它们必须已经就绪，否则会把开头的 URC 当成垃圾丢掉。
     */
    gw_mqtt_rx_init(&s_mqtt_rx, gateway_mqtt_rx_callback, NULL);
    (void)gateway_mqtt_topics_init();

    if ((s_system_events == NULL) || (s_log_queue == NULL) || (s_adxl_queue == NULL) ||
        (s_dht_queue == NULL) || (s_telemetry_queue == NULL) ||
        (s_audio_block_queue == NULL) || (s_audio_persist_queue == NULL) ||
        (s_audio_persist_result_queue == NULL) || (s_audio_manual_persist_queue == NULL) ||
        (s_audio_manual_persist_result_queue == NULL) ||
        (s_audio_manual_complete_queue == NULL) || (s_ota_request_queue == NULL) ||
        (s_ota_response_queue == NULL) || (s_v3_response_queue == NULL) ||
        (s_offline_request_queue == NULL) || (s_can_queue == NULL)) {
        g_gateway_rtos_create_failures++;
        create_ok = 0u;
    }

    if (create_ok != 0u) {
        create_ok &= gateway_create_task(gateway_audio_task,
                                         "AudioCapture",
                                         GATEWAY_STACK_AUDIO_WORDS,
                                         GATEWAY_TASK_PRIO_AUDIO,
#if GW_ALLOC_DYNAMIC
                                         NULL, NULL,
#else
                                         s_audio_task_stack,
                                         &s_audio_task_tcb,
#endif
                                         &s_task_handles[GATEWAY_HB_AUDIO]);
        create_ok &= gateway_create_task(gateway_supervisor_task,
                                         "Supervisor",
                                         GATEWAY_STACK_SUPERVISOR_WORDS,
                                         GATEWAY_TASK_PRIO_SUPERVISOR,
#if GW_ALLOC_DYNAMIC
                                         NULL, NULL,
#else
                                         s_supervisor_task_stack,
                                         &s_supervisor_task_tcb,
#endif
                                         &s_task_handles[GATEWAY_HB_SUPERVISOR]);
        create_ok &= gateway_create_task(gateway_sensor_task,
                                         "Sensor",
                                         GATEWAY_STACK_SENSOR_WORDS,
                                         GATEWAY_TASK_PRIO_SENSOR,
#if GW_ALLOC_DYNAMIC
                                         NULL, NULL,
#else
                                         s_sensor_task_stack,
                                         &s_sensor_task_tcb,
#endif
                                         &s_task_handles[GATEWAY_HB_SENSOR]);
        create_ok &= gateway_create_task(gateway_event_recorder_task,
                                         "EventRecorder",
                                         GATEWAY_STACK_EVENT_RECORDER_WORDS,
                                         GATEWAY_TASK_PRIO_EVENT_RECORDER,
#if GW_ALLOC_DYNAMIC
                                         NULL, NULL,
#else
                                         s_event_recorder_task_stack,
                                         &s_event_recorder_task_tcb,
#endif
                                         &s_task_handles[GATEWAY_HB_EVENT_RECORDER]);
        create_ok &= gateway_create_task(gateway_process_task,
                                         "DataProcess",
                                         GATEWAY_STACK_PROCESS_WORDS,
                                         GATEWAY_TASK_PRIO_PROCESS,
#if GW_ALLOC_DYNAMIC
                                         NULL, NULL,
#else
                                         s_process_task_stack,
                                         &s_process_task_tcb,
#endif
                                         &s_task_handles[GATEWAY_HB_PROCESS]);
        create_ok &= gateway_create_task(gateway_network_task,
                                         "Network",
                                         GATEWAY_STACK_NETWORK_WORDS,
                                         GATEWAY_TASK_PRIO_NETWORK,
#if GW_ALLOC_DYNAMIC
                                         NULL, NULL,
#else
                                         s_network_task_stack,
                                         &s_network_task_tcb,
#endif
                                         &s_task_handles[GATEWAY_HB_NETWORK]);
        create_ok &= gateway_create_task(gateway_storage_task,
                                         "StorageOTA",
                                         GATEWAY_STACK_STORAGE_WORDS,
                                         GATEWAY_TASK_PRIO_STORAGE,
#if GW_ALLOC_DYNAMIC
                                         NULL, NULL,
#else
                                         s_storage_task_stack,
                                         &s_storage_task_tcb,
#endif
                                         &s_task_handles[GATEWAY_HB_STORAGE]);
        create_ok &= gateway_create_task(gateway_ui_task,
                                         "UiMonitor",
                                         GATEWAY_STACK_UI_WORDS,
                                         GATEWAY_TASK_PRIO_UI,
#if GW_ALLOC_DYNAMIC
                                         NULL, NULL,
#else
                                         s_ui_task_stack,
                                         &s_ui_task_tcb,
#endif
                                         &s_task_handles[GATEWAY_HB_UI]);
    }

    if (create_ok == 0u) {
        static const char error_line[] = "RTOS object creation failed\r\n";
        char ab_fail_line[150];
        (void)snprintf(ab_fail_line, sizeof(ab_fail_line),
            "AB FAIL count=%lu failures=%lu free=%lu low=%lu\r\n",
            (unsigned long)g_gateway_rtos_task_count, (unsigned long)g_gateway_rtos_create_failures,
            (unsigned long)xPortGetFreeHeapSize(), (unsigned long)xPortGetMinimumEverFreeHeapSize());
        if (s_console_uart != NULL) (void)HAL_UART_Transmit(s_console_uart,
            (uint8_t *)ab_fail_line, (uint16_t)strlen(ab_fail_line), 200u);

        if (s_system_events != NULL) {
            (void)xEventGroupSetBits(s_system_events, GATEWAY_EVT_FATAL);
        }
        if (s_console_uart != NULL) {
            (void)HAL_UART_Transmit(s_console_uart,
                                    (uint8_t *)error_line,
                                    (uint16_t)(sizeof(error_line) - 1u),
                                    200u);
        }
        for (;;) {
            osDelay(1000u);
        }
    }

    if (s_console_uart != NULL) {
        static const char ready_line[] = "Gateway RTOS tasks=8 ready\r\n";

        (void)HAL_UART_Transmit(s_console_uart,
                                (uint8_t *)ready_line,
                                (uint16_t)(sizeof(ready_line) - 1u),
                                200u);
    }

    console_write_line("Gateway RTOS v" GW_FIRMWARE_VERSION " tasks created");
    console_write_watchdog_status("Watchdog reset", GW_OK);
#ifdef GW_HEAP_BENCH
    if (xTaskCreateStatic(gateway_heap_bench_task, "HeapBench", 1024u, NULL,
                          tskIDLE_PRIORITY + 1u, s_heap_bench_task_stack,
                          &s_heap_bench_task_tcb) == NULL) {
        for (;;) { osDelay(1000u); }
    }
#else
    vPortMarkGatewayHeapRuntime();
    (void)xEventGroupSetBits(s_system_events, GATEWAY_EVT_START);
#endif

    /* CubeMX defaultTask 仅作为启动器，业务任务创建成功后释放其动态栈和 TCB。 */
    vTaskDelete(NULL);
}

/* 在 FreeRTOS 检测到栈溢出时记录任务并进入故障路径。 */
void vApplicationStackOverflowHook(TaskHandle_t task, char *task_name)
{
    (void)task;
    (void)task_name;
    gw_gateway_emergency_write("FAULT RTOS STACK OVERFLOW\r\n");
    g_gateway_rtos_stale_mask = 0xFFFFFFFFu;
    taskDISABLE_INTERRUPTS();
    for (;;) {
    }
}

