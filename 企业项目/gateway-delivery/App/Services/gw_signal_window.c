/**
 ******************************************************************************
 * @file    gw_signal_window.c
 * @brief   多采样率声振特征的半开区间对齐
 * @details 音频按 16 kHz 样本时钟分段，振动按 FIFO 估计时刻归类；过期数据丢弃。
 * @author  机械人的嵌入式之路
 * @date    2026.10.30
 ******************************************************************************
 */
#include "gw_signal_window.h"
#include <math.h>
#include <string.h>

/* 把 32 位采样时刻换算到窗口模块的扩展时钟。 */
static uint64_t timestamp(const gw_signal_windows_t *w, uint32_t stamp)
{
    int64_t extended=(int64_t)w->now_ms+(int32_t)(stamp-w->now32);
    return extended<0?UINT64_MAX:(uint64_t)extended;
}

/* 按秒编号定位活动槽，拒绝超出保留范围的时刻。 */
static gw_signal_window_slot_t *slot(gw_signal_windows_t *w, uint64_t ms)
{
    uint64_t id;
    gw_signal_window_slot_t *s;
    if(ms==UINT64_MAX) {w->late_samples++;return 0;}
    id=ms/1000u;
    if(id<w->next_window || id>w->now_ms/1000u+1u) {w->late_samples++;return 0;}
    s=&w->slots[id%GW_SIGNAL_WINDOW_SLOTS];
    if(!s->active || s->id!=id) {
        memset(s,0,sizeof(*s));s->active=1;s->id=id;
        s->audio_first=1000u;s->vibration_first=1000u;
    }
    return s;
}

/* 建立 1 秒窗口的时间基准，配置振动 ODR 和最少 FFT 帧数。 */
void gw_signal_windows_init(gw_signal_windows_t *w, uint32_t now, uint16_t odr, uint16_t minimum)
{
    memset(w,0,sizeof(*w));w->now_ms=now;w->now32=now;
    w->next_window=(uint64_t)now/1000u;w->odr_hz=odr;
    w->minimum_ffts=minimum?minimum:1u;
}

/* 用无符号差值扩展时钟，跳过已经超出槽位容量的旧窗口。 */
void gw_signal_windows_tick(gw_signal_windows_t *w, uint32_t now)
{
    uint64_t current;
    w->now_ms+=(uint32_t)(now-w->now32);w->now32=now;
    current=w->now_ms/1000u;
    if(current>w->next_window+GW_SIGNAL_WINDOW_SLOTS-1u) {
        w->skipped_windows+=(uint32_t)(current-w->next_window-(GW_SIGNAL_WINDOW_SLOTS-1u));
        w->next_window=current-(GW_SIGNAL_WINDOW_SLOTS-1u);
        w->previous_vibration_valid=0;
    }
}

/* 标记与 PCM 断续区间相交的活动窗口。 */
static void mark_audio_gap(gw_signal_windows_t *w, uint64_t start, uint64_t end)
{
    unsigned i;
    gw_signal_window_slot_t *last=slot(w,end?end-1u:0u);
    if(last)last->audio_bad=1;
    for(i=0;i<GW_SIGNAL_WINDOW_SLOTS;i++) {
        gw_signal_window_slot_t *s=&w->slots[i];
        if(s->active && s->id*1000u<=end && (s->id+1u)*1000u>start)s->audio_bad=1;
    }
}

/* 按 16 kHz 样本时钟拆分 PCM，跨秒块分别计入两个窗口。 */
/* 音频样本的窗口归属
 * 按设备时间划分 1 秒窗口，跨秒的 PCM 块按采样位置拆分。
 * 振动样本按估计采样时刻归窗，入队或出队顺序不参与对齐。
 */
uint32_t gw_signal_windows_audio(gw_signal_windows_t *w, const int16_t *pcm,
    uint16_t count, uint32_t sequence, uint32_t end)
{
    uint64_t actual_end=timestamp(w,end), previous_end;
    unsigned position=0;
    int gap;
    if(!pcm||!count||count>256u||actual_end==UINT64_MAX||actual_end*16u<count)return end;
    gap=w->audio_started && (sequence!=w->audio_expected_sequence ||
        (uint32_t)(end-w->audio_last_end_ms)>100u);
    if(w->audio_started) {
        int64_t phase_error=(int64_t)actual_end*16-(int64_t)(w->audio_anchor16+w->audio_cursor+count);
        if(phase_error>1600 || phase_error<-1600)gap=1;
    }
    if(!w->audio_started||gap) {
        if(gap) {
            previous_end=(w->audio_anchor16+w->audio_cursor)/16u;
            mark_audio_gap(w,previous_end,actual_end);w->audio_gaps++;
        }
        w->audio_anchor16=actual_end*16u-count;w->audio_cursor=0;
    }
    w->audio_started=1;w->audio_expected_sequence=sequence+1u;w->audio_last_end_ms=end;
    /* 把跨秒 PCM 切成不重叠的片段，样本归属以样本时钟为准。 */
    while(position<count) {
        uint64_t first16=w->audio_anchor16+w->audio_cursor;
        uint64_t first_ms=first16/16u;
        uint64_t id=first_ms/1000u;
        uint64_t until=(id+1u)*16000u-first16;
        unsigned length=(count-position)<until?(count-position):(unsigned)until;
        uint64_t sum=0;
        unsigned i;
        gw_signal_window_slot_t *s=slot(w,first_ms);
        for(i=0;i<length;i++) {int32_t v=pcm[position+i];sum+=(uint32_t)(v*v);}
        if(s) {
            uint16_t offset=(uint16_t)(first_ms-id*1000u);
            if(offset<s->audio_first)s->audio_first=offset;
            s->audio_last=(uint16_t)((first16+length-1u)/16u-id*1000u);
            s->audio_sum_sq+=sum;s->audio_samples+=length;
        }
        w->audio_cursor+=length;position+=length;
    }
    return (uint32_t)((w->audio_anchor16+w->audio_cursor)/16u);
}

/* 只收纳完整落在同一秒内的 FFT 帧，累加线性频带功率。 */
void gw_signal_windows_fft(gw_signal_windows_t *w, const gw_audio_features_t *f)
{
    uint64_t end=timestamp(w,f->timestamp_ms),start;
    gw_signal_window_slot_t *s;
    unsigned i;
    if(!f->valid||end==UINT64_MAX||end<32u)return;
    start=end-32u;
    if(start/1000u!=(end-1u)/1000u) {w->crossing_ffts++;return;}
    s=slot(w,start);if(!s)return;
    for(i=0;i<5;i++) {
        if(!isfinite(f->band_energy[i])||f->band_energy[i]<0) {s->audio_bad=1;return;}
    }
    for(i=0;i<5;i++)s->band_sum[i]+=f->band_energy[i];
    s->fft_windows++;
}

/* 按估计采样时刻归入窗口，FIFO 纪元改变时标记受影响窗口。 */
void gw_signal_windows_vibration(gw_signal_windows_t *w, const float xyz[3], uint32_t stamp, uint32_t epoch)
{
    uint64_t absolute=timestamp(w,stamp);
    gw_signal_window_slot_t *s=slot(w,absolute);
    if(!s)return;
    if(w->vibration_started && epoch!=w->vibration_epoch) {
        unsigned i;
        for(i=0;i<GW_SIGNAL_WINDOW_SLOTS;i++) {
            if(w->slots[i].active && w->slots[i].id+1u>=s->id && w->slots[i].id<=s->id)
                w->slots[i].vibration_bad=1;
        }
    }
    w->vibration_started=1;w->vibration_epoch=epoch;
    { uint16_t offset=(uint16_t)(absolute-s->id*1000u);
      if(offset<s->vibration_first)s->vibration_first=offset;
      if(offset>s->vibration_last)s->vibration_last=offset; }
    gw_vibration_add(&s->vibration,xyz);
}

/* 等待迟到容限后结算最早窗口，分别校验声振样本覆盖并输出特征。 */
int gw_signal_windows_poll(gw_signal_windows_t *w, uint32_t now, gw_signal_window_result_t *r)
{
    uint64_t id;
    gw_signal_window_slot_t *s;
    unsigned i;
    float total=0;
    gw_signal_windows_tick(w,now);
    id=w->next_window;
    if(w->now_ms<(id+1u)*1000u+GW_SIGNAL_LATE_MS)return 0;
    memset(r,0,sizeof(*r));r->window_id=(uint32_t)id;
    r->start_ms=(uint32_t)(id*1000u);r->end_ms=(uint32_t)((id+1u)*1000u);
    s=&w->slots[id%GW_SIGNAL_WINDOW_SLOTS];
    if(s->active&&s->id==id) {
        r->audio_samples=s->audio_samples;r->fft_windows=s->fft_windows;
        r->audio_rms=s->audio_samples?sqrtf((float)s->audio_sum_sq/(float)s->audio_samples/1073741824.0f):0;
        r->audio_valid=(uint8_t)(!s->audio_bad && s->audio_samples>=15520u &&
            s->audio_samples<=16480u && s->audio_first<=1u && s->audio_last>=998u && s->fft_windows>=w->minimum_ffts);
        /* 先按 FFT 帧数平均线性功率，再按整窗总功率计算占比。 */
        for(i=0;i<5;i++){r->band_energy[i]=s->fft_windows?s->band_sum[i]/s->fft_windows:0;total+=s->band_sum[i];}
        for(i=0;i<5;i++)r->band_ratio[i]=total>1e-16f?s->band_sum[i]/total:0;
        gw_vibration_finish(&s->vibration,&r->vibration);
        r->vibration_valid=(uint8_t)(r->vibration.valid && !s->vibration_bad && w->odr_hz &&
            s->vibration.count>=w->odr_hz*9u/10u && s->vibration.count<=w->odr_hz*11u/10u &&
            s->vibration_first<=2000u/w->odr_hz && s->vibration_last>=1000u-2000u/w->odr_hz);
        r->vibration.valid=r->vibration_valid;
        if(r->vibration_valid && w->previous_vibration_valid && w->previous_vibration_window+1u==id) {
            for(i=0;i<3;i++)r->vibration.delta_g[i]=fabsf(r->vibration.rms_g[i]-w->previous_vibration_rms[i]);
        } else r->faults|=GW_SIGNAL_DELTA_UNAVAILABLE;
        s->active=0;
    }
    if(!r->audio_valid)r->faults|=GW_SIGNAL_AUDIO_INVALID;
    if(!r->vibration_valid)r->faults|=GW_SIGNAL_VIBRATION_INVALID;
    w->previous_vibration_valid=r->vibration_valid;w->previous_vibration_window=id;
    for(i=0;i<3;i++)w->previous_vibration_rms[i]=r->vibration.rms_g[i];
    w->next_window++;
    return 1;
}
