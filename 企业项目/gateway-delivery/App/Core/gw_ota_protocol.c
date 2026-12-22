/**
 ******************************************************************************
 * @file    gw_ota_protocol.c
 * @brief   OTA 控制协议编解码
 * @details 编码或解析清单、分块、应答和状态载荷，检查字段范围与帧校验。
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
#include "gw_ota_protocol.h"

#include "gw_crc.h"

#include <string.h>

/* OTA V1 帧显式序列化；多字节字段按大端编码。
 * 解码先校验长度与 CRC，再向调用方暴露字段。
 */

static void put_be16(uint8_t *buffer, uint32_t offset, uint16_t value)
{
    buffer[offset] = (uint8_t)((value >> 8u) & 0xFFu);
    buffer[offset + 1u] = (uint8_t)(value & 0xFFu);
}

/* 按大端字节序写入 32 位字段。 */
static void put_be32(uint8_t *buffer, uint32_t offset, uint32_t value)
{
    buffer[offset] = (uint8_t)((value >> 24u) & 0xFFu);
    buffer[offset + 1u] = (uint8_t)((value >> 16u) & 0xFFu);
    buffer[offset + 2u] = (uint8_t)((value >> 8u) & 0xFFu);
    buffer[offset + 3u] = (uint8_t)(value & 0xFFu);
}

/* 按大端字节序读取 16 位字段。 */
static uint16_t get_be16(const uint8_t *buffer, uint32_t offset)
{
    return (uint16_t)(((uint16_t)buffer[offset] << 8u) | (uint16_t)buffer[offset + 1u]);
}

/* 按大端字节序读取 32 位字段。 */
static uint32_t get_be32(const uint8_t *buffer, uint32_t offset)
{
    return ((uint32_t)buffer[offset] << 24u) |
           ((uint32_t)buffer[offset + 1u] << 16u) |
           ((uint32_t)buffer[offset + 2u] << 8u) |
           ((uint32_t)buffer[offset + 3u]);
}

/* 向上取整计算分块数量。 */
static uint32_t ceil_div_u32(uint32_t numerator, uint32_t denominator)
{
    return (numerator + denominator - 1u) / denominator;
}

/* 判断命令是否属于独立 OTA 协议的命令集合。 */
uint8_t gw_ota_command_is_valid(uint8_t type)
{
    switch (type) {
    case GW_OTA_CMD_START:
    case GW_OTA_CMD_DATA:
    case GW_OTA_CMD_FINISH:
    case GW_OTA_CMD_CANCEL:
    case GW_OTA_CMD_QUERY:
    case GW_OTA_CMD_INSTALL:
    case GW_OTA_CMD_ACK:
    case GW_OTA_CMD_STATUS:
    case GW_OTA_CMD_BOOT_CONFIRM:
        return 1u;
    default:
        return 0u;
    }
}

/* 检查 OTA 帧头、长度和 CRC，解析命令与载荷。 */
gw_status_t gw_ota_protocol_decode(const uint8_t *buffer, size_t length, gw_ota_frame_t *frame)
{
    uint16_t payload_length;
    uint32_t expected_crc;
    uint32_t actual_crc;

    if ((buffer == 0) || (frame == 0)) {
        return GW_ERR_INVALID_ARG;
    }
    if (length < (size_t)GW_OTA_FRAME_OVERHEAD) {
        return GW_ERR_INVALID_ARG;
    }
    if (length > (size_t)GW_OTA_PROTOCOL_MAX_FRAME) {
        return GW_ERR_OVERFLOW;
    }
    if ((buffer[0] != GW_OTA_FRAME_MAGIC_0) || (buffer[1] != GW_OTA_FRAME_MAGIC_1)) {
        return GW_ERR_INVALID_ARG;
    }
    if (buffer[2] != GW_OTA_PROTOCOL_VERSION) {
        return GW_ERR_UNSUPPORTED;
    }
    if (gw_ota_command_is_valid(buffer[3]) == 0u) {
        return GW_ERR_UNSUPPORTED;
    }

    payload_length = get_be16(buffer, 16u);
    if ((size_t)payload_length > (size_t)GW_OTA_PROTOCOL_MAX_PAYLOAD) {
        return GW_ERR_OVERFLOW;
    }
    /* 真实字节长度必须与字段自洽，防止长度伪造导致的越界读取。 */
    if ((size_t)GW_OTA_FRAME_OVERHEAD + (size_t)payload_length != length) {
        return GW_ERR_INVALID_ARG;
    }

    expected_crc = get_be32(buffer, (uint32_t)(length - 4u));
    actual_crc = gw_crc32(buffer, length - 4u);
    if (expected_crc != actual_crc) {
        return GW_ERR_CRC;
    }

    frame->type = buffer[3];
    frame->transfer_id = get_be32(buffer, 4u);
    frame->seq = get_be32(buffer, 8u);
    frame->offset = get_be32(buffer, 12u);
    frame->payload_length = payload_length;
    frame->payload = (payload_length == 0u) ? (const uint8_t *)0 : &buffer[GW_OTA_FRAME_HEADER_SIZE];
    return GW_OK;
}

/* 组装独立 OTA 帧，写入长度和 CRC。 */
gw_status_t gw_ota_protocol_encode(uint8_t type,
                                   uint32_t transfer_id,
                                   uint32_t seq,
                                   uint32_t offset,
                                   const uint8_t *payload,
                                   uint16_t payload_length,
                                   uint8_t *output,
                                   size_t output_capacity,
                                   size_t *output_length)
{
    size_t total_length;
    uint32_t crc;

    if ((output == 0) || (output_length == 0)) {
        return GW_ERR_INVALID_ARG;
    }
    if (gw_ota_command_is_valid(type) == 0u) {
        return GW_ERR_UNSUPPORTED;
    }
    if (payload_length > GW_OTA_PROTOCOL_MAX_PAYLOAD) {
        return GW_ERR_OVERFLOW;
    }
    if ((payload == 0) && (payload_length != 0u)) {
        return GW_ERR_INVALID_ARG;
    }

    total_length = (size_t)GW_OTA_FRAME_OVERHEAD + (size_t)payload_length;
    if (output_capacity < total_length) {
        return GW_ERR_OVERFLOW;
    }

    output[0] = GW_OTA_FRAME_MAGIC_0;
    output[1] = GW_OTA_FRAME_MAGIC_1;
    output[2] = GW_OTA_PROTOCOL_VERSION;
    output[3] = type;
    put_be32(output, 4u, transfer_id);
    put_be32(output, 8u, seq);
    put_be32(output, 12u, offset);
    put_be16(output, 16u, payload_length);
    if (payload_length != 0u) {
        (void)memcpy(&output[GW_OTA_FRAME_HEADER_SIZE], payload, payload_length);
    }

    crc = gw_crc32(output, total_length - 4u);
    put_be32(output, (uint32_t)(total_length - 4u), crc);

    *output_length = total_length;
    return GW_OK;
}

/* 将固件清单转换为 OTA 协议载荷。 */
gw_status_t gw_ota_manifest_encode(const gw_ota_manifest_t *manifest,
                                   uint8_t *output,
                                   size_t capacity,
                                   uint16_t *output_length)
{
    if ((manifest == 0) || (output == 0) || (output_length == 0)) {
        return GW_ERR_INVALID_ARG;
    }
    if (capacity < (size_t)GW_OTA_MANIFEST_PAYLOAD_SIZE) {
        return GW_ERR_OVERFLOW;
    }

    (void)memset(output, 0, GW_OTA_MANIFEST_PAYLOAD_SIZE);
    for (uint32_t i = 0u; i < GW_OTA_DEVICE_MODEL_SIZE; ++i) {
        output[i] = (uint8_t)manifest->device_model[i];
    }
    for (uint32_t i = 0u; i < GW_OTA_VERSION_SIZE; ++i) {
        output[16u + i] = manifest->version[i];
    }
    put_be32(output, 20u, manifest->firmware_size);
    put_be16(output, 24u, manifest->chunk_size);
    put_be32(output, 26u, manifest->total_chunks);
    for (uint32_t i = 0u; i < 32u; ++i) {
        output[30u + i] = manifest->firmware_sha256[i];
    }
    put_be32(output, 62u, manifest->firmware_crc32);

    *output_length = GW_OTA_MANIFEST_PAYLOAD_SIZE;
    return GW_OK;
}

/* 核对载荷格式并解析固件清单。 */
gw_status_t gw_ota_manifest_decode(const uint8_t *payload, uint16_t length, gw_ota_manifest_t *manifest)
{
    if ((payload == 0) || (manifest == 0)) {
        return GW_ERR_INVALID_ARG;
    }
    if (length != GW_OTA_MANIFEST_PAYLOAD_SIZE) {
        return GW_ERR_INVALID_ARG;
    }

    (void)memset(manifest, 0, sizeof(*manifest));
    for (uint32_t i = 0u; i < GW_OTA_DEVICE_MODEL_SIZE; ++i) {
        manifest->device_model[i] = (char)payload[i];
    }
    manifest->device_model[GW_OTA_DEVICE_MODEL_SIZE - 1u] = '\0';
    for (uint32_t i = 0u; i < GW_OTA_VERSION_SIZE; ++i) {
        manifest->version[i] = payload[16u + i];
    }
    manifest->firmware_size = get_be32(payload, 20u);
    manifest->chunk_size = get_be16(payload, 24u);
    manifest->total_chunks = get_be32(payload, 26u);
    for (uint32_t i = 0u; i < 32u; ++i) {
        manifest->firmware_sha256[i] = payload[30u + i];
    }
    manifest->firmware_crc32 = get_be32(payload, 62u);
    return GW_OK;
}

/* 检查升级清单中的镜像大小、分块参数及适用约束。 */
gw_status_t gw_ota_manifest_validate(const gw_ota_manifest_t *manifest,
                                     const char *expected_device_model)
{
    if (manifest == 0) {
        return GW_ERR_INVALID_ARG;
    }
    if ((manifest->firmware_size < GW_OTA_MIN_FIRMWARE_SIZE) ||
        (manifest->firmware_size > GW_OTA_MAX_FIRMWARE_SIZE)) {
        return GW_ERR_OVERFLOW;
    }
    if ((manifest->chunk_size < GW_OTA_MIN_CHUNK_SIZE) ||
        (manifest->chunk_size > GW_OTA_MAX_CHUNK_SIZE)) {
        return GW_ERR_OVERFLOW;
    }
    if (manifest->total_chunks !=
        ceil_div_u32(manifest->firmware_size, (uint32_t)manifest->chunk_size)) {
        return GW_ERR_INVALID_ARG;
    }
    /* 型号必须在本字段内以 NUL 结尾，否则无法安全比较，直接判为非法。 */
    if (manifest->device_model[0] == '\0') {
        return GW_ERR_INVALID_ARG;
    }
    if (memchr(manifest->device_model, '\0', GW_OTA_DEVICE_MODEL_SIZE) == 0) {
        return GW_ERR_INVALID_ARG;
    }
    if (expected_device_model != 0) {
        if (strncmp(manifest->device_model, expected_device_model, GW_OTA_DEVICE_MODEL_SIZE - 1u) != 0) {
            return GW_ERR_UNSUPPORTED;
        }
    }
    return GW_OK;
}

/* 将OTA 应答转换为 OTA 协议载荷。 */
gw_status_t gw_ota_ack_encode(const gw_ota_ack_t *ack,
                              uint8_t *output,
                              size_t capacity,
                              uint16_t *output_length)
{
    if ((ack == 0) || (output == 0) || (output_length == 0)) {
        return GW_ERR_INVALID_ARG;
    }
    if (capacity < (size_t)GW_OTA_ACK_PAYLOAD_SIZE) {
        return GW_ERR_OVERFLOW;
    }

    put_be32(output, 0u, ack->transfer_id);
    put_be32(output, 4u, ack->acked_seq);
    put_be32(output, 8u, ack->next_expected_seq);
    put_be32(output, 12u, ack->committed_offset);
    output[16] = ack->result_code;

    *output_length = GW_OTA_ACK_PAYLOAD_SIZE;
    return GW_OK;
}

/* 核对载荷格式并解析OTA 应答。 */
gw_status_t gw_ota_ack_decode(const uint8_t *payload, uint16_t length, gw_ota_ack_t *ack)
{
    if ((payload == 0) || (ack == 0)) {
        return GW_ERR_INVALID_ARG;
    }
    if (length != GW_OTA_ACK_PAYLOAD_SIZE) {
        return GW_ERR_INVALID_ARG;
    }

    ack->transfer_id = get_be32(payload, 0u);
    ack->acked_seq = get_be32(payload, 4u);
    ack->next_expected_seq = get_be32(payload, 8u);
    ack->committed_offset = get_be32(payload, 12u);
    ack->result_code = payload[16];
    return GW_OK;
}

/* 将OTA 状态转换为 OTA 协议载荷。 */
gw_status_t gw_ota_status_encode(const gw_ota_status_t *status,
                                 uint8_t *output,
                                 size_t capacity,
                                 uint16_t *output_length)
{
    if ((status == 0) || (output == 0) || (output_length == 0)) {
        return GW_ERR_INVALID_ARG;
    }
    if (capacity < (size_t)GW_OTA_STATUS_PAYLOAD_SIZE) {
        return GW_ERR_OVERFLOW;
    }

    put_be32(output, 0u, status->transfer_id);
    output[4] = status->phase;
    output[5] = status->result_code;
    put_be32(output, 6u, status->committed_offset);
    put_be32(output, 10u, status->firmware_size);
    put_be32(output, 14u, status->image_version);

    *output_length = GW_OTA_STATUS_PAYLOAD_SIZE;
    return GW_OK;
}

/* 核对载荷格式并解析OTA 状态。 */
gw_status_t gw_ota_status_decode(const uint8_t *payload, uint16_t length, gw_ota_status_t *status)
{
    if ((payload == 0) || (status == 0)) {
        return GW_ERR_INVALID_ARG;
    }
    if (length != GW_OTA_STATUS_PAYLOAD_SIZE) {
        return GW_ERR_INVALID_ARG;
    }

    status->transfer_id = get_be32(payload, 0u);
    status->phase = payload[4];
    status->result_code = payload[5];
    status->committed_offset = get_be32(payload, 6u);
    status->firmware_size = get_be32(payload, 10u);
    status->image_version = get_be32(payload, 14u);
    return GW_OK;
}

/* 将安装请求转换为 OTA 协议载荷。 */
gw_status_t gw_ota_install_request_encode(const gw_ota_install_request_t *request,
                                          uint8_t *output,
                                          size_t capacity,
                                          uint16_t *output_length)
{
    if ((request == 0) || (output == 0) || (output_length == 0)) {
        return GW_ERR_INVALID_ARG;
    }
    if (capacity < (size_t)GW_OTA_INSTALL_PAYLOAD_SIZE) {
        return GW_ERR_OVERFLOW;
    }

    put_be32(output, 0u, request->image_version);
    *output_length = GW_OTA_INSTALL_PAYLOAD_SIZE;
    return GW_OK;
}

/* 核对载荷格式并解析安装请求。 */
gw_status_t gw_ota_install_request_decode(const uint8_t *payload,
                                          uint16_t length,
                                          gw_ota_install_request_t *request)
{
    if ((payload == 0) || (request == 0)) {
        return GW_ERR_INVALID_ARG;
    }
    /* 长度必须严格相等：多一个字节就说明两端协议不一致，宁可拒绝。 */
    if (length != GW_OTA_INSTALL_PAYLOAD_SIZE) {
        return GW_ERR_INVALID_ARG;
    }

    request->image_version = get_be32(payload, 0u);
    return GW_OK;
}

/* 将启动确认转换为 OTA 协议载荷。 */
gw_status_t gw_ota_boot_confirm_encode(const gw_ota_boot_confirm_t *confirm,
                                       uint8_t *output,
                                       size_t capacity,
                                       uint16_t *output_length)
{
    if ((confirm == 0) || (output == 0) || (output_length == 0)) {
        return GW_ERR_INVALID_ARG;
    }
    if (capacity < (size_t)GW_OTA_BOOT_CONFIRM_PAYLOAD_SIZE) {
        return GW_ERR_OVERFLOW;
    }

    put_be32(output, 0u, confirm->image_version);
    output[4] = confirm->trial_attempts;
    *output_length = GW_OTA_BOOT_CONFIRM_PAYLOAD_SIZE;
    return GW_OK;
}

/* 核对载荷格式并解析启动确认。 */
gw_status_t gw_ota_boot_confirm_decode(const uint8_t *payload,
                                       uint16_t length,
                                       gw_ota_boot_confirm_t *confirm)
{
    if ((payload == 0) || (confirm == 0)) {
        return GW_ERR_INVALID_ARG;
    }
    if (length != GW_OTA_BOOT_CONFIRM_PAYLOAD_SIZE) {
        return GW_ERR_INVALID_ARG;
    }

    confirm->image_version = get_be32(payload, 0u);
    confirm->trial_attempts = payload[4];
    return GW_OK;
}
