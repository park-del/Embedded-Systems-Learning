#include "audio_upload_window.h"

#include <string.h>

/* 按分包序号读取 ACK 位图。 */
static uint8_t bit_get(const uint8_t *bits, uint16_t index)
{
    return (uint8_t)((bits[index >> 3u] >> (index & 7u)) & 1u);
}

/* 记录已确认的分包，允许窗口内乱序确认。 */
static void bit_set(uint8_t *bits, uint16_t index)
{
    bits[index >> 3u] = (uint8_t)(bits[index >> 3u] | (uint8_t)(1u << (index & 7u)));
}

/* 初始化录音上传窗口、ACK 超时和重试预算。调用方提供结构体。 */
int auw_init(auw_t *w, uint16_t total, uint8_t window,
             uint32_t ack_timeout_ms, uint8_t max_retry)
{
    if ((w == NULL) || (total == 0u) || (total > AUW_MAX_PACKETS) ||
        (window == 0u) || (window > AUW_MAX_WINDOW) || (ack_timeout_ms == 0u)) {
        return -1;
    }
    memset(w, 0, sizeof(*w));
    w->total = total;
    w->window = window;
    w->ack_timeout_ms = ack_timeout_ms;
    w->max_retry = max_retry;
    return 0;
}

/* 用分包序号对窗口大小取模，复用固定的在途槽。 */
static auw_slot_t *slot_of(auw_t *w, uint16_t seq)
{
    return &w->slot[seq % w->window];
}

/* 优先返回需重发的包，窗口有空位时再返回新包。每轮至多返回一个动作。 */
/* 窗口边界与乱序 ACK
 * base 是最早未确认包号，next_new 是下一包首次发送的序号。
 * 若包 1 先确认，先置位其 ACK。包 0 确认后，窗口左沿才越过两包。
 */
auw_action_t auw_poll(auw_t *w, uint32_t now_ms)
{
    auw_action_t action = { AUW_ACT_NONE, 0u, 0u };
    uint16_t seq;

    if (w == NULL) {
        return action;
    }
    if (w->paused != 0u) {
        action.kind = AUW_ACT_PAUSE;
        return action;
    }
    if (w->base >= w->total) {
        action.kind = AUW_ACT_DONE;
        return action;
    }

    /* 优先检查最早的未确认包，避免窗口左沿被超时包持续阻塞。 */
    for (seq = w->base; seq < w->next_new; ++seq) {
        auw_slot_t *slot;

        if (bit_get(w->acked, seq) != 0u) {
            continue;
        }
        slot = slot_of(w, seq);
        if (slot->inflight == 0u) {
            /* auw_resume() 之后需要重新发送，不占用重试额度。 */
            slot->inflight = 1u;
            slot->sent_ms = now_ms;
            w->stats.resent++;
            action.kind = AUW_ACT_RESEND;
            action.packet_seq = seq;
            action.retry = slot->retries;
            return action;
        }
        if ((uint32_t)(now_ms - slot->sent_ms) >= w->ack_timeout_ms) {
            if (slot->retries >= w->max_retry) {
                w->paused = 1u;
                action.kind = AUW_ACT_PAUSE;
                action.packet_seq = seq;
                action.retry = slot->retries;
                return action;
            }
            slot->retries++;
            slot->sent_ms = now_ms;
            w->stats.resent++;
            action.kind = AUW_ACT_RESEND;
            action.packet_seq = seq;
            action.retry = slot->retries;
            return action;
        }
    }

    if ((w->next_new < w->total) &&
        ((uint16_t)(w->next_new - w->base) < (uint16_t)w->window)) {
        auw_slot_t *slot;

        seq = w->next_new++;
        slot = slot_of(w, seq);
        slot->inflight = 1u;
        slot->retries = 0u;
        slot->sent_ms = now_ms;
        w->stats.sent_new++;
        action.kind = AUW_ACT_SEND_NEW;
        action.packet_seq = seq;
        return action;
    }
    return action;
}

/* 记录新 ACK，只在窗口头连续确认时推进发送边界。 */
int auw_on_ack(auw_t *w, uint16_t packet_seq)
{
    if (w == NULL) {
        return -1;
    }
    if ((packet_seq >= w->total) || (packet_seq >= w->next_new)) {
        w->stats.bad_acks++;
        return -1;
    }
    if (bit_get(w->acked, packet_seq) != 0u) {
        w->stats.dup_acks++;
        return 0;
    }
    bit_set(w->acked, packet_seq);
    slot_of(w, packet_seq)->inflight = 0u;
    w->stats.acks++;
    /* 窗口左沿只跨过连续确认的包，乱序 ACK 先留在位图。 */
    while ((w->base < w->total) && (bit_get(w->acked, w->base) != 0u)) {
        w->base++;
    }
    return 1;
}

/* 保留 ACK 位图，将未确认包置为待重发并清零重试计数。 */
void auw_resume(auw_t *w)
{
    uint16_t seq;

    if (w == NULL) {
        return;
    }
    w->paused = 0u;
    for (seq = w->base; seq < w->next_new; ++seq) {
        if (bit_get(w->acked, seq) == 0u) {
            auw_slot_t *slot = slot_of(w, seq);

            slot->inflight = 0u;
            slot->retries = 0u;
        }
    }
}

/* 统计已发出且未确认的包，含恢复后待重发的包。 */
uint16_t auw_inflight(const auw_t *w)
{
    uint16_t seq;
    uint16_t count = 0u;

    if (w == NULL) {
        return 0u;
    }
    for (seq = w->base; seq < w->next_new; ++seq) {
        if (bit_get(w->acked, seq) == 0u) {
            count++;
        }
    }
    return count;
}

/* 扫描有效包号范围内的 ACK 位图，返回已确认总数。 */
uint16_t auw_acked_count(const auw_t *w)
{
    uint16_t seq;
    uint16_t count = 0u;

    if (w == NULL) {
        return 0u;
    }
    for (seq = 0u; seq < w->total; ++seq) {
        count = (uint16_t)(count + bit_get(w->acked, seq));
    }
    return count;
}
