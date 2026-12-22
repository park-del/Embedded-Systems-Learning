/**
 ******************************************************************************
 * @file    gw_audio_dsp.c
 * @brief   CMSIS-DSP 连续音频频谱与频带能量
 * @details 去均值后使用周期 Hann；DC 不计入频带，Nyquist 单独处理。
 * @author  机械人的嵌入式之路
 * @date    2026.10.30
 ******************************************************************************
 */
#include "gw_audio_dsp.h"
#if defined(ARM_MATH_CM4)
#include "stm32f4xx.h"
#endif
#include "arm_math.h"
#include <math.h>
#include <string.h>

static arm_rfft_fast_instance_f32 s_fft;
static float s_input[512], s_output[512], s_normalized[256];
/* 周期 Hann，w[n] = 0.5 - 0.5 cos(2πn/512)，存放在 Flash。 */
static const float s_hann[512] = {
    0.000000000e+00f, 3.764908043e-05f, 1.505906519e-04f, 3.388077058e-04f, 6.022718974e-04f, 9.409435499e-04f,
    1.354771661e-03f, 1.843693909e-03f, 2.407636664e-03f, 3.046514999e-03f, 3.760232701e-03f, 4.548682286e-03f,
    5.411745018e-03f, 6.349290921e-03f, 7.361178806e-03f, 8.447256284e-03f, 9.607359798e-03f, 1.084131464e-02f,
    1.214893498e-02f, 1.353002390e-02f, 1.498437340e-02f, 1.651176448e-02f, 1.811196710e-02f, 1.978474029e-02f,
    2.152983213e-02f, 2.334697982e-02f, 2.523590970e-02f, 2.719633731e-02f, 2.922796741e-02f, 3.133049404e-02f,
    3.350360058e-02f, 3.574695976e-02f, 3.806023374e-02f, 4.044307415e-02f, 4.289512215e-02f, 4.541600845e-02f,
    4.800535344e-02f, 5.066276715e-02f, 5.338784940e-02f, 5.618018980e-02f, 5.903936783e-02f, 6.196495290e-02f,
    6.495650445e-02f, 6.801357194e-02f, 7.113569500e-02f, 7.432240345e-02f, 7.757321738e-02f, 8.088764722e-02f,
    8.426519385e-02f, 8.770534861e-02f, 9.120759342e-02f, 9.477140087e-02f, 9.839623426e-02f, 1.020815477e-01f,
    1.058267862e-01f, 1.096313857e-01f, 1.134947733e-01f, 1.174163672e-01f, 1.213955767e-01f, 1.254318027e-01f,
    1.295244373e-01f, 1.336728642e-01f, 1.378764585e-01f, 1.421345874e-01f, 1.464466094e-01f, 1.508118753e-01f,
    1.552297276e-01f, 1.596995011e-01f, 1.642205226e-01f, 1.687921112e-01f, 1.734135785e-01f, 1.780842286e-01f,
    1.828033579e-01f, 1.875702559e-01f, 1.923842047e-01f, 1.972444793e-01f, 2.021503478e-01f, 2.071010713e-01f,
    2.120959043e-01f, 2.171340946e-01f, 2.222148835e-01f, 2.273375058e-01f, 2.325011901e-01f, 2.377051587e-01f,
    2.429486279e-01f, 2.482308081e-01f, 2.535509039e-01f, 2.589081140e-01f, 2.643016316e-01f, 2.697306445e-01f,
    2.751943352e-01f, 2.806918807e-01f, 2.862224533e-01f, 2.917852200e-01f, 2.973793430e-01f, 3.030039800e-01f,
    3.086582838e-01f, 3.143414030e-01f, 3.200524817e-01f, 3.257906599e-01f, 3.315550733e-01f, 3.373448539e-01f,
    3.431591298e-01f, 3.489970253e-01f, 3.548576614e-01f, 3.607401553e-01f, 3.666436213e-01f, 3.725671702e-01f,
    3.785099100e-01f, 3.844709459e-01f, 3.904493799e-01f, 3.964443119e-01f, 4.024548390e-01f, 4.084800560e-01f,
    4.145190556e-01f, 4.205709283e-01f, 4.266347628e-01f, 4.327096457e-01f, 4.387946624e-01f, 4.448888964e-01f,
    4.509914298e-01f, 4.571013438e-01f, 4.632177182e-01f, 4.693396318e-01f, 4.754661628e-01f, 4.815963885e-01f,
    4.877293857e-01f, 4.938642309e-01f, 5.000000000e-01f, 5.061357691e-01f, 5.122706143e-01f, 5.184036115e-01f,
    5.245338372e-01f, 5.306603682e-01f, 5.367822818e-01f, 5.428986562e-01f, 5.490085702e-01f, 5.551111036e-01f,
    5.612053376e-01f, 5.672903543e-01f, 5.733652372e-01f, 5.794290717e-01f, 5.854809444e-01f, 5.915199440e-01f,
    5.975451610e-01f, 6.035556881e-01f, 6.095506201e-01f, 6.155290541e-01f, 6.214900900e-01f, 6.274328298e-01f,
    6.333563787e-01f, 6.392598447e-01f, 6.451423386e-01f, 6.510029747e-01f, 6.568408702e-01f, 6.626551461e-01f,
    6.684449267e-01f, 6.742093401e-01f, 6.799475183e-01f, 6.856585970e-01f, 6.913417162e-01f, 6.969960200e-01f,
    7.026206570e-01f, 7.082147800e-01f, 7.137775467e-01f, 7.193081193e-01f, 7.248056648e-01f, 7.302693555e-01f,
    7.356983684e-01f, 7.410918860e-01f, 7.464490961e-01f, 7.517691919e-01f, 7.570513721e-01f, 7.622948413e-01f,
    7.674988099e-01f, 7.726624942e-01f, 7.777851165e-01f, 7.828659054e-01f, 7.879040957e-01f, 7.928989287e-01f,
    7.978496522e-01f, 8.027555207e-01f, 8.076157953e-01f, 8.124297441e-01f, 8.171966421e-01f, 8.219157714e-01f,
    8.265864215e-01f, 8.312078888e-01f, 8.357794774e-01f, 8.403004989e-01f, 8.447702724e-01f, 8.491881247e-01f,
    8.535533906e-01f, 8.578654126e-01f, 8.621235415e-01f, 8.663271358e-01f, 8.704755627e-01f, 8.745681973e-01f,
    8.786044233e-01f, 8.825836328e-01f, 8.865052267e-01f, 8.903686143e-01f, 8.941732138e-01f, 8.979184523e-01f,
    9.016037657e-01f, 9.052285991e-01f, 9.087924066e-01f, 9.122946514e-01f, 9.157348062e-01f, 9.191123528e-01f,
    9.224267826e-01f, 9.256775966e-01f, 9.288643050e-01f, 9.319864281e-01f, 9.350434956e-01f, 9.380350471e-01f,
    9.409606322e-01f, 9.438198102e-01f, 9.466121506e-01f, 9.493372328e-01f, 9.519946466e-01f, 9.545839915e-01f,
    9.571048779e-01f, 9.595569258e-01f, 9.619397663e-01f, 9.642530402e-01f, 9.664963994e-01f, 9.686695060e-01f,
    9.707720326e-01f, 9.728036627e-01f, 9.747640903e-01f, 9.766530202e-01f, 9.784701679e-01f, 9.802152597e-01f,
    9.818880329e-01f, 9.834882355e-01f, 9.850156266e-01f, 9.864699761e-01f, 9.878510650e-01f, 9.891586854e-01f,
    9.903926402e-01f, 9.915527437e-01f, 9.926388212e-01f, 9.936507091e-01f, 9.945882550e-01f, 9.954513177e-01f,
    9.962397673e-01f, 9.969534850e-01f, 9.975923633e-01f, 9.981563061e-01f, 9.986452283e-01f, 9.990590565e-01f,
    9.993977281e-01f, 9.996611923e-01f, 9.998494093e-01f, 9.999623509e-01f, 1.000000000e+00f, 9.999623509e-01f,
    9.998494093e-01f, 9.996611923e-01f, 9.993977281e-01f, 9.990590565e-01f, 9.986452283e-01f, 9.981563061e-01f,
    9.975923633e-01f, 9.969534850e-01f, 9.962397673e-01f, 9.954513177e-01f, 9.945882550e-01f, 9.936507091e-01f,
    9.926388212e-01f, 9.915527437e-01f, 9.903926402e-01f, 9.891586854e-01f, 9.878510650e-01f, 9.864699761e-01f,
    9.850156266e-01f, 9.834882355e-01f, 9.818880329e-01f, 9.802152597e-01f, 9.784701679e-01f, 9.766530202e-01f,
    9.747640903e-01f, 9.728036627e-01f, 9.707720326e-01f, 9.686695060e-01f, 9.664963994e-01f, 9.642530402e-01f,
    9.619397663e-01f, 9.595569258e-01f, 9.571048779e-01f, 9.545839915e-01f, 9.519946466e-01f, 9.493372328e-01f,
    9.466121506e-01f, 9.438198102e-01f, 9.409606322e-01f, 9.380350471e-01f, 9.350434956e-01f, 9.319864281e-01f,
    9.288643050e-01f, 9.256775966e-01f, 9.224267826e-01f, 9.191123528e-01f, 9.157348062e-01f, 9.122946514e-01f,
    9.087924066e-01f, 9.052285991e-01f, 9.016037657e-01f, 8.979184523e-01f, 8.941732138e-01f, 8.903686143e-01f,
    8.865052267e-01f, 8.825836328e-01f, 8.786044233e-01f, 8.745681973e-01f, 8.704755627e-01f, 8.663271358e-01f,
    8.621235415e-01f, 8.578654126e-01f, 8.535533906e-01f, 8.491881247e-01f, 8.447702724e-01f, 8.403004989e-01f,
    8.357794774e-01f, 8.312078888e-01f, 8.265864215e-01f, 8.219157714e-01f, 8.171966421e-01f, 8.124297441e-01f,
    8.076157953e-01f, 8.027555207e-01f, 7.978496522e-01f, 7.928989287e-01f, 7.879040957e-01f, 7.828659054e-01f,
    7.777851165e-01f, 7.726624942e-01f, 7.674988099e-01f, 7.622948413e-01f, 7.570513721e-01f, 7.517691919e-01f,
    7.464490961e-01f, 7.410918860e-01f, 7.356983684e-01f, 7.302693555e-01f, 7.248056648e-01f, 7.193081193e-01f,
    7.137775467e-01f, 7.082147800e-01f, 7.026206570e-01f, 6.969960200e-01f, 6.913417162e-01f, 6.856585970e-01f,
    6.799475183e-01f, 6.742093401e-01f, 6.684449267e-01f, 6.626551461e-01f, 6.568408702e-01f, 6.510029747e-01f,
    6.451423386e-01f, 6.392598447e-01f, 6.333563787e-01f, 6.274328298e-01f, 6.214900900e-01f, 6.155290541e-01f,
    6.095506201e-01f, 6.035556881e-01f, 5.975451610e-01f, 5.915199440e-01f, 5.854809444e-01f, 5.794290717e-01f,
    5.733652372e-01f, 5.672903543e-01f, 5.612053376e-01f, 5.551111036e-01f, 5.490085702e-01f, 5.428986562e-01f,
    5.367822818e-01f, 5.306603682e-01f, 5.245338372e-01f, 5.184036115e-01f, 5.122706143e-01f, 5.061357691e-01f,
    5.000000000e-01f, 4.938642309e-01f, 4.877293857e-01f, 4.815963885e-01f, 4.754661628e-01f, 4.693396318e-01f,
    4.632177182e-01f, 4.571013438e-01f, 4.509914298e-01f, 4.448888964e-01f, 4.387946624e-01f, 4.327096457e-01f,
    4.266347628e-01f, 4.205709283e-01f, 4.145190556e-01f, 4.084800560e-01f, 4.024548390e-01f, 3.964443119e-01f,
    3.904493799e-01f, 3.844709459e-01f, 3.785099100e-01f, 3.725671702e-01f, 3.666436213e-01f, 3.607401553e-01f,
    3.548576614e-01f, 3.489970253e-01f, 3.431591298e-01f, 3.373448539e-01f, 3.315550733e-01f, 3.257906599e-01f,
    3.200524817e-01f, 3.143414030e-01f, 3.086582838e-01f, 3.030039800e-01f, 2.973793430e-01f, 2.917852200e-01f,
    2.862224533e-01f, 2.806918807e-01f, 2.751943352e-01f, 2.697306445e-01f, 2.643016316e-01f, 2.589081140e-01f,
    2.535509039e-01f, 2.482308081e-01f, 2.429486279e-01f, 2.377051587e-01f, 2.325011901e-01f, 2.273375058e-01f,
    2.222148835e-01f, 2.171340946e-01f, 2.120959043e-01f, 2.071010713e-01f, 2.021503478e-01f, 1.972444793e-01f,
    1.923842047e-01f, 1.875702559e-01f, 1.828033579e-01f, 1.780842286e-01f, 1.734135785e-01f, 1.687921112e-01f,
    1.642205226e-01f, 1.596995011e-01f, 1.552297276e-01f, 1.508118753e-01f, 1.464466094e-01f, 1.421345874e-01f,
    1.378764585e-01f, 1.336728642e-01f, 1.295244373e-01f, 1.254318027e-01f, 1.213955767e-01f, 1.174163672e-01f,
    1.134947733e-01f, 1.096313857e-01f, 1.058267862e-01f, 1.020815477e-01f, 9.839623426e-02f, 9.477140087e-02f,
    9.120759342e-02f, 8.770534861e-02f, 8.426519385e-02f, 8.088764722e-02f, 7.757321738e-02f, 7.432240345e-02f,
    7.113569500e-02f, 6.801357194e-02f, 6.495650445e-02f, 6.196495290e-02f, 5.903936783e-02f, 5.618018980e-02f,
    5.338784940e-02f, 5.066276715e-02f, 4.800535344e-02f, 4.541600845e-02f, 4.289512215e-02f, 4.044307415e-02f,
    3.806023374e-02f, 3.574695976e-02f, 3.350360058e-02f, 3.133049404e-02f, 2.922796741e-02f, 2.719633731e-02f,
    2.523590970e-02f, 2.334697982e-02f, 2.152983213e-02f, 1.978474029e-02f, 1.811196710e-02f, 1.651176448e-02f,
    1.498437340e-02f, 1.353002390e-02f, 1.214893498e-02f, 1.084131464e-02f, 9.607359798e-03f, 8.447256284e-03f,
    7.361178806e-03f, 6.349290921e-03f, 5.411745018e-03f, 4.548682286e-03f, 3.760232701e-03f, 3.046514999e-03f,
    2.407636664e-03f, 1.843693909e-03f, 1.354771661e-03f, 9.409435499e-04f, 6.022718974e-04f, 3.388077058e-04f,
    1.505906519e-04f, 3.764908043e-05f,
};
static float s_window_sum, s_window_sum_sq;
static uint32_t s_interval_samples, s_phase, s_fill, s_expected_sequence;
static uint32_t s_last_end_ms, s_rms_count;
static uint64_t s_sample_end;
static float s_rms_sum_sq;
static uint8_t s_started;
static gw_audio_features_t s_result;
static gw_signal_metric_t s_metrics[GW_DSP_METRIC_COUNT];
static uint32_t (*s_cycles)(void);

/* 读取可选的周期计数器。未接入计数器时返回 0。 */
static uint32_t cycles_now(void) { return s_cycles ? s_cycles() : 0u; }
/* 按无符号差值累计 DSP 阶段周期，可跨 32 位计数回绕。 */
static void metric(unsigned stage, uint32_t start)
{
    uint32_t duration = cycles_now() - start;
    gw_signal_metric_t *m = &s_metrics[stage];
    if ((m->count == 0u) || (duration < m->min_cycles)) m->min_cycles = duration;
    if (duration > m->max_cycles) m->max_cycles = duration;
    m->total_cycles += duration;
    m->count++;
}

/* 初始化 512 点实数 FFT，预先计算 Hann 幅值和功率归一化系数。 */
int gw_audio_dsp_init(uint32_t interval_ms, uint32_t (*cycles)(void))
{
    unsigned i;
    if ((interval_ms < 32u) || (interval_ms > 10000u)) return 0;
    memset(&s_result, 0, sizeof(s_result));
    memset(s_metrics, 0, sizeof(s_metrics));
    s_window_sum = 0.0f; s_window_sum_sq = 0.0f;
    for (i = 0; i < 512u; i++) {
        s_window_sum += s_hann[i];
        s_window_sum_sq += s_hann[i] * s_hann[i];
    }
    s_interval_samples = interval_ms * 16u;
    s_phase = 0u; s_fill = 0u; s_started = 0u;
    s_sample_end = 0u; s_rms_count = 0u; s_rms_sum_sq = 0.0f;
    s_cycles = cycles;
    return arm_rfft_fast_init_f32(&s_fft, 512u) == ARM_MATH_SUCCESS;
}

/* 从实数 FFT 紧凑输出还原单边功率，DC 和 Nyquist 不乘 2。 */
float gw_audio_dsp_bin_power(uint16_t bin)
{
    float real, imaginary = 0.0f, factor = 1.0f;
    if (bin > 256u) return 0.0f;
    if (bin == 0u) real = s_output[0];
    else if (bin == 256u) real = s_output[1];
    else { real = s_output[2u * bin]; imaginary = s_output[2u * bin + 1u]; factor = 2.0f; }
    return factor * (real * real + imaginary * imaginary) / (512.0f * s_window_sum_sq);
}

/* 读取单边幅值，按 Hann 系数和补偿相干增益。 */
float gw_audio_dsp_bin_amplitude(uint16_t bin)
{
    float real, imaginary = 0.0f, factor = 1.0f;
    if (bin > 256u) return 0.0f;
    if (bin == 0u) real = s_output[0];
    else if (bin == 256u) real = s_output[1];
    else { real = s_output[2u * bin]; imaginary = s_output[2u * bin + 1u]; factor = 2.0f; }
    return factor * sqrtf(real * real + imaginary * imaginary) / s_window_sum;
}

/* 对单帧去均值并加窗，提取主峰、频带功率和压缩显示频点。 */
static void analyze(uint32_t end_ms)
{
    uint32_t start;
    float mean = 0.0f, peak = 0.0f;
    unsigned i, band;
    start = cycles_now();
    for (i = 0u; i < 512u; i++) mean += s_input[i];
    mean /= 512.0f;
    for (i = 0u; i < 512u; i++) s_input[i] = (s_input[i] - mean) * s_hann[i];
    metric(GW_DSP_HANN, start);
    start = cycles_now();
    arm_rfft_fast_f32(&s_fft, s_input, s_output, 0u);
    metric(GW_DSP_FFT, start);
    start = cycles_now();
    memset(s_result.band_energy, 0, sizeof(s_result.band_energy));
    s_result.total_energy = 0.0f; s_result.peak_frequency_hz = 0.0f;
    /* 1..256 分为 64 组，每组保留真实最大 bin，包含 Nyquist。 */
    for (i = 0u; i < 64u; i++) {
        unsigned bin, selected = 4u * i + 1u;
        float group_peak = -1.0f;
        /* 显示每组只保留峰值频点，频带功率仍累加组内所有频点。 */
        for (bin = 4u * i + 1u; bin <= 4u * i + 4u; bin++) {
            float frequency = (float)bin * 31.25f;
            float power = gw_audio_dsp_bin_power((uint16_t)bin);
            band = frequency < 500.0f ? 0u : frequency < 1500.0f ? 1u :
                   frequency < 3000.0f ? 2u : frequency < 5000.0f ? 3u : 4u;
            s_result.band_energy[band] += power;
            s_result.total_energy += power;
            if (power > group_peak) { group_peak = power; selected = bin; }
            if (power > peak) { peak = power; s_result.peak_frequency_hz = frequency; }
        }
        s_result.display_bin[i] = (uint16_t)selected;
        s_result.display_dbfs_centi[i] = (int16_t)(1000.0f * log10f(fmaxf(group_peak, 1.0e-16f)));
    }
    for (i = 0u; i < 5u; i++) s_result.band_ratio[i] = s_result.total_energy > 1.0e-16f ?
        s_result.band_energy[i] / s_result.total_energy : 0.0f;
    s_result.timestamp_ms = end_ms;
    s_result.sample_end = s_sample_end;
    s_result.rms = s_rms_count ? sqrtf(s_rms_sum_sq / (float)s_rms_count) : 0.0f;
    s_rms_count = 0u; s_rms_sum_sq = 0.0f;
    s_result.fft_count++;
    s_result.valid = 1u;
    metric(GW_DSP_BANDS, start);
}

/* 归一化连续 PCM，按采样计数推进 FFT 与 RMS 统计。序号跳变会重新起算。 */
int gw_audio_dsp_push(const int16_t *pcm, uint16_t count, uint32_t sequence, uint32_t end_ms)
{
    uint32_t start = cycles_now(), stage_start;
    float block_rms;
    unsigned i, position;
    int produced = 0;
    if ((pcm == 0) || (count == 0u) || (count > 256u)) return 0;
    if (s_started && ((sequence != s_expected_sequence) ||
        ((uint32_t)(end_ms - s_last_end_ms) > 100u))) {
        s_fill = 0u; s_phase = 0u;
        s_result.valid = 0u; s_result.gap_count++;
        s_rms_count = 0u; s_rms_sum_sq = 0.0f;
    }
    s_started = 1u; s_expected_sequence = sequence + 1u; s_last_end_ms = end_ms;
    stage_start = cycles_now();
    for (i = 0u; i < count; i++) s_normalized[i] = (float)pcm[i] / 32768.0f;
    metric(GW_DSP_NORMALIZE, stage_start);
    position=0u;
    /* 按 FFT 帧边界或统计周期边界拆开同一 PCM 块，避免一个片段跨越不同阶段。 */
    while(position<count) {
        unsigned remaining=count-position;
        unsigned boundary=(s_phase<512u) ? 512u-s_phase : s_interval_samples-s_phase;
        unsigned length=remaining<boundary?remaining:boundary;
        stage_start=cycles_now();
        arm_rms_f32(s_normalized+position,length,&block_rms);
        s_rms_sum_sq+=block_rms*block_rms*(float)length;
        s_rms_count+=length;
        metric(GW_DSP_RMS,stage_start);
        if(s_phase<512u) {
            memcpy(s_input+s_fill,s_normalized+position,length*sizeof(float));
            s_fill+=length;
        }
        s_sample_end+=length;
        s_phase+=length;
        position+=length;
        if(s_fill==512u) {
            analyze(end_ms-(uint32_t)((count-position)/16u));
            s_fill=0u;
            produced=1;
        }
        if(s_phase>=s_interval_samples) s_phase=0u;
    }
    s_result.input_samples += count;
    metric(GW_DSP_PROCESS, start);
    return produced;
}

/* 返回 DSP 内部最新结果地址，下一次分析可能覆盖内容。 */
const gw_audio_features_t *gw_audio_dsp_latest(void) { return &s_result; }
/* 返回内部 DSP 周期统计数组，按阶段索引。 */
const gw_signal_metric_t *gw_audio_dsp_metrics(void) { return s_metrics; }
