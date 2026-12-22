/**
 ******************************************************************************
 * @file    gw_inmp441.c
 * @brief   INMP441 DMA 音频采集
 * @details 交接 I2S DMA 半区事件，在任务中解码、统计并维护 PCM 与录音状态。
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
#include "gw_inmp441.h"
#include "gw_config.h"
#include "gw_inmp441_decode.h"
#if defined(GW_HEAP_AUDIO_BENCH) && GW_HEAP_AUDIO_TRACE
#include "mcu_bench.h"
#endif

#include <math.h>
#include <string.h>

/* INMP441 I2S2 DMA 接收与 PCM 解码；16 kHz、32-bit 槽、16-bit halfword。
 * 每槽含 24-bit 样本；L/R 接 GND 选左声道，保留 swapped/16-bit extended 解码。
 * 输出数字 PCM 与 dBFS，未作 dB SPL 校准。
 */

typedef struct {
    uint32_t sequence;
    uint32_t isr_cycle;
#if GW_AUDIO_FFT_ENABLE
    uint32_t sample_end_ms;
#endif
    uint8_t half;
#if defined(GW_HEAP_AUDIO_BENCH) && GW_HEAP_AUDIO_TRACE
    uint8_t heap_active;
#endif
} gw_inmp441_dma_event_t;

typedef struct {
    I2S_HandleTypeDef *hi2s;
    TaskHandle_t capture_task;
    uint16_t dma_buffer[GW_INMP441_DMA_HALFWORDS];
    uint16_t process_buffer[GW_INMP441_DMA_HALFWORDS / 2u];
    int16_t pcm_work[GW_INMP441_DMA_HALFWORDS / 2u];
    int16_t pcm_ring[GW_INMP441_PCM_RING_SAMPLES];
    uint16_t pcm_head;
    uint16_t pcm_count;
    volatile gw_inmp441_dma_event_t event_queue[GW_INMP441_DMA_EVENT_QUEUE_LENGTH];
    volatile uint8_t event_head;
    volatile uint8_t event_tail;
    volatile uint8_t error_pending;
    volatile uint32_t event_sequence;
    volatile uint32_t event_drop_count;
    volatile uint32_t half_irq_count;
    volatile uint32_t full_irq_count;
    volatile uint32_t error_irq_count;
    uint32_t rate_window_ms;
    uint32_t rate_window_samples;
    volatile int16_t *capture_buffer;
    uint32_t capture_capacity;
    uint32_t capture_count;
    uint32_t capture_start_drop_count;
    uint32_t capture_start_overwritten_count;
    uint8_t capture_active;
    uint8_t capture_complete;
    uint8_t capture_valid;
    gw_inmp441_pcm_sink_t pcm_sink;
    void *pcm_sink_context;
    gw_inmp441_diag_t diag;
} gw_inmp441_runtime_t;

enum {
    GW_INMP441_DMA_HALF_A = 0u,
    GW_INMP441_DMA_HALF_B = 1u,
    GW_INMP441_DMA_EVENT_QUEUE_MASK = GW_INMP441_DMA_EVENT_QUEUE_LENGTH - 1u
};

static gw_inmp441_runtime_t s_audio;

#if GW_HEAP_AUDIO_TRACE
static gw_inmp441_rt_trace_t s_rt_trace;
static uint32_t s_rt_last_sequence;
static uint32_t s_rt_last_callback_cycles;

/* 将周期数归入近似对数分桶，限制直方图大小。 */
static void inmp441_trace_sample(uint32_t *histogram, uint32_t cycles)
{
    uint32_t bucket = 0u;
    uint32_t scaled = cycles >> 10u;

    while ((scaled > 1u) && (bucket < 15u)) {
        scaled >>= 1u;
        bucket++;
    }
    histogram[bucket]++;
}
#endif

#if ((GW_INMP441_DMA_EVENT_QUEUE_LENGTH == 0u) || \
     ((GW_INMP441_DMA_EVENT_QUEUE_LENGTH & (GW_INMP441_DMA_EVENT_QUEUE_LENGTH - 1u)) != 0u))
#error "GW_INMP441_DMA_EVENT_QUEUE_LENGTH must be a power of two"
#endif

/* 将当前 I²S 槽位的数据按配置解码成 PCM16。 */
static int16_t inmp441_decode_pcm16(const uint16_t *slot_words, uint8_t decode_variant)
{
    return gw_inmp441_decode_slot_pcm16(slot_words, decode_variant);
}

/* 求 PCM 幅值，处理 int16_t 负满量程。 */
static uint32_t inmp441_abs_pcm16(int16_t pcm)
{
    /*
     * int16_t 最小值 -32768 的绝对值不能用 int16_t 表示，必须先扩展到
     * int32_t/uint32_t。否则峰值比较时会出现 AUD_PEAK=-32768 这种不利于
     * 现场判断的饱和显示。
     */
    return (pcm < 0) ? (uint32_t)(-(int32_t)pcm) : (uint32_t)pcm;
}

/* 判断 I²S 数据格式是否采用 16 位扩展槽。 */
static uint8_t inmp441_is_16bit_extended_mode(void)
{
    if (s_audio.hi2s == NULL) {
        return 0u;
    }
    return (s_audio.hi2s->Init.DataFormat == I2S_DATAFORMAT_16B_EXTENDED) ? 1u : 0u;
}

/* 按 I²S 数据宽度换算 HAL DMA 请求长度。 */
static uint16_t inmp441_hal_dma_sample_count(void)
{
    /* HAL_I2S_Receive_DMA 的 Size：16-bit 模式按 halfword 计数，
     * 24-bit/32-bit 模式内部扩展为 Size << 1 个 halfword。
     * 当前 32-bit 模式传半缓冲长度；16-bit extended 传完整长度。
     */
    return inmp441_is_16bit_extended_mode() ? (uint16_t)GW_INMP441_DMA_HALFWORDS
                                            : (uint16_t)(GW_INMP441_DMA_HALFWORDS / 2u);
}

/* 向驱动 PCM 环写入一段解码样本。 */
static void inmp441_pcm_ring_push(int16_t pcm)
{
    /*
     * PCM 环形缓冲保存最近一小段真实波形，供 Web 手动采集时上传成 WAV。
     * 该函数只在 gw_inmp441_service() 任务上下文调用，不在 DMA ISR 中执行；
     * 缓冲满时覆盖最旧样本，保留最近的声音预览。
     */
    s_audio.pcm_ring[s_audio.pcm_head] = pcm;
    s_audio.pcm_head = (uint16_t)((s_audio.pcm_head + 1u) % GW_INMP441_PCM_RING_SAMPLES);
    if (s_audio.pcm_count < GW_INMP441_PCM_RING_SAMPLES) {
        s_audio.pcm_count++;
    }
}

/* 向驱动录音缓冲追加样本，达到目标长度时结束。 */
static void inmp441_capture_push(int16_t pcm)
{
    if ((s_audio.capture_active == 0u) ||
        (s_audio.capture_buffer == NULL) ||
        (s_audio.capture_count >= s_audio.capture_capacity)) {
        return;
    }

    s_audio.capture_buffer[s_audio.capture_count] = pcm;
    s_audio.capture_count++;
    if (s_audio.capture_count >= s_audio.capture_capacity) {
        __DMB();
        s_audio.capture_active = 0u;
        s_audio.capture_complete = 1u;
    }
}

/* 解码一个 DMA 半区并更新样本统计，向 PCM 接收端交付数据。 */
static void inmp441_process_block(const uint16_t *buffer, uint32_t halfword_count, uint32_t now_ms, uint32_t source_sequence)
{
    uint32_t nonzero_count[2][2] = {{0u, 0u}, {0u, 0u}};
    uint32_t raw_nonzero = 0u;
    uint32_t selected_count = 0u;
    (void)source_sequence;
    float energy[2][2] = {{0.0f, 0.0f}, {0.0f, 0.0f}};
    float sum_sq = 0.0f;
    int16_t peak = 0;
    int16_t last = 0;
    uint16_t selected_raw_hi = 0u;
    uint16_t selected_raw_lo = 0u;
    uint32_t slot_index = 0u;
    uint8_t active_slot = 0u;
    uint8_t decode_variant = 0u;

    if (inmp441_is_16bit_extended_mode() != 0u) {
        /*
         * 16-bit extended 配置下仍按 32-bit 槽接收；DMA halfword 交替
         * 属于左右声道，不能按 32-bit 数据对解码。
         */
        for (uint32_t i = 0u; i < halfword_count; ++i) {
            uint8_t slot = (uint8_t)(i & 1u);
            int16_t pcm = (int16_t)buffer[i];

            if (buffer[i] != 0u) {
                raw_nonzero++;
            }
            if (pcm != 0) {
                nonzero_count[0u][slot]++;
            }
            energy[0u][slot] += (float)pcm * (float)pcm;
        }

        active_slot = (energy[0u][1u] > energy[0u][0u]) ? 1u : 0u;
        decode_variant = 2u;
        for (uint32_t i = active_slot; i < halfword_count; i += 2u) {
            int16_t pcm = (int16_t)buffer[i];
            uint32_t abs_pcm = inmp441_abs_pcm16(pcm);

            sum_sq += (float)pcm * (float)pcm;
            if (abs_pcm > inmp441_abs_pcm16(peak)) {
                peak = (int16_t)((abs_pcm > 32767u) ? 32767 : abs_pcm);
            }
            last = pcm;
            selected_raw_hi = 0u;
            selected_raw_lo = buffer[i];
            s_audio.pcm_work[selected_count] = pcm;
            selected_count++;
            inmp441_pcm_ring_push(pcm);
            inmp441_capture_push(pcm);
        }
    } else {
    /*
     * 每个 I2S 槽由两个 halfword 组成，只处理完整槽。
     * 默认高半字在前；仅正常路径无非零样本而 swapped 路径有样本时
     * 切换 decode_variant=1，避免交换顺序导致 RMS/Peak 虚高。
     */
    for (uint32_t i = 0u; (i + 1u) < halfword_count; i += 2u) {
        uint8_t slot = (uint8_t)(slot_index & 1u);

        if ((buffer[i] != 0u) || (buffer[i + 1u] != 0u)) {
            raw_nonzero++;
        }

        for (uint8_t variant = 0u; variant < 2u; ++variant) {
            int16_t pcm = inmp441_decode_pcm16(&buffer[i], variant);

            if (pcm != 0) {
                nonzero_count[variant][slot]++;
            }
            energy[variant][slot] += (float)pcm * (float)pcm;
        }
        slot_index++;
    }

    decode_variant = 0u;
    active_slot = (energy[0u][1u] > energy[0u][0u]) ? 1u : 0u;

    if ((nonzero_count[0u][0u] == 0u) && (nonzero_count[0u][1u] == 0u) &&
        ((nonzero_count[1u][0u] != 0u) || (nonzero_count[1u][1u] != 0u))) {
        decode_variant = 1u;
        active_slot = (energy[1u][1u] > energy[1u][0u]) ? 1u : 0u;
    }

    slot_index = 0u;
    for (uint32_t i = 0u; (i + 1u) < halfword_count; i += 2u) {
        if ((slot_index & 1u) == active_slot) {
            int16_t pcm = inmp441_decode_pcm16(&buffer[i], decode_variant);
            uint32_t abs_pcm = inmp441_abs_pcm16(pcm);

            sum_sq += (float)pcm * (float)pcm;
            if (abs_pcm > inmp441_abs_pcm16(peak)) {
                peak = (int16_t)((abs_pcm > 32767u) ? 32767 : abs_pcm);
            }
            last = pcm;
            selected_raw_hi = buffer[i];
            selected_raw_lo = buffer[i + 1u];
            s_audio.pcm_work[selected_count] = pcm;
            selected_count++;
            inmp441_pcm_ring_push(pcm);
            inmp441_capture_push(pcm);
        }
        slot_index++;
    }
    }

    if (selected_count > 0u) {
        s_audio.diag.rms_pcm = sqrtf(sum_sq / (float)selected_count);
        s_audio.diag.sample_count += selected_count;
        s_audio.diag.last_pcm = last;
        s_audio.diag.peak_pcm = peak;
        s_audio.diag.active_slot = active_slot;
        s_audio.diag.decode_variant = decode_variant;
        s_audio.diag.raw_nonzero_count += raw_nonzero;
        s_audio.diag.last_raw_hi = selected_raw_hi;
        s_audio.diag.last_raw_lo = selected_raw_lo;
        s_audio.diag.left_nonzero_count += nonzero_count[decode_variant][0];
        s_audio.diag.right_nonzero_count += nonzero_count[decode_variant][1];
        s_audio.diag.processed_blocks++;
        s_audio.diag.last_update_ms = now_ms;
        if (s_audio.pcm_sink != NULL) {
            s_audio.pcm_sink(s_audio.pcm_work,
                             (uint16_t)selected_count,
#if GW_AUDIO_FFT_ENABLE
                             source_sequence,
#else
                             s_audio.diag.processed_blocks,
#endif
                             now_ms,
                             s_audio.pcm_sink_context);
        }
    }
}

/* 在 DMA ISR 中记录半区事件并唤醒采集任务。 */
static void inmp441_push_event_from_isr(uint8_t half)
{
    uint8_t head = s_audio.event_head;
    uint8_t next = (uint8_t)((head + 1u) & GW_INMP441_DMA_EVENT_QUEUE_MASK);
    uint32_t sequence = s_audio.event_sequence + 1u;

    s_audio.event_sequence = sequence;
    if (next == s_audio.event_tail) {
        /* 队列满时不覆盖尚未处理的事件，丢失量单独统计并由任务诊断。 */
        s_audio.event_drop_count++;
        return;
    }

    s_audio.event_queue[head].sequence = sequence;
    s_audio.event_queue[head].isr_cycle = DWT->CYCCNT;
#if GW_AUDIO_FFT_ENABLE
    s_audio.event_queue[head].sample_end_ms = HAL_GetTick();
#endif
    s_audio.event_queue[head].half = half;
#if defined(GW_HEAP_AUDIO_BENCH) && GW_HEAP_AUDIO_TRACE
    s_audio.event_queue[head].heap_active = gw_heap_probe_active();
#endif
    __DMB();
    s_audio.event_head = next;
}

/* 取出一个 DMA 事件，供任务上下文处理对应半区。 */
static uint8_t inmp441_pop_event(gw_inmp441_dma_event_t *event)
{
    uint8_t tail;

    if (event == NULL) {
        return 0u;
    }
    tail = s_audio.event_tail;
    if (tail == s_audio.event_head) {
        return 0u;
    }

    __DMB();
    event->sequence = s_audio.event_queue[tail].sequence;
    event->isr_cycle = s_audio.event_queue[tail].isr_cycle;
#if GW_AUDIO_FFT_ENABLE
    event->sample_end_ms = s_audio.event_queue[tail].sample_end_ms;
#endif
    event->half = s_audio.event_queue[tail].half;
#if defined(GW_HEAP_AUDIO_BENCH) && GW_HEAP_AUDIO_TRACE
    event->heap_active = s_audio.event_queue[tail].heap_active;
#endif
    s_audio.event_tail = (uint8_t)((tail + 1u) & GW_INMP441_DMA_EVENT_QUEUE_MASK);
    return 1u;
}

/* 根据已处理样本量和经过时间更新实际采样率诊断。 */
static void inmp441_update_effective_rate(uint32_t now_ms)
{
    uint32_t elapsed_ms;
    uint32_t sample_delta;

    if (s_audio.rate_window_ms == 0u) {
        s_audio.rate_window_ms = now_ms;
        s_audio.rate_window_samples = s_audio.diag.sample_count;
        return;
    }

    elapsed_ms = (uint32_t)(now_ms - s_audio.rate_window_ms);
    if (elapsed_ms < 1000u) {
        return;
    }
    sample_delta = s_audio.diag.sample_count - s_audio.rate_window_samples;
    s_audio.diag.effective_sample_rate_hz =
        (uint32_t)(((uint64_t)sample_delta * 1000u) / elapsed_ms);
    s_audio.rate_window_ms = now_ms;
    s_audio.rate_window_samples = s_audio.diag.sample_count;
}

/* 在任务上下文重建音频 DMA 接收。 */
static void inmp441_recover_dma(gw_inmp441_t *dev)
{
    HAL_StatusTypeDef start_status;

    s_audio.error_pending = 0u;
    if (s_audio.capture_active != 0u) {
        s_audio.capture_valid = 0u;
    }
    /*
     * 错误回调后 HAL 可能已将 I2S 切回 READY。
     * 恢复结果以 Receive_DMA 重新启动为准，不以 DMAStop 返回值判定。
     */
    (void)HAL_I2S_DMAStop(dev->hi2s);

    __disable_irq();
    s_audio.event_head = 0u;
    s_audio.event_tail = 0u;
    __enable_irq();

    start_status = HAL_I2S_Receive_DMA(dev->hi2s,
                                      s_audio.dma_buffer,
                                      inmp441_hal_dma_sample_count());
    if (start_status == HAL_OK) {
        s_audio.diag.running = 1u;
        s_audio.diag.recovery_count++;
    } else {
        s_audio.diag.running = 0u;
        s_audio.diag.restart_fail_count++;
    }
}

/* 初始化驱动上下文并绑定 I²S 与采样配置。 */
gw_status_t gw_inmp441_init(gw_inmp441_t *dev, I2S_HandleTypeDef *hi2s)
{
    if ((dev == NULL) || (hi2s == NULL)) {
        return GW_ERR_INVALID_ARG;
    }

    memset(&s_audio, 0, sizeof(s_audio));
#if GW_HEAP_AUDIO_TRACE
    memset(&s_rt_trace, 0, sizeof(s_rt_trace));
    s_rt_last_sequence = 0u;
    s_rt_last_callback_cycles = 0u;
#endif
    s_audio.hi2s = hi2s;
    s_audio.diag.sample_rate_hz = GW_INMP441_SAMPLE_RATE_HZ;
    dev->hi2s = hi2s;
    return GW_OK;
}

/* 绑定 DMA 事件需要唤醒的任务。 */
gw_status_t gw_inmp441_bind_task(gw_inmp441_t *dev, TaskHandle_t task)
{
    if ((dev == NULL) || (task == NULL) || (s_audio.hi2s != dev->hi2s)) {
        return GW_ERR_INVALID_ARG;
    }

    /*
     * 任务句柄在 DMA 启动前写入，运行期间保持不变。ISR 只读取该指针并发通知，
     * 不需要在每次回调中进入临界区。
     */
    s_audio.capture_task = task;
    return GW_OK;
}

/* 注册解码 PCM 的交付回调。 */
gw_status_t gw_inmp441_set_pcm_sink(gw_inmp441_t *dev,
                                    gw_inmp441_pcm_sink_t sink,
                                    void *context)
{
    if ((dev == NULL) || (sink == NULL) || (s_audio.hi2s != dev->hi2s) ||
        (s_audio.diag.running != 0u)) {
        return GW_ERR_INVALID_ARG;
    }
    s_audio.pcm_sink = sink;
    s_audio.pcm_sink_context = context;
    return GW_OK;
}

/* 启动循环 DMA 接收，清理本次采集状态。 */
gw_status_t gw_inmp441_start(gw_inmp441_t *dev)
{
    if ((dev == NULL) || (dev->hi2s == NULL) || (s_audio.hi2s != dev->hi2s)) {
        return GW_ERR_INVALID_ARG;
    }

    /*
     * 32-bit 槽下 HAL 的 Size 按两倍 halfword 数解释；传参由
     * inmp441_hal_dma_sample_count() 计算。
     */
    s_audio.event_head = 0u;
    s_audio.event_tail = 0u;
    s_audio.error_pending = 0u;
    if (HAL_I2S_Receive_DMA(dev->hi2s,
                            s_audio.dma_buffer,
                            inmp441_hal_dma_sample_count()) != HAL_OK) {
        return GW_ERR_IO;
    }

    s_audio.diag.running = 1u;
    return GW_OK;
}

/* 停止 I²S DMA 并退出采集状态。 */
gw_status_t gw_inmp441_stop(gw_inmp441_t *dev)
{
    if ((dev == NULL) || (dev->hi2s == NULL) || (s_audio.hi2s != dev->hi2s)) {
        return GW_ERR_INVALID_ARG;
    }
    if (s_audio.diag.running == 0u) {
        return GW_OK;
    }
    if (HAL_I2S_DMAStop(dev->hi2s) != HAL_OK) {
        return GW_ERR_IO;
    }
    taskENTER_CRITICAL();
    s_audio.event_head = 0u;
    s_audio.event_tail = 0u;
    s_audio.error_pending = 0u;
    s_audio.capture_active = 0u;
    s_audio.diag.running = 0u;
    taskEXIT_CRITICAL();
    return GW_OK;
}

/* 消费 DMA 事件，处理失效半区和 DMA 错误恢复。 */
void gw_inmp441_service(gw_inmp441_t *dev, uint32_t now_ms)
{
    gw_inmp441_dma_event_t event;

    if ((dev == NULL) || (dev->hi2s == NULL) || (s_audio.hi2s != dev->hi2s)) {
        return;
    }

    if (s_audio.error_pending != 0u) {
        inmp441_recover_dma(dev);
    }

    /* 依次消费 ISR 留下的半区事件，先检查半区是否已被后续 DMA 周期覆盖。 */
    while (inmp441_pop_event(&event) != 0u) {
        uint32_t process_start = DWT->CYCCNT;
        uint32_t wakeup_cycles = (uint32_t)(process_start - event.isr_cycle);
        const uint16_t *dma_half = (event.half == GW_INMP441_DMA_HALF_A)
                                       ? &s_audio.dma_buffer[0]
                                       : &s_audio.dma_buffer[GW_INMP441_DMA_HALFWORDS / 2u];
        uint32_t process_cycles;

#if GW_HEAP_AUDIO_TRACE
        if ((s_rt_last_sequence != 0u) &&
            (event.sequence != (uint32_t)(s_rt_last_sequence + 1u))) {
            s_rt_trace.sequence_gaps +=
                (uint32_t)(event.sequence - s_rt_last_sequence - 1u);
        }
        s_rt_last_sequence = event.sequence;
        if (s_rt_last_callback_cycles != 0u) {
            uint32_t interval =
                (uint32_t)(event.isr_cycle - s_rt_last_callback_cycles);
            if (interval > s_rt_trace.inter_callback_max_cycles) {
                s_rt_trace.inter_callback_max_cycles = interval;
            }
        }
        s_rt_last_callback_cycles = event.isr_cycle;
#endif

        if (wakeup_cycles > s_audio.diag.max_wakeup_cycles) {
            s_audio.diag.max_wakeup_cycles = wakeup_cycles;
        }

        /*
         * DMA 半区先复制到片内工作区。复制期间若出现下一次 DMA 事件，
         * 丢弃可能被覆盖的块，避免把撕裂样本写入连续 PCM。
         */
        memcpy(s_audio.process_buffer,
               dma_half,
               sizeof(s_audio.process_buffer));
        __DMB();
        if ((uint32_t)(s_audio.event_sequence - event.sequence) >= 1u) {
            s_audio.diag.overwritten_block_count++;
#if GW_HEAP_AUDIO_TRACE
            s_rt_trace.deadline_misses++;
#endif
            if (s_audio.capture_active != 0u) {
                s_audio.capture_valid = 0u;
            }
            continue;
        }

        inmp441_process_block(s_audio.process_buffer,
                              GW_INMP441_DMA_HALFWORDS / 2u,
#if GW_AUDIO_FFT_ENABLE
                              event.sample_end_ms,
#else
                              now_ms,
#endif
                              event.sequence);
        process_cycles = (uint32_t)(DWT->CYCCNT - process_start);
#if GW_HEAP_AUDIO_TRACE
        {
            uint32_t turnaround_cycles =
                (uint32_t)(DWT->CYCCNT - event.isr_cycle);
            s_rt_trace.matched++;
            s_rt_trace.wake_sum_cycles += wakeup_cycles;
            s_rt_trace.process_sum_cycles += process_cycles;
            s_rt_trace.turnaround_sum_cycles += turnaround_cycles;
#if defined(GW_HEAP_AUDIO_BENCH) && GW_HEAP_AUDIO_TRACE
            if (event.heap_active != 0u) {
                s_rt_trace.heap_overlap_events++;
                s_rt_trace.heap_overlap_wake_sum_cycles += wakeup_cycles;
            } else {
                s_rt_trace.heap_nonoverlap_events++;
                s_rt_trace.heap_nonoverlap_wake_sum_cycles += wakeup_cycles;
            }
#endif
            if (wakeup_cycles > s_rt_trace.wake_max_cycles) {
                s_rt_trace.wake_max_cycles = wakeup_cycles;
            }
            if (turnaround_cycles > s_rt_trace.turnaround_max_cycles) {
                s_rt_trace.turnaround_max_cycles = turnaround_cycles;
            }
            if (process_cycles > s_rt_trace.process_max_cycles) {
                s_rt_trace.process_max_cycles = process_cycles;
            }
            inmp441_trace_sample(s_rt_trace.wake_histogram, wakeup_cycles);
            inmp441_trace_sample(s_rt_trace.process_histogram,
                                 process_cycles);
            inmp441_trace_sample(s_rt_trace.turnaround_histogram,
                                 turnaround_cycles);
            if (turnaround_cycles >= (SystemCoreClock / 125u)) {
                s_rt_trace.deadline_misses++;
            }
        }
#endif
        if (process_cycles > s_audio.diag.max_process_cycles) {
            s_audio.diag.max_process_cycles = process_cycles;
        }
    }

    s_audio.diag.half_irq_count = s_audio.half_irq_count;
    s_audio.diag.full_irq_count = s_audio.full_irq_count;
    s_audio.diag.error_irq_count = s_audio.error_irq_count;
    s_audio.diag.event_sequence = s_audio.event_sequence;
    s_audio.diag.event_drop_count = s_audio.event_drop_count;
    if ((s_audio.capture_active != 0u) &&
        (s_audio.event_drop_count != s_audio.capture_start_drop_count)) {
        s_audio.capture_valid = 0u;
    }
    s_audio.diag.i2s_error_code = HAL_I2S_GetError(dev->hi2s);
    inmp441_update_effective_rate(now_ms);
}

#if GW_HEAP_AUDIO_TRACE
/* 读取音频驱动实时诊断快照。 */
void gw_inmp441_get_rt_trace(gw_inmp441_rt_trace_t *out)
{
    if (out == NULL) {
        return;
    }
    taskENTER_CRITICAL();
    *out = s_rt_trace;
    taskEXIT_CRITICAL();
}
#endif

/* 读取累计 DMA、样本和解码诊断信息。 */
void gw_inmp441_get_diag(const gw_inmp441_t *dev, gw_inmp441_diag_t *diag)
{
    if (diag == NULL) {
        return;
    }

    /*
     * ProcessTask 可能先于 AudioTask 生成第一份遥测。先清零输出并拒绝空 I2S
     * 句柄，不能让 HAL_I2S_GetError(NULL) 从向量表附近误读出伪错误码。
     */
    (void)memset(diag, 0, sizeof(*diag));
    if ((dev == NULL) || (dev->hi2s == NULL) || (s_audio.hi2s == NULL) ||
        (s_audio.hi2s != dev->hi2s)) {
        return;
    }

    __disable_irq();
    *diag = s_audio.diag;
    diag->half_irq_count = s_audio.half_irq_count;
    diag->full_irq_count = s_audio.full_irq_count;
    diag->error_irq_count = s_audio.error_irq_count;
    diag->event_sequence = s_audio.event_sequence;
    diag->event_drop_count = s_audio.event_drop_count;
    diag->i2s_error_code = HAL_I2S_GetError(dev->hi2s);
    __enable_irq();
}

/* 从驱动 PCM 环取样，读出量受可用样本数限制。 */
uint16_t gw_inmp441_read_pcm(gw_inmp441_t *dev, int16_t *samples, uint16_t max_samples)
{
    uint16_t count;
    uint16_t start;
    BaseType_t scheduler_suspended = pdFALSE;

    if ((dev == NULL) || (samples == NULL) || (max_samples == 0u) || (s_audio.hi2s != dev->hi2s)) {
        return 0u;
    }

    /*
     * PCM 环由高优先级 AudioCaptureTask 写、NetworkTask 读。复制期间仅暂停任务
     * 调度，DMA 中断仍可记录完成事件；复制结束后音频任务立即获得调度机会。
     * 不关中断，避免阻塞 8 ms DMA 半缓冲事件。
     */
    if (xTaskGetSchedulerState() == taskSCHEDULER_RUNNING) {
        vTaskSuspendAll();
        scheduler_suspended = pdTRUE;
    }

    count = (s_audio.pcm_count < max_samples) ? s_audio.pcm_count : max_samples;
    start = (uint16_t)((s_audio.pcm_head + GW_INMP441_PCM_RING_SAMPLES - count) % GW_INMP441_PCM_RING_SAMPLES);
    for (uint16_t i = 0u; i < count; ++i) {
        samples[i] = s_audio.pcm_ring[(uint16_t)((start + i) % GW_INMP441_PCM_RING_SAMPLES)];
    }

    if (scheduler_suspended != pdFALSE) {
        (void)xTaskResumeAll();
    }

    return count;
}

/* 启动驱动内的定长 PCM 采集。 */
gw_status_t gw_inmp441_capture_begin(gw_inmp441_t *dev,
                                     volatile int16_t *samples,
                                     uint32_t sample_capacity)
{
    if ((dev == NULL) || (samples == NULL) || (sample_capacity == 0u) ||
        ((((uintptr_t)samples) & 1u) != 0u) ||
        (s_audio.hi2s != dev->hi2s) || (s_audio.diag.running == 0u)) {
        return GW_ERR_INVALID_ARG;
    }

    taskENTER_CRITICAL();
    if (s_audio.capture_active != 0u) {
        taskEXIT_CRITICAL();
        return GW_ERR_BUSY;
    }
    s_audio.capture_buffer = samples;
    s_audio.capture_capacity = sample_capacity;
    s_audio.capture_count = 0u;
    s_audio.capture_start_drop_count = s_audio.event_drop_count;
    s_audio.capture_start_overwritten_count = s_audio.diag.overwritten_block_count;
    s_audio.capture_complete = 0u;
    s_audio.capture_valid = 1u;
    s_audio.capture_active = 1u;
    taskEXIT_CRITICAL();
    return GW_OK;
}

/* 查询驱动录音的进度和结果。 */
void gw_inmp441_capture_get_status(const gw_inmp441_t *dev,
                                   gw_inmp441_capture_status_t *status)
{
    if ((dev == NULL) || (status == NULL) || (s_audio.hi2s != dev->hi2s)) {
        return;
    }

    taskENTER_CRITICAL();
    status->requested_samples = s_audio.capture_capacity;
    status->captured_samples = s_audio.capture_count;
    status->active = s_audio.capture_active;
    status->complete = s_audio.capture_complete;
    status->valid = ((s_audio.capture_valid != 0u) &&
                     (s_audio.event_drop_count == s_audio.capture_start_drop_count) &&
                     (s_audio.diag.overwritten_block_count ==
                      s_audio.capture_start_overwritten_count)) ? 1u : 0u;
    taskEXIT_CRITICAL();
}

/* 循环 DMA 填完前半区后通知音频任务。 */
void HAL_I2S_RxHalfCpltCallback(I2S_HandleTypeDef *hi2s)
{
    if (hi2s == s_audio.hi2s) {
        BaseType_t higher_priority_task_woken = pdFALSE;

        s_audio.half_irq_count++;
        inmp441_push_event_from_isr(GW_INMP441_DMA_HALF_A);
        if (s_audio.capture_task != NULL) {
            vTaskNotifyGiveFromISR(s_audio.capture_task, &higher_priority_task_woken);
            portYIELD_FROM_ISR(higher_priority_task_woken);
        }
    }
}

/* 循环 DMA 填完后半区后通知音频任务。 */
void HAL_I2S_RxCpltCallback(I2S_HandleTypeDef *hi2s)
{
    if (hi2s == s_audio.hi2s) {
        BaseType_t higher_priority_task_woken = pdFALSE;

        s_audio.full_irq_count++;
        inmp441_push_event_from_isr(GW_INMP441_DMA_HALF_B);
        if (s_audio.capture_task != NULL) {
            vTaskNotifyGiveFromISR(s_audio.capture_task, &higher_priority_task_woken);
            portYIELD_FROM_ISR(higher_priority_task_woken);
        }
    }
}

/* 记录 I²S 错误并通知任务侧处理恢复。 */
void HAL_I2S_ErrorCallback(I2S_HandleTypeDef *hi2s)
{
    if (hi2s == s_audio.hi2s) {
        BaseType_t higher_priority_task_woken = pdFALSE;

        s_audio.error_irq_count++;
        s_audio.error_pending = 1u;
        if (s_audio.capture_task != NULL) {
            vTaskNotifyGiveFromISR(s_audio.capture_task, &higher_priority_task_woken);
            portYIELD_FROM_ISR(higher_priority_task_woken);
        }
    }
}
