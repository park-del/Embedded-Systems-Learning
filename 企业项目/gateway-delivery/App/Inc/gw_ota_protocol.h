/**
 ******************************************************************************
 * @file    gw_ota_protocol.h
 * @brief   OTA 控制协议编解码接口
 * @details 声明类型、参数及调用接口。编码或解析清单、分块、应答和状态载荷，检查字段范围与帧校验。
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
#ifndef GW_OTA_PROTOCOL_H
#define GW_OTA_PROTOCOL_H

/* OTA V1 二进制帧编解码；多字节字段为大端，不发送 C 结构体内存。
 * Magic(2) | Version(1) | Type(1) | TransferID(4) | Seq(4) |
 * Offset(4) | PayloadLength(2) | Payload(N) | CRC32(4)。
 * 固定开销 22 B；CRC32/IEEE 覆盖 Magic 至 Payload。
 */

#include "gw_error.h"

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** 帧头魔术字，固定 0xA5 0x5A（网络序）。 */
#define GW_OTA_FRAME_MAGIC_0 0xA5u
#define GW_OTA_FRAME_MAGIC_1 0x5Au
/** 帧格式版本。 */
#define GW_OTA_PROTOCOL_VERSION 0x01u
/** 帧头长度：2+1+1+4+4+4+2，载荷从该偏移开始。 */
#define GW_OTA_FRAME_HEADER_SIZE 18u
/** 固定开销：帧头 18 字节 + 末尾 CRC32 4 字节。 */
#define GW_OTA_FRAME_OVERHEAD 22u
/** 单帧有效载荷上限；实际协商块大小由 manifest.chunk_size 决定且不得大于此值。 */
#define GW_OTA_PROTOCOL_MAX_PAYLOAD 1024u
/** 单帧总长上限。 */
#define GW_OTA_PROTOCOL_MAX_FRAME (GW_OTA_FRAME_OVERHEAD + GW_OTA_PROTOCOL_MAX_PAYLOAD)

/** 设备型号字段长度（含结尾 NUL）。 */
#define GW_OTA_DEVICE_MODEL_SIZE 16u
/** 版本号字段长度：major/minor/patch/build。 */
#define GW_OTA_VERSION_SIZE 4u
/** OTA_START 有效载荷长度。 */
#define GW_OTA_MANIFEST_PAYLOAD_SIZE 66u
/** OTA_ACK 有效载荷长度。 */
#define GW_OTA_ACK_PAYLOAD_SIZE 17u
/** OTA_STATUS 有效载荷长度。 */
#define GW_OTA_STATUS_PAYLOAD_SIZE 18u
/**
 * OTA_INSTALL 请求有效载荷长度：仅携带期望安装的镜像版本号。
 *
 * 带上版本号是为了让设备能拒绝"安装一份已经过期的镜像"——元数据里可能还留着
 * 上一轮 DOWNLOAD_READY 的记录，服务器若串了会话就会把旧镜像刷上去。
 */
#define GW_OTA_INSTALL_PAYLOAD_SIZE 4u
/** OTA_BOOT_CONFIRM 有效载荷长度：镜像版本号 + 试运行次数。 */
#define GW_OTA_BOOT_CONFIRM_PAYLOAD_SIZE 5u

/** 固件最小长度：0 字节镜像没有意义。 */
#define GW_OTA_MIN_FIRMWARE_SIZE 1u
/** 固件最大长度：预留 64 KiB Bootloader 后 App 区为 960 KiB。 */
#define GW_OTA_MAX_FIRMWARE_SIZE 0x000F0000u
/** 允许协商的块大小范围。 */
#define GW_OTA_MIN_CHUNK_SIZE 1u
#define GW_OTA_MAX_CHUNK_SIZE GW_OTA_PROTOCOL_MAX_PAYLOAD

/**
 * @brief 消息类型码。
 *
 * 与设计书 4.2 一致，避开现有音频 JSON 命令路径，不与其冲突。
 */
typedef enum
{
    GW_OTA_CMD_START = 0x01,
    GW_OTA_CMD_DATA = 0x02,
    GW_OTA_CMD_FINISH = 0x03,
    GW_OTA_CMD_CANCEL = 0x04,
    GW_OTA_CMD_QUERY = 0x05,
    /** PC -> MCU：请求安装已下载完成的镜像（随后设备会置 INSTALL_PENDING 并复位）。 */
    GW_OTA_CMD_INSTALL = 0x06,
    GW_OTA_CMD_ACK = 0x81,
    GW_OTA_CMD_STATUS = 0x82,
    GW_OTA_CMD_BOOT_CONFIRM = 0x83
} gw_ota_command_t;

/**
 * @brief ACK/NACK 结果码。
 *
 * 语义见设计书 4.5：ACK_OK 表示块已写入暂存 Flash 且可信进度已提交，
 * 而不是"MOTT publish 成功"。
 */
typedef enum
{
    GW_OTA_RESULT_OK = 0,
    GW_OTA_RESULT_DUPLICATE = 1,
    GW_OTA_RESULT_NACK_CRC = 2,
    GW_OTA_RESULT_NACK_SEQUENCE = 3,
    GW_OTA_RESULT_NACK_FLASH = 4,
    GW_OTA_RESULT_NACK_BUSY = 5,
    GW_OTA_RESULT_NACK_SESSION = 6,
    GW_OTA_RESULT_NACK_RANGE = 7,
    GW_OTA_RESULT_NACK_METADATA = 8,
    GW_OTA_RESULT_NACK_HASH = 9,
    GW_OTA_RESULT_NACK_STATE = 10,
    GW_OTA_RESULT_NACK_BAD_FRAME = 11,
    /** 已提交块与重复到达的同序号块内容不一致。 */
    GW_OTA_RESULT_NACK_CONFLICT = 12
} gw_ota_result_code_t;

/* 上报 PC 的阶段枚举；与 ota_state_t 对应：RECEIVING/DOWNLOADING、
 * READY/DOWNLOAD_READY、INSTALLING/INSTALLING。
 */
typedef enum
{
    GW_OTA_PHASE_EMPTY = 0,
    GW_OTA_PHASE_RECEIVING = 1,
    GW_OTA_PHASE_PAUSED = 2,
    GW_OTA_PHASE_VERIFYING = 3,
    GW_OTA_PHASE_READY = 4,
    GW_OTA_PHASE_INSTALLING = 5,
    GW_OTA_PHASE_PENDING_CONFIRM = 6,
    GW_OTA_PHASE_CONFIRMED = 7,
    GW_OTA_PHASE_RECOVERING = 8,
    GW_OTA_PHASE_FAILED = 9
} gw_ota_phase_t;

/**
 * @brief 解码后的帧视图。
 *
 * payload 借用调用方的原始缓冲，本模块不复制数据；buffer 须在
 * 在 frame 使用期间保持有效。
 */
typedef struct
{
    uint8_t type;
    uint32_t transfer_id;
    uint32_t seq;
    uint32_t offset;
    uint16_t payload_length;
    const uint8_t *payload;
} gw_ota_frame_t;

/** OTA_START 元数据。 */
typedef struct
{
    char device_model[GW_OTA_DEVICE_MODEL_SIZE];
    uint8_t version[GW_OTA_VERSION_SIZE];
    uint32_t firmware_size;
    uint16_t chunk_size;
    uint32_t total_chunks;
    uint8_t firmware_sha256[32];
    uint32_t firmware_crc32;
} gw_ota_manifest_t;

/** MCU -> PC 业务确认。 */
typedef struct
{
    uint32_t transfer_id;
    uint32_t acked_seq;
    uint32_t next_expected_seq;
    uint32_t committed_offset;
    uint8_t result_code;
} gw_ota_ack_t;

/** MCU -> PC 状态上报。 */
typedef struct
{
    uint32_t transfer_id;
    uint8_t phase;
    uint8_t result_code;
    uint32_t committed_offset;
    uint32_t firmware_size;
    uint32_t image_version;
} gw_ota_status_t;

/** PC -> MCU 安装请求。 */
typedef struct
{
    uint32_t image_version;
} gw_ota_install_request_t;

/** MCU -> PC 试运行确认。 */
typedef struct
{
    uint32_t image_version;
    uint8_t trial_attempts;
} gw_ota_boot_confirm_t;

/** 判断类型码是否为已定义命令。 */
uint8_t gw_ota_command_is_valid(uint8_t type);

/* 解码前校验缓冲、Magic、版本、长度、Type 和 CRC32。
 * 失败返回对应错误码；失败时调用方不得读取 frame 字段。
 */
gw_status_t gw_ota_protocol_decode(const uint8_t *buffer, size_t length, gw_ota_frame_t *frame);

/**
 * @brief 编码一个 OTA 二进制帧。
 * @param output_length 成功时写入实际帧长度（不一定等于 output_capacity）。
 */
gw_status_t gw_ota_protocol_encode(uint8_t type,
                                   uint32_t transfer_id,
                                   uint32_t seq,
                                   uint32_t offset,
                                   const uint8_t *payload,
                                   uint16_t payload_length,
                                   uint8_t *output,
                                   size_t output_capacity,
                                   size_t *output_length);

/** 编码 OTA_START 有效载荷。 */
gw_status_t gw_ota_manifest_encode(const gw_ota_manifest_t *manifest,
                                   uint8_t *output,
                                   size_t capacity,
                                   uint16_t *output_length);
/** 解码 OTA_START 有效载荷；长度必须严格等于 GW_OTA_MANIFEST_PAYLOAD_SIZE。 */
gw_status_t gw_ota_manifest_decode(const uint8_t *payload, uint16_t length, gw_ota_manifest_t *manifest);

/**
 * @brief 校验 manifest 的字段范围与设备兼容性。
 * @param expected_device_model 本机期望型号；为 NULL 时跳过型号一致性检查。
 */
gw_status_t gw_ota_manifest_validate(const gw_ota_manifest_t *manifest,
                                     const char *expected_device_model);

/** 编码 OTA_ACK 有效载荷。 */
gw_status_t gw_ota_ack_encode(const gw_ota_ack_t *ack,
                              uint8_t *output,
                              size_t capacity,
                              uint16_t *output_length);
/** 解码 OTA_ACK 有效载荷。 */
gw_status_t gw_ota_ack_decode(const uint8_t *payload, uint16_t length, gw_ota_ack_t *ack);

/** 编码 OTA_STATUS 有效载荷。 */
gw_status_t gw_ota_status_encode(const gw_ota_status_t *status,
                                 uint8_t *output,
                                 size_t capacity,
                                 uint16_t *output_length);
/** 解码 OTA_STATUS 有效载荷。 */
gw_status_t gw_ota_status_decode(const uint8_t *payload, uint16_t length, gw_ota_status_t *status);

/** 编码 OTA_INSTALL 请求有效载荷；长度必须严格等于 GW_OTA_INSTALL_PAYLOAD_SIZE。 */
gw_status_t gw_ota_install_request_encode(const gw_ota_install_request_t *request,
                                          uint8_t *output,
                                          size_t capacity,
                                          uint16_t *output_length);
/** 解码 OTA_INSTALL 请求有效载荷。 */
gw_status_t gw_ota_install_request_decode(const uint8_t *payload,
                                          uint16_t length,
                                          gw_ota_install_request_t *request);

/** 编码 OTA_BOOT_CONFIRM 有效载荷。 */
gw_status_t gw_ota_boot_confirm_encode(const gw_ota_boot_confirm_t *confirm,
                                       uint8_t *output,
                                       size_t capacity,
                                       uint16_t *output_length);
/** 解码 OTA_BOOT_CONFIRM 有效载荷。 */
gw_status_t gw_ota_boot_confirm_decode(const uint8_t *payload,
                                       uint16_t length,
                                       gw_ota_boot_confirm_t *confirm);

#ifdef __cplusplus
}
#endif

#endif
