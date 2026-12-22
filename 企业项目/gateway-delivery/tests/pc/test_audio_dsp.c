#include "gw_audio_dsp.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdint.h>

static int16_t pcm[512];
static const double pi = 3.14159265358979323846;
static void signal(float a, unsigned frequency, float b, unsigned second)
{
    unsigned i;
    for (i = 0; i < 512; i++) pcm[i] = (int16_t)(32767.0 *
        (a * sin(2.0*pi*frequency*i/16000.0) + b*sin(2.0*pi*second*i/16000.0)));
}
static void feed(uint32_t first_sequence, uint32_t start)
{
    unsigned i;
    for (i = 0; i < 4; i++) gw_audio_dsp_push(pcm+i*128,128,first_sequence+i,start+(i+1)*8);
}
static void verify_reference(void)
{
    unsigned k, i;
    float mean=0;
    for(i=0;i<512;i++) mean+=(float)pcm[i]/32768.0f;
    mean/=512.0f;
    for(k=0;k<=256;k++) {
        double real=0, imaginary=0;
        for(i=0;i<512;i++) {
            double x=((float)pcm[i]/32768.0f-mean)*(0.5-0.5*cos(2*pi*i/512.0));
            real+=x*cos(2*pi*i*k/512.0); imaginary-=x*sin(2*pi*i*k/512.0);
        }
        double expected=(real*real+imaginary*imaginary)*(k==0||k==256?1:2)/(512.0*192.0);
        assert(fabs(gw_audio_dsp_bin_power((uint16_t)k)-expected)<0.00001);
    }
}
int main(void)
{
    const gw_audio_features_t *f;
    float first_energy;
    unsigned i;
    assert(!gw_audio_dsp_init(1,0));
    assert(gw_audio_dsp_init(128,0));
    for(i=0;i<512;i++)pcm[i]=0;
    feed(1,0); f=gw_audio_dsp_latest();
    assert(f->valid && f->fft_count==1 && f->timestamp_ms==32);
    assert(f->rms==0 && f->total_energy==0 && f->peak_frequency_hz==0);
    for(i=0;i<5;i++) assert(f->band_ratio[i]==0 && isfinite(f->band_energy[i]));
    for(i=0;i<64;i++) assert(f->display_dbfs_centi[i]==-16000);

    assert(gw_audio_dsp_init(128,0)); signal(.5f,1000,0,0); feed(1,1000);
    f=gw_audio_dsp_latest(); assert(f->peak_frequency_hz==1000);
    assert(fabsf(f->rms-.35355f)<.001f);
    assert(fabsf(gw_audio_dsp_bin_amplitude(32)-.5f)<.001f);
    assert(fabsf(f->total_energy-.125f)<.001f && f->band_ratio[1]>.999f);
    assert(f->display_bin[7]==32); verify_reference(); first_energy=f->total_energy;
    assert(gw_audio_dsp_init(128,0)); signal(.25f,1000,0,0); feed(1,0);
    assert(fabsf(gw_audio_dsp_latest()->total_energy*4-first_energy)<.001f);

    assert(gw_audio_dsp_init(128,0)); signal(.25f,500,.25f,2000); feed(1,0); verify_reference();
    f=gw_audio_dsp_latest(); assert(f->band_energy[1]>.02f && f->band_energy[2]>.02f);
    { float sum=0; for(i=0;i<5;i++)sum+=f->band_ratio[i]; assert(fabsf(sum-1)<.00001f); }
    /* Nyquist occupies output[1], and must not receive the interior-bin factor 2. */
    assert(gw_audio_dsp_init(128,0)); for(i=0;i<512;i++)pcm[i]=(i&1)?-16384:16384;
    feed(1,0); verify_reference(); assert(gw_audio_dsp_latest()->peak_frequency_hz==8000);

    assert(gw_audio_dsp_init(128,0)); for(i=0;i<512;i++)pcm[i]=1234;
    feed(1,0); assert(gw_audio_dsp_latest()->total_energy<1e-10f);
    assert(gw_audio_dsp_latest()->rms>.03f);
    assert(gw_audio_dsp_init(128,0)); signal(.5f,1000,0,0);
    gw_audio_dsp_push(pcm,128,1,8); assert(!gw_audio_dsp_latest()->valid);
    gw_audio_dsp_push(pcm+128,128,3,24); assert(!gw_audio_dsp_latest()->valid);
    gw_audio_dsp_push(pcm+256,128,4,32); gw_audio_dsp_push(pcm+384,128,5,40);
    assert(!gw_audio_dsp_latest()->valid);
    gw_audio_dsp_push(pcm,128,6,48); assert(gw_audio_dsp_latest()->valid);
    assert(gw_audio_dsp_latest()->gap_count==1);

    { uint32_t random=12345;
      assert(gw_audio_dsp_init(128,0));
      for(i=0;i<512;i++){random=random*1664525u+1013904223u;pcm[i]=(int16_t)(random>>16);}
      feed(1,0); verify_reference(); f=gw_audio_dsp_latest();
      assert(isfinite(f->total_energy)&&f->total_energy>0);
    }
    assert(gw_audio_dsp_init(128,0)); signal(.5f,1000,0,0);
    for(i=0;i<300;i++) gw_audio_dsp_push(pcm+(i%4)*128,128,i+1,0xffffff00u+(i+1)*8);
    assert(gw_audio_dsp_latest()->gap_count==0 && gw_audio_dsp_latest()->fft_count==19);
    puts("audio_dsp: CMSIS FFT/DFT, RMS, bands, DC/Nyquist, noise, gaps, cadence, wrap OK");
    return 0;
}
