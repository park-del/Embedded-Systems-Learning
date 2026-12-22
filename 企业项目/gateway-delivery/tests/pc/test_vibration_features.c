/**
 ******************************************************************************
 * @file    test_vibration_features.c
 * @brief   振动统计与 FIFO 时间估计回归
 * @details 合成信号检查重力去除、峰峰值、无效值、批间连续和回绕。
 * @author  机械人的嵌入式之路
 * @date    2026.10.30
 ******************************************************************************
 */
#include "gw_vibration_features.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
int main(void)
{
    gw_vibration_accumulator_t a;
    gw_vibration_features_t f;
    gw_vibration_clock_t clock={0};
    gw_vibration_batch_t batch;
    float xyz[3];unsigned i;
    gw_vibration_reset(&a);gw_vibration_finish(&a,&f);assert(!f.valid);
    xyz[0]=0;xyz[1]=0;xyz[2]=1;
    for(i=0;i<100;i++)gw_vibration_add(&a,xyz);
    gw_vibration_finish(&a,&f);assert(f.valid&&f.total_rms_g==0&&f.p2p_g[2]==0);
    gw_vibration_reset(&a);
    for(i=0;i<100;i++) {
        xyz[0]=.1f*sinf(6.28318530718f*10*i/100);xyz[1]=0;xyz[2]=1;
        gw_vibration_add(&a,xyz);
    }
    gw_vibration_finish(&a,&f);assert(fabsf(f.rms_g[0]-.0707107f)<.00001f);
    assert(f.rms_g[2]==0&&f.p2p_g[0]>.19f&&f.p2p_g[0]<.20f);
    xyz[0]=NAN;gw_vibration_add(&a,xyz);gw_vibration_finish(&a,&f);assert(!f.valid);
    assert(!gw_vibration_batch_begin(&clock,100,10,100,0,&batch));
    assert(gw_vibration_batch_timestamp(&batch,0)==5);
    assert(gw_vibration_batch_timestamp(&batch,9)==95);
    assert(!gw_vibration_batch_begin(&clock,203,9,100,0,&batch));
    assert(gw_vibration_batch_timestamp(&batch,0)==105);
    assert(gw_vibration_batch_timestamp(&batch,8)==197);
    assert(gw_vibration_batch_begin(&clock,303,10,100,1,&batch));
    assert(batch.start_ms==203);
    assert(gw_vibration_batch_begin(&clock,603,10,100,1,&batch));
    assert(batch.start_ms==503);
    clock.initialized=0;
    assert(!gw_vibration_batch_begin(&clock,0xfffffff0u,2,100,0,&batch));
    assert(gw_vibration_batch_timestamp(&batch,0)==0xffffffe1u);
    assert(!gw_vibration_batch_begin(&clock,4,2,100,0,&batch));
    assert(gw_vibration_batch_timestamp(&batch,0)==0xfffffff5u);
    assert(gw_vibration_batch_timestamp(&batch,1)==0xffffffffu);
    puts("vibration_features: gravity removal, RMS/P2P, invalid input, FIFO anchors and wrap OK");
    return 0;
}
