#ifndef AUDIO_UPLOAD_WINDOW_H
#define AUDIO_UPLOAD_WINDOW_H

#include <stdint.h>

/*
 * 音频上传滑动窗口（纯逻辑，不含 HAL / FreeRTOS / 堆分配）。
 *
 * 作用：把"每包等业务 ACK 才发下一包"的停等，改成"窗口内连续发送，
 * 按包确认，按包超时重发"。window = 1 时行为等同现有停等，便于对照与回退。
 *
 * 调用约定（全部在同一任务内，通常是 NetworkTask，不要跨任务调用）：
 *   1. auw_init()   每次录音上传开始时调用一次；
 *   2. auw_poll()   循环调用，按返回的动作发送对应 packet_seq；
 *   3. auw_on_ack() 收到匹配 capture_id 的 0x8013 分包 ACK 时调用；
 *   4. DONE 后再发 0x800B（AUDIO_END），沿用现有结束确认流程；
 *   5. PAUSE 表示某包重试耗尽，Flash 记录保留，与现有"暂停待恢复"语义一致；
 *      连接恢复后可调用 auw_resume() 保留已确认位图继续，也可重新 auw_init() 从包 0 重放。
 *
 * 内存：位图 AUW_MAX_PACKETS/8 = 128 B + 槽位 16 * 8 B，全部在结构体内，无运行期 pvPortMalloc。
 * 时间：使用无符号差值比较，32 位毫秒计数回绕时仍然正确。
 */

#define AUW_MAX_PACKETS 1024u
#define AUW_MAX_WINDOW  16u

typedef enum {
    AUW_ACT_NONE = 0,   /* 暂时无事可做（窗口满且无超时） */
    AUW_ACT_SEND_NEW,   /* 发送从未发送过的 packet_seq */
    AUW_ACT_RESEND,     /* 重发 packet_seq，沿用原 Sequence 并置 RETRANSMIT */
    AUW_ACT_DONE,       /* 全部包已确认，可以发 AUDIO_END */
    AUW_ACT_PAUSE       /* 某包重试耗尽，暂停；packet_seq 指出是哪一包 */
} auw_action_kind_t;

typedef struct {
    auw_action_kind_t kind;
    uint16_t packet_seq;
    uint8_t retry;      /* 该包已重发次数（SEND_NEW 为 0） */
} auw_action_t;

typedef struct {
    uint32_t sent_new;
    uint32_t resent;
    uint32_t acks;
    uint32_t dup_acks;
    uint32_t bad_acks;
} auw_stats_t;

typedef struct {
    uint32_t sent_ms;
    uint8_t retries;
    uint8_t inflight;
} auw_slot_t;

typedef struct {
    uint16_t total;
    uint8_t window;
    uint8_t max_retry;
    uint8_t paused;
    uint32_t ack_timeout_ms;
    uint16_t base;       /* 最小未确认包号 */
    uint16_t next_new;   /* 下一个从未发送的包号 */
    uint8_t acked[AUW_MAX_PACKETS / 8u];
    auw_slot_t slot[AUW_MAX_WINDOW];   /* 下标 = packet_seq % window */
    auw_stats_t stats;
} auw_t;

/* 参数非法返回 -1。window 取 1..AUW_MAX_WINDOW，total 取 1..AUW_MAX_PACKETS。 */
int auw_init(auw_t *w, uint16_t total, uint8_t window,
             uint32_t ack_timeout_ms, uint8_t max_retry);

/* 优先返回需重发的包，窗口有空位时再返回新包。每轮至多返回一个动作。 */
auw_action_t auw_poll(auw_t *w, uint32_t now_ms);

/* 返回 1：新确认；0：重复确认；-1：包号越界或对应包从未发送（忽略，不推进）。 */
int auw_on_ack(auw_t *w, uint16_t packet_seq);

/* 清除暂停和重试计数，保留已确认位图；未确认的包会被重新发送。 */
void auw_resume(auw_t *w);

/* 统计已发出且未确认的包，含恢复后待重发的包。 */
uint16_t auw_inflight(const auw_t *w);
/* 扫描有效包号范围内的 ACK 位图，返回已确认总数。 */
uint16_t auw_acked_count(const auw_t *w);

#endif
