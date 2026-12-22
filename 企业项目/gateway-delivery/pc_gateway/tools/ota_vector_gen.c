/**
 ******************************************************************************
 * @file    ota_vector_gen.c
 * @brief   OTA 测试向量生成
 * @details 调用项目编解码函数生成协议十六进制向量，供跨端检查使用。
 *          使用约束与原有说明：
 *          交叉验证向量生成器（临时工具，不属于产品代码）。
 *          直接编译设备侧 App/Core/gw_ota_protocol.c 与 gw_crc.c，把它们产生的字节
 *          打印成十六进制，作为 PC 侧 ota_protocol.py 的黄金向量。
 *          目的：让"两端逐字节一致"这件事有可执行的证据，而不是靠人眼比对字段表。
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

#include <stdio.h>
#include <string.h>

static void print_hex(const char *name, const uint8_t *data, size_t length)
{
    printf("%s=", name);
    for (size_t i = 0u; i < length; ++i) {
        printf("%02X", data[i]);
    }
    printf("\n");
}

int main(void)
{
    uint8_t buffer[GW_OTA_PROTOCOL_MAX_FRAME];
    uint8_t payload[GW_OTA_PROTOCOL_MAX_PAYLOAD];
    size_t frame_length = 0u;
    uint16_t payload_length = 0u;

    /* 1. CRC32 基准：空串与 "123456789"（CRC-32/ISO-HDLC 标准检查值）。 */
    printf("CRC32_EMPTY=%08X\n", (unsigned)gw_crc32("", 0u));
    printf("CRC32_123456789=%08X\n", (unsigned)gw_crc32("123456789", 9u));

    /* 2. 最小帧：START，无载荷，transfer_id/seq/offset 均为 0。 */
    (void)gw_ota_protocol_encode(GW_OTA_CMD_START, 0u, 0u, 0u, NULL, 0u,
                                 buffer, sizeof(buffer), &frame_length);
    print_hex("FRAME_START_EMPTY", buffer, frame_length);

    /* 3. 带已知载荷的 DATA 帧：offset 0x00000100、seq 3、transfer 0x11223344。 */
    for (uint32_t i = 0u; i < 8u; ++i) {
        payload[i] = (uint8_t)(0xA0u + i);
    }
    (void)gw_ota_protocol_encode(GW_OTA_CMD_DATA, 0x11223344u, 3u, 0x00000100u,
                                 payload, 8u, buffer, sizeof(buffer), &frame_length);
    print_hex("FRAME_DATA_8B", buffer, frame_length);

    /* 4. manifest：型号 STM32F407ZGT6（与 gw_config.h 的 GW_TARGET_MCU 一致）、
     *    版本 1.2.3.4、长度 0x1234、块 512。 */
    {
        gw_ota_manifest_t manifest;
        (void)memset(&manifest, 0, sizeof(manifest));
        (void)memcpy(manifest.device_model, "STM32F407ZGT6", 13u);
        manifest.version[0] = 1u;
        manifest.version[1] = 2u;
        manifest.version[2] = 3u;
        manifest.version[3] = 4u;
        manifest.firmware_size = 0x1234u;
        manifest.chunk_size = 512u;
        manifest.total_chunks = 10u;
        for (uint32_t i = 0u; i < 32u; ++i) {
            manifest.firmware_sha256[i] = (uint8_t)(0x10u + i);
        }
        manifest.firmware_crc32 = 0xDEADBEEFu;

        (void)gw_ota_manifest_encode(&manifest, payload, sizeof(payload), &payload_length);
        print_hex("MANIFEST", payload, payload_length);

        /* 回环解码：确认 C 侧自身也认这份编码。 */
        {
            gw_ota_manifest_t back;
            int ok = (gw_ota_manifest_decode(payload, payload_length, &back) == GW_OK) ? 1 : 0;
            ok = ok && (strcmp(back.device_model, "STM32F407ZGT6") == 0);
            ok = ok && (back.firmware_size == 0x1234u) && (back.chunk_size == 512u);
            ok = ok && (back.total_chunks == 10u) && (back.firmware_crc32 == 0xDEADBEEFu);
            printf("MANIFEST_LOOPBACK=%d\n", ok);
        }
    }

    /* 5. ACK：transfer 0x11223344、acked 2、next 3、committed 0x600、result OK。 */
    {
        gw_ota_ack_t ack;
        ack.transfer_id = 0x11223344u;
        ack.acked_seq = 2u;
        ack.next_expected_seq = 3u;
        ack.committed_offset = 0x00000600u;
        ack.result_code = GW_OTA_RESULT_OK;
        (void)gw_ota_ack_encode(&ack, payload, sizeof(payload), &payload_length);
        print_hex("ACK", payload, payload_length);
    }

    /* 6. STATUS：phase READY、result OK、committed 0x1234、size 0x1234、版本打包。 */
    {
        gw_ota_status_t status;
        status.transfer_id = 0x11223344u;
        status.phase = GW_OTA_PHASE_READY;
        status.result_code = GW_OTA_RESULT_OK;
        status.committed_offset = 0x00001234u;
        status.firmware_size = 0x00001234u;
        status.image_version = 0x01020304u;
        (void)gw_ota_status_encode(&status, payload, sizeof(payload), &payload_length);
        print_hex("STATUS", payload, payload_length);
    }

    /* 7. INSTALL：镜像版本 0x01020304。 */
    {
        gw_ota_install_request_t request;
        request.image_version = 0x01020304u;
        (void)gw_ota_install_request_encode(&request, payload, sizeof(payload), &payload_length);
        print_hex("INSTALL", payload, payload_length);
    }

    /* 8. BOOT_CONFIRM：版本 0x01020304、试运行 2 次。 */
    {
        gw_ota_boot_confirm_t confirm;
        confirm.image_version = 0x01020304u;
        confirm.trial_attempts = 2u;
        (void)gw_ota_boot_confirm_encode(&confirm, payload, sizeof(payload), &payload_length);
        print_hex("BOOT_CONFIRM", payload, payload_length);
    }

    /* 9. ACK 整帧（含帧头），用于验证 Python 侧组帧的 seq/offset 语义。 */
    {
        gw_ota_ack_t ack;
        ack.transfer_id = 0x11223344u;
        ack.acked_seq = 7u;
        ack.next_expected_seq = 8u;
        ack.committed_offset = 0x00000E00u;
        ack.result_code = GW_OTA_RESULT_DUPLICATE;
        (void)gw_ota_ack_encode(&ack, payload, sizeof(payload), &payload_length);
        (void)gw_ota_protocol_encode(GW_OTA_CMD_ACK, ack.transfer_id, ack.acked_seq,
                                     ack.committed_offset, payload, payload_length,
                                     buffer, sizeof(buffer), &frame_length);
        print_hex("FRAME_ACK", buffer, frame_length);
    }

    /* 10. NACK_BAD_FRAME 空 ACK（设备对坏帧的回包形态）。 */
    {
        gw_ota_ack_t ack;
        (void)memset(&ack, 0, sizeof(ack));
        ack.transfer_id = 0x11223344u;
        ack.result_code = GW_OTA_RESULT_NACK_BAD_FRAME;
        (void)gw_ota_ack_encode(&ack, payload, sizeof(payload), &payload_length);
        print_hex("ACK_REJECT", payload, payload_length);
    }

    return 0;
}
