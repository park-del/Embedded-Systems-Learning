/**
 ******************************************************************************
 * @file    gw_config.h
 * @brief   网关编译期配置接口
 * @details 声明类型、参数及调用接口。集中定义设备身份、版本、网络和资源参数，声明配置来源类型。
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
#ifndef GW_CONFIG_H
#define GW_CONFIG_H

#ifndef GW_AUDIO_FFT_ENABLE
#define GW_AUDIO_FFT_ENABLE 1
#endif
#ifndef GW_AUDIO_FFT_INTERVAL_MS
#define GW_AUDIO_FFT_INTERVAL_MS 128u
#endif
#ifndef GW_FFT_WEB_STREAM_ENABLE
#define GW_FFT_WEB_STREAM_ENABLE 1
#endif
#ifndef GW_VIBRATION_FEATURE_ENABLE
#define GW_VIBRATION_FEATURE_ENABLE 1
#endif
#ifndef GW_FUSION_DETECT_ENABLE
#define GW_FUSION_DETECT_ENABLE 1
#endif
#ifndef GW_FUSION_EVENT_ENABLE
#define GW_FUSION_EVENT_ENABLE 0
#endif
#ifndef GW_FUSION_AUDIO_WEIGHT
#define GW_FUSION_AUDIO_WEIGHT 0.7f
#endif
#ifndef GW_FUSION_VIBRATION_WEIGHT
#define GW_FUSION_VIBRATION_WEIGHT 0.3f
#endif
#ifndef GW_FUSION_ALARM_SCORE
#define GW_FUSION_ALARM_SCORE 80.0f
#endif
#ifndef GW_FUSION_RECOVERY_SCORE
#define GW_FUSION_RECOVERY_SCORE 25.0f
#endif
#define GW_FUSION_RMS_WEIGHT 0.6f
#define GW_FUSION_POWER_EPSILON 1.0e-12f
#define GW_FUSION_SCORE_FULL_Z 6.0f
#define GW_FUSION_CHANNEL_HIT_SCORE 35.0f
#ifndef GW_FUSION_BASELINE_WINDOWS
#define GW_FUSION_BASELINE_WINDOWS 30u
#endif
#ifndef GW_FUSION_CONFIRM_WINDOWS
#define GW_FUSION_CONFIRM_WINDOWS 3u
#endif
#ifndef GW_FUSION_RECOVERY_WINDOWS
#define GW_FUSION_RECOVERY_WINDOWS 3u
#endif
#ifndef GW_SIGNAL_STREAM_PERIOD_MS
#define GW_SIGNAL_STREAM_PERIOD_MS 5000u
#endif
#if GW_FUSION_EVENT_ENABLE && !GW_FUSION_DETECT_ENABLE
#error Fusion events require the detector
#endif
#if GW_FUSION_DETECT_ENABLE && (!GW_AUDIO_FFT_ENABLE || !GW_VIBRATION_FEATURE_ENABLE)
#error "Fusion requires both audio FFT and vibration features"
#endif

/* 网关编译期配置及配置来源元数据。
 * 板卡、物料或测量值的来源由 gw_config_source_t 记录。
 */

#include <stdint.h>

/* 行内容未变时不刷屏；周期完整刷新保留面板显存重写机会。 */
#ifndef GW_OLED_DIRTY_REFRESH
#define GW_OLED_DIRTY_REFRESH 1
#endif
#if GW_OLED_DIRTY_REFRESH != 0 && GW_OLED_DIRTY_REFRESH != 1
#error "GW_OLED_DIRTY_REFRESH must be 0 or 1"
#endif
#ifndef GW_OLED_FULL_REFRESH_MS
#define GW_OLED_FULL_REFRESH_MS 15000u
#endif
#if GW_OLED_FULL_REFRESH_MS < 1000 || GW_OLED_FULL_REFRESH_MS > 60000
#error "GW_OLED_FULL_REFRESH_MS must be 1000..60000"
#endif




/* 1: NetworkTask 无接收数据时等待通知；0: 保留轮询，供同配置 A/B。 */
#ifndef GW_ESP_RX_BLOCKING_WAIT
#define GW_ESP_RX_BLOCKING_WAIT 1
#endif
#if GW_ESP_RX_BLOCKING_WAIT != 0 && GW_ESP_RX_BLOCKING_WAIT != 1
#error "GW_ESP_RX_BLOCKING_WAIT must be 0 or 1"
#endif



/* Audio upload remains stop-and-wait unless explicitly overridden at build time. */
#ifndef GW_AUDIO_UPLOAD_WINDOW
#define GW_AUDIO_UPLOAD_WINDOW 4u
#endif
#if GW_AUDIO_UPLOAD_WINDOW < 1 || GW_AUDIO_UPLOAD_WINDOW > 16
#error "GW_AUDIO_UPLOAD_WINDOW must be 1..16"
#endif

/* END includes server WAV validation and fsync; data packet ACK timeout remains 2000 ms. */
#ifndef GW_AUDIO_END_ACK_TIMEOUT_MS
#define GW_AUDIO_END_ACK_TIMEOUT_MS 30000u
#endif
#if GW_AUDIO_END_ACK_TIMEOUT_MS < 2000 || GW_AUDIO_END_ACK_TIMEOUT_MS > 120000
#error "GW_AUDIO_END_ACK_TIMEOUT_MS must be 2000..120000"
#endif

#define GW_PROJECT_NAME "stm32f407-industrial-gateway"
#define GW_TARGET_MCU "STM32F407ZGT6"
#define GW_DEVICE_ID "F407_1"
/* 编译期版本号统一供启动日志、遥测、V3 注册和 OTA 身份信息读取。 */
#define GW_VERSION_MAJOR 1
#define GW_VERSION_MINOR 6
#define GW_VERSION_PATCH 1
#define GW_VERSION_BUILD 0
#if GW_VERSION_MAJOR < 0 || GW_VERSION_MAJOR > 255 || GW_VERSION_MINOR < 0 || GW_VERSION_MINOR > 255 || GW_VERSION_PATCH < 0 || GW_VERSION_PATCH > 255 || GW_VERSION_BUILD < 0 || GW_VERSION_BUILD > 255
#error "Firmware version components must fit in one byte"
#endif
#define GW_VERSION_STRINGIFY_INNER(x) #x
#define GW_VERSION_STRINGIFY(x) GW_VERSION_STRINGIFY_INNER(x)
#if GW_VERSION_BUILD == 0
#define APP_FW_VERSION GW_VERSION_STRINGIFY(GW_VERSION_MAJOR) "." GW_VERSION_STRINGIFY(GW_VERSION_MINOR) "." GW_VERSION_STRINGIFY(GW_VERSION_PATCH)
#else
#define APP_FW_VERSION GW_VERSION_STRINGIFY(GW_VERSION_MAJOR) "." GW_VERSION_STRINGIFY(GW_VERSION_MINOR) "." GW_VERSION_STRINGIFY(GW_VERSION_PATCH) "." GW_VERSION_STRINGIFY(GW_VERSION_BUILD)
#endif
#define APP_FW_VERSION_PACKED (((uint32_t)GW_VERSION_MAJOR << 24) | ((uint32_t)GW_VERSION_MINOR << 16) | ((uint32_t)GW_VERSION_PATCH << 8) | (uint32_t)GW_VERSION_BUILD)
/* 兼容旧模块的宏名，值仍来自上面的编译期版本。 */
#define GW_FIRMWARE_VERSION APP_FW_VERSION
#define GW_FIRMWARE_VERSION_PACKED APP_FW_VERSION_PACKED

#define GW_INTERNAL_FLASH_BYTES (1024u * 1024u)
#define GW_SRAM_BYTES (128u * 1024u)
#define GW_CCMRAM_BYTES (64u * 1024u)

#define GW_LOG_LINE_MAX_BYTES 160u
#define GW_ASSERT_MESSAGE_MAX_BYTES 96u

/* 与 CubeMX/Core/Inc/FreeRTOSConfig.h 的 configTOTAL_HEAP_SIZE 保持一致。 */
#if GW_ALLOC_DYNAMIC
#define GW_FREERTOS_HEAP_BYTES (40u * 1024u)
#else
#define GW_FREERTOS_HEAP_BYTES (8u * 1024u)
#endif
#define GW_DEFAULT_QUEUE_LENGTH 16u

/* GW_WIFI_SSID/GW_WIFI_PASSWORD 配置 ESP8266 的现场 2.4GHz 网络。
 * GW_MQTT_HOST 指向 PC 平台的局域网 IPv4；当前为 192.168.1.100。
 * DHCP 地址变化后需同步修改 Broker 地址。
 */
#define GW_WIFI_SSID "YOUR_WIFI_SSID"
#define GW_WIFI_PASSWORD "YOUR_WIFI_PASSWORD"
#define GW_MQTT_HOST "192.168.1.100"
#define GW_MQTT_PORT 1883u
#define GW_MQTT_CLIENT_ID GW_DEVICE_ID
#define GW_MQTT_KEEPALIVE_SEC 60u
#define GW_MQTT_PUBLISH_PERIOD_MS 2000u
#define GW_MQTT_STATUS_PERIOD_MS 10000u

typedef enum
{
    /** 来源于用户需求或项目任务书。 */
    GW_CONFIG_SOURCE_USER_REQUEST = 0,
    /** 来源于当前维护的 CubeMX .ioc 文件。 */
    GW_CONFIG_SOURCE_CUBEMX_IOC = 1,
    /** 来源于板级原理图、IO 分配表或厂商手册。 */
    GW_CONFIG_SOURCE_BOARD_SCHEMATIC = 2,
    /** 来源于可重复的硬件或运行时测量。 */
    GW_CONFIG_SOURCE_MEASUREMENT = 3
} gw_config_source_t;

/**
 * @brief 描述一项可审计配置。
 *
 * 内存态配置记录，不定义 UART、MQTT 的线格式。
 * 外部传输须显式序列化，不依赖结构体布局。
 */
typedef struct
{
    const char *name;
    uint32_t value;
    gw_config_source_t source;
    const char *note;
} gw_config_item_t;

#endif

