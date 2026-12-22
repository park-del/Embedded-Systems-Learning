/*
 * 主机测试：audio_upload_window 的正确性断言 + 链路模拟。
 *
 * 模拟模型（单位 ms，离散时间，1 ms 步长）：
 *   设备侧：AT 发布是串行的，一次发送占用 t_tx（AT 握手 + 串口线路时间），期间不能发下一包；
 *   上行：发送完成后经 up 延迟到达后端；丢包按 loss_up 概率丢弃；
 *   后端：单工作线程 FIFO，每包服务 service（落盘等），完成后发 ACK；
 *   下行：ACK 经 down 延迟到设备；丢包按 loss_dn 概率丢弃。
 * 参数是假设值，用来比较不同瓶颈下窗口的收益，不是实机测量。
 */
#include "audio_upload_window.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

#define FIFO_SIZE 8192u

typedef struct { uint32_t due; uint16_t seq; } ev_t;
typedef struct { ev_t q[FIFO_SIZE]; unsigned head, tail; } fifo_t;

static void fifo_push(fifo_t *f, uint32_t due, uint16_t seq)
{
    f->q[f->tail % FIFO_SIZE].due = due;
    f->q[f->tail % FIFO_SIZE].seq = seq;
    f->tail++;
}
static int fifo_ready(const fifo_t *f, uint32_t now)
{
    return (f->head != f->tail) && (f->q[f->head % FIFO_SIZE].due <= now);
}
static ev_t fifo_pop(fifo_t *f) { return f->q[f->head++ % FIFO_SIZE]; }

static uint32_t rng_state = 2463534242u;
static uint32_t rng(void)
{
    rng_state ^= rng_state << 13u;
    rng_state ^= rng_state >> 17u;
    rng_state ^= rng_state << 5u;
    return rng_state;
}
static int lost(uint32_t basis_points) { return (rng() % 10000u) < basis_points; }

typedef struct {
    const char *name;
    uint8_t window;
    uint32_t t_tx, up, service, down;
    uint32_t loss_up_bp, loss_dn_bp;
    uint32_t timeout_ms;
} scn_t;

typedef struct {
    uint32_t total_ms;
    uint32_t sent_new, resent, dup_acks;
    uint32_t pauses;     /* 重试耗尽暂停的次数；模拟器在暂停 5 s 后调用 auw_resume() 续传 */
    int all_received;
} res_t;

static res_t run(const scn_t *s, uint16_t total)
{
    static fifo_t to_be, to_dev;
    static uint8_t received[AUW_MAX_PACKETS];
    auw_t w;
    uint32_t now = 0u, tx_busy_until = 0u, backend_free = 0u;
    res_t r;
    uint16_t i;

    memset(&to_be, 0, sizeof(to_be));
    memset(&to_dev, 0, sizeof(to_dev));
    memset(received, 0, sizeof(received));
    memset(&r, 0, sizeof(r));
    assert(auw_init(&w, total, s->window, s->timeout_ms, 3u) == 0);

    while (now < 4000000u) {
        while (fifo_ready(&to_be, now)) {
            ev_t e = fifo_pop(&to_be);
            uint32_t start = (e.due > backend_free) ? e.due : backend_free;

            received[e.seq] = 1u;                 /* 幂等：重复到达只覆盖同一位置 */
            backend_free = start + s->service;
            if (!lost(s->loss_dn_bp)) {
                fifo_push(&to_dev, backend_free + s->down, e.seq);
            }
        }
        while (fifo_ready(&to_dev, now)) {
            ev_t e = fifo_pop(&to_dev);
            (void)auw_on_ack(&w, e.seq);
        }
        if (now >= tx_busy_until) {
            auw_action_t a = auw_poll(&w, now);

            if ((a.kind == AUW_ACT_SEND_NEW) || (a.kind == AUW_ACT_RESEND)) {
                tx_busy_until = now + s->t_tx;
                if (!lost(s->loss_up_bp)) {
                    fifo_push(&to_be, tx_busy_until + s->up, a.packet_seq);
                }
            } else if (a.kind == AUW_ACT_DONE) {
                break;
            } else if (a.kind == AUW_ACT_PAUSE) {
                /* 与现有系统一致：重试耗尽 -> 暂停并保留数据，连接恢复后继续。
                 * 这里假设 5 s 后恢复；已确认位图保留，只补发未确认的包。 */
                r.pauses++;
                assert(r.pauses < 200u);
                now += 5000u;
                auw_resume(&w);
            }
        }
        now++;
    }
    r.total_ms = now;
    r.sent_new = w.stats.sent_new;
    r.resent = w.stats.resent;
    r.dup_acks = w.stats.dup_acks;
    r.all_received = 1;
    for (i = 0u; i < total; ++i) {
        if (received[i] == 0u) { r.all_received = 0; }
    }
    return r;
}

static void unit_tests(void)
{
    auw_t w;
    auw_action_t a;
    int k;

    /* 参数校验 */
    assert(auw_init(&w, 0u, 4u, 2000u, 3u) == -1);
    assert(auw_init(&w, 10u, 0u, 2000u, 3u) == -1);
    assert(auw_init(&w, 10u, AUW_MAX_WINDOW + 1u, 2000u, 3u) == -1);
    assert(auw_init(&w, AUW_MAX_PACKETS + 1u, 4u, 2000u, 3u) == -1);
    assert(auw_init(&w, 10u, 4u, 0u, 3u) == -1);

    /* 窗口限制：只能连续发 window 个新包 */
    assert(auw_init(&w, 10u, 3u, 2000u, 3u) == 0);
    for (k = 0; k < 3; ++k) {
        a = auw_poll(&w, 0u);
        assert(a.kind == AUW_ACT_SEND_NEW && a.packet_seq == (uint16_t)k);
    }
    assert(auw_poll(&w, 1u).kind == AUW_ACT_NONE);
    assert(auw_inflight(&w) == 3u);

    /* 乱序确认：先确认 1，base 不动；确认 0 后 base 跳到 2 */
    assert(auw_on_ack(&w, 1u) == 1);
    assert(w.base == 0u);
    assert(auw_poll(&w, 2u).kind == AUW_ACT_NONE);     /* 0、2 仍在途，窗口仍满 */
    assert(auw_on_ack(&w, 0u) == 1);
    assert(w.base == 2u);
    assert(auw_on_ack(&w, 0u) == 0);                    /* 重复 ACK */
    assert(auw_on_ack(&w, 9u) == -1);                   /* 从未发送的包 */
    assert(auw_on_ack(&w, 500u) == -1);                 /* 越界 */
    a = auw_poll(&w, 3u);                               /* base 前进后窗口腾出空间 */
    assert(a.kind == AUW_ACT_SEND_NEW && a.packet_seq == 3u);

    /* 超时重发：最老未确认包先重发，沿用同一 packet_seq */
    assert(auw_init(&w, 5u, 2u, 1000u, 2u) == 0);
    assert(auw_poll(&w, 0u).kind == AUW_ACT_SEND_NEW);
    assert(auw_poll(&w, 0u).kind == AUW_ACT_SEND_NEW);
    assert(auw_poll(&w, 999u).kind == AUW_ACT_NONE);
    a = auw_poll(&w, 1000u);
    assert(a.kind == AUW_ACT_RESEND && a.packet_seq == 0u && a.retry == 1u);
    a = auw_poll(&w, 1000u);
    assert(a.kind == AUW_ACT_RESEND && a.packet_seq == 1u && a.retry == 1u);

    /* 重试耗尽 -> PAUSE，且保持粘滞；resume 后保留已确认位图并重发未确认包 */
    assert(auw_on_ack(&w, 1u) == 1);
    assert(auw_poll(&w, 2000u).kind == AUW_ACT_RESEND);  /* 0 的第 2 次重发 */
    a = auw_poll(&w, 3000u);
    assert(a.kind == AUW_ACT_PAUSE && a.packet_seq == 0u);
    assert(auw_poll(&w, 3001u).kind == AUW_ACT_PAUSE);
    auw_resume(&w);
    a = auw_poll(&w, 3002u);
    assert(a.kind == AUW_ACT_RESEND && a.packet_seq == 0u && a.retry == 0u);
    assert(auw_acked_count(&w) == 1u);                   /* 包 1 仍记为已确认 */

    /* 32 位毫秒回绕：now 回绕后差值仍然正确 */
    assert(auw_init(&w, 3u, 1u, 1000u, 3u) == 0);
    assert(auw_poll(&w, 0xFFFFFF00u).kind == AUW_ACT_SEND_NEW);
    assert(auw_poll(&w, 0xFFFFFF00u + 999u).kind == AUW_ACT_NONE);
    assert(auw_poll(&w, 0xFFFFFF00u + 1000u).kind == AUW_ACT_RESEND);

    /* window=1 等价停等：未确认前不会发第二包 */
    assert(auw_init(&w, 3u, 1u, 2000u, 3u) == 0);
    assert(auw_poll(&w, 0u).kind == AUW_ACT_SEND_NEW);
    assert(auw_poll(&w, 10u).kind == AUW_ACT_NONE);
    assert(auw_on_ack(&w, 0u) == 1);
    a = auw_poll(&w, 11u);
    assert(a.kind == AUW_ACT_SEND_NEW && a.packet_seq == 1u);

    /* 全部确认 -> DONE */
    assert(auw_on_ack(&w, 1u) == 1);
    assert(auw_poll(&w, 12u).kind == AUW_ACT_SEND_NEW);
    assert(auw_on_ack(&w, 2u) == 1);
    assert(auw_poll(&w, 13u).kind == AUW_ACT_DONE);

    printf("单元断言全部通过\n");
}

static void print_row(const scn_t *s, uint16_t total)
{
    res_t r = run(s, total);

    printf("  %-36s W=%-2u 丢包%2u%%/%2u%% RTO=%4u  用时 %6.1f s  重发 %-4u 暂停 %-2u %s\n",
           s->name, s->window, (unsigned)(s->loss_up_bp / 100u),
           (unsigned)(s->loss_dn_bp / 100u), (unsigned)s->timeout_ms,
           (double)r.total_ms / 1000.0, (unsigned)r.resent, (unsigned)r.pauses,
           r.all_received ? "数据齐全" : "数据缺失!");
    assert(r.all_received != 0);
}

int main(void)
{
    const uint16_t total = 800u;
    /* 校准：window=1 时每包 = t_tx + up + service + down = 347 ms，对应实测 800 包约 278 s */
    const scn_t latency_dom[] = {  /* 瓶颈在应答路径延迟（Broker/下行/任务轮询），后端本身很快 */
        { "A 延迟主导 停等(现状)",           1u, 80u, 40u, 10u, 217u,    0u,    0u, 2000u },
        { "A 延迟主导 窗口",                 4u, 80u, 40u, 10u, 217u,    0u,    0u, 2000u },
        { "A 延迟主导 窗口",                 8u, 80u, 40u, 10u, 217u,    0u,    0u, 2000u },
        { "A 延迟主导 窗口",                16u, 80u, 40u, 10u, 217u,    0u,    0u, 2000u },
        { "A 停等 3%丢包 (现状)",            1u, 80u, 40u, 10u, 217u,  300u,  300u, 2000u },
        { "A 窗口 3%丢包 固定RTO 2 s",       8u, 80u, 40u, 10u, 217u,  300u,  300u, 2000u },
        { "A 窗口 3%丢包 RTO 800 ms",        8u, 80u, 40u, 10u, 217u,  300u,  300u,  800u },
    };
    const scn_t backend_dom[] = {  /* 瓶颈在后端逐包落盘（fsync + 原子替换） */
        { "B 后端主导 停等(现状)",           1u, 80u, 40u, 160u, 67u,    0u,    0u, 2000u },
        { "B 只开窗口",                      8u, 80u, 40u, 160u, 67u,    0u,    0u, 2000u },
        { "B 只开窗口",                     16u, 80u, 40u, 160u, 67u,    0u,    0u, 2000u },
        { "B 只开窗口 + RTO 800 ms(过短)",   8u, 80u, 40u, 160u, 67u,    0u,    0u,  800u },
        { "B 窗口 + 批量落盘",               8u, 80u, 40u,  15u, 67u,    0u,    0u, 2000u },
        { "B 窗口 + 批量落盘 + 高波特率",    8u, 35u, 40u,  15u, 67u,    0u,    0u, 2000u },
        { "B 同上 + 3%丢包 RTO 800 ms",      8u, 35u, 40u,  15u, 67u,  300u,  300u,  800u },
        { "B 同上 + 10%丢包 RTO 800 ms",     8u, 35u, 40u,  15u, 67u, 1000u, 1000u,  800u },
    };
    size_t i;

    unit_tests();

    printf("\n模拟：800 包，ACK 超时 2 s，最多重发 3 次（假设值，非实测）\n");
    printf("A. 应答路径延迟主导（后端很快）\n");
    for (i = 0u; i < sizeof(latency_dom) / sizeof(latency_dom[0]); ++i) {
        print_row(&latency_dom[i], total);
    }
    printf("B. 后端逐包落盘主导\n");
    for (i = 0u; i < sizeof(backend_dom) / sizeof(backend_dom[0]); ++i) {
        print_row(&backend_dom[i], total);
    }
    return 0;
}
