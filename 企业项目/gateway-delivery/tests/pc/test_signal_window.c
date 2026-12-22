/**
 ******************************************************************************
 * @file    test_signal_window.c
 * @brief   声振秒窗口的完整性与时间边界回归
 * @details 合成两路采样，覆盖乱序迟到、丢块、FIFO 故障和 HAL tick 回绕。
 * @author  机械人的嵌入式之路
 * @date    2026.10.30
 ******************************************************************************
 */
#include "gw_signal_window.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
static gw_signal_windows_t windows;
static int16_t pcm[128];
static void second(uint32_t start, int audio_gap, int vib_gap)
{
    unsigned i;
    gw_audio_features_t fft;
    memset(&fft,0,sizeof(fft));fft.valid=1;fft.band_energy[1]=.1f;
    for(i=0;i<125;i++) {
        uint32_t end=start+(i+1)*8;
        if((int32_t)(end-windows.now32)>0)gw_signal_windows_tick(&windows,end);
        if((int)i!=audio_gap)gw_signal_windows_audio(&windows,pcm,128,start/8+i+1,end);
        if(i%16==3) {fft.timestamp_ms=end;gw_signal_windows_fft(&windows,&fft);}
    }
    for(i=0;i<100;i++) {
        float xyz[3]={.1f*sinf(6.28318530718f*i/10),0,1};
        gw_signal_windows_vibration(&windows,xyz,start+i*10,(vib_gap&&i>50)?1:0);
    }
}
static void vibration_clock_replay(unsigned measured_hz)
{
    gw_vibration_clock_t clock = {0};
    gw_vibration_batch_t batch;
    gw_signal_window_result_t result;
    const float xyz[3] = {0, 0, 1};
    const unsigned jitter_ms[] = {0, 4, 1, 3, 2};
    uint32_t previous_samples = 0;
    unsigned valid_windows = 0;

    gw_signal_windows_init(&windows, 0, 100, 1);
    for (unsigned i = 1; i <= 210; i++) {
        uint32_t tick = i * 100u + jitter_ms[i % 5u];
        uint32_t samples = tick * measured_hz / 1000u;
        uint16_t count = (uint16_t)(samples - previous_samples);
        previous_samples = samples;
        assert(!gw_vibration_batch_begin(&clock, tick, count, 100, 0, &batch));
        gw_signal_windows_tick(&windows, tick + 7u);
        for (uint16_t n = 0; n < count; n++) {
            gw_signal_windows_vibration(&windows, xyz,
                                        gw_vibration_batch_timestamp(&batch, n), 0);
        }
        if (gw_signal_windows_poll(&windows, tick + 7u, &result) && result.window_id > 0u) {
            assert(result.vibration_valid);
            assert(result.vibration.sample_count == measured_hz);
            valid_windows++;
        }
    }
    assert(valid_windows == 19u);
}

int main(void)
{
    gw_signal_window_result_t r;
    unsigned i;
    for(i=0;i<128;i++)pcm[i]=1000;
    gw_signal_windows_init(&windows,0,100,6);
    second(0,-1,0);
    assert(!gw_signal_windows_poll(&windows,1249,&r));
    assert(gw_signal_windows_poll(&windows,1250,&r));
    assert(r.window_id==0&&r.start_ms==0&&r.end_ms==1000);
    assert(r.audio_valid&&r.vibration_valid&&r.audio_samples==16000&&r.vibration.sample_count==100);
    assert(fabsf(r.audio_rms-1000.0f/32768)<.00001f&&r.band_ratio[1]>.999f);
    assert(r.faults&GW_SIGNAL_DELTA_UNAVAILABLE);
    second(1000,-1,0);assert(gw_signal_windows_poll(&windows,2250,&r));
    assert(r.audio_valid&&r.vibration_valid&&!(r.faults&GW_SIGNAL_DELTA_UNAVAILABLE));
    second(2000,20,0);assert(gw_signal_windows_poll(&windows,3250,&r));assert(!r.audio_valid&&r.vibration_valid);

    gw_signal_windows_init(&windows,0,100,6);second(0,-1,1);
    assert(gw_signal_windows_poll(&windows,1250,&r));assert(r.audio_valid&&!r.vibration_valid);
    { float xyz[3]={0,0,1};uint32_t late=windows.late_samples;
      gw_signal_windows_vibration(&windows,xyz,500,0);assert(windows.late_samples==late+1); }
    assert(gw_signal_windows_poll(&windows,2250,&r));assert(!r.audio_valid&&!r.vibration_valid);
    gw_signal_windows_tick(&windows,20000);assert(windows.skipped_windows>0);

    gw_signal_windows_init(&windows,900,100,1);
    {gw_audio_features_t fft;memset(&fft,0,sizeof(fft));fft.valid=1;fft.timestamp_ms=1016;
     gw_signal_windows_tick(&windows,1016);gw_signal_windows_fft(&windows,&fft);assert(windows.crossing_ffts==1);}
    /* One FIFO read can contain samples from both adjacent windows. */
    {float xyz[3]={0,0,1};gw_signal_windows_vibration(&windows,xyz,990,0);gw_signal_windows_vibration(&windows,xyz,1000,0);
     assert(windows.slots[0].vibration.count==1&&windows.slots[1].vibration.count==1);}
    gw_signal_windows_init(&windows,0xfffffff0u,100,1);
    gw_signal_windows_tick(&windows,16);assert(windows.now_ms==0x100000010ULL);
    assert(windows.now32==16);
    vibration_clock_replay(96);
    vibration_clock_replay(98);
    puts("signal_window: full RMS, half-open boundaries, late/gaps, FIFO drift and wrap OK");
    return 0;
}
