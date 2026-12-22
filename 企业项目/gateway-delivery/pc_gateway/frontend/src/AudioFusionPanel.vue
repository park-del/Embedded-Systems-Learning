<template>
  <section class="fusion-section" aria-label="声振融合分析">
    <div class="fusion-heading">
      <h3><Activity :size="17" aria-hidden="true" />声振融合分析</h3>
      <span><Clock3 :size="13" aria-hidden="true" />1 秒分析窗口 · {{ windowLabel }}</span>
    </div>
    <div class="fusion-grid">
      <article class="fusion-card vibration-card">
        <header class="card-header">
          <h4><Activity :size="17" aria-hidden="true" />振动 RMS 趋势</h4>
          <span class="state-pill" :data-state="analysis.vibrationValid ? 'NORMAL' : ''">{{ axisStatus }}</span>
        </header>
        <div class="vibration-reading">
          <div>
            <span>三轴合成 RMS</span>
            <strong>{{ vibrationRms }} <small>mg</small></strong>
          </div>
          <span>ADXL345 · 最近 2 分钟</span>
        </div>
        <div class="vibration-plot">
          <div ref="chartEl" v-show="hasTrend" class="vibration-chart" role="img" aria-label="最近两分钟振动合成 RMS 趋势，单位 mg"></div>
          <div v-if="!hasTrend" class="vibration-empty">等待有效振动窗口</div>
        </div>
        <div class="vibration-axes">
          <div v-for="(axis, index) in ['X', 'Y', 'Z']" :key="axis">
            <span><i aria-hidden="true"></i>{{ axis }} 轴</span>
            <strong>{{ analysis.axes ? analysis.axes[index].toFixed(1) : '—' }} <small>mg</small></strong>
          </div>
        </div>
        <p class="window-caption">三轴去均值 RMS · 每个圆点代表一个有效窗口</p>
      </article>
      <article class="fusion-card decision-card" :data-state="fusionTone">
        <header class="card-header">
          <h4><Gauge :size="17" aria-hidden="true" />融合异常判定</h4>
          <span class="state-pill" :data-state="fusionTone">{{ fusionLabel }}</span>
        </header>
        <div class="score-focus" :class="{ 'score-focus-scaled': model }">
          <div class="score-top">
            <span>综合异常评分</span>
            <strong>{{ displayScore(2) }} <small v-if="model && scoreValues[2] != null">/ 100</small></strong>
          </div>
          <template v-if="model">
            <div class="score-track" aria-hidden="true">
              <div v-if="scoreValues[2] != null" class="score-fill" :style="{ width: `${scoreValues[2]}%` }"></div>
              <i></i>
            </div>
            <div class="score-scale"><span>0</span><span>红色门限 &gt; 80</span><span>100</span></div>
          </template>
        </div>
        <dl class="channel-scores">
          <div v-for="(channel, index) in channels" :key="channel.title" :data-hit="channel.hit === true">
            <dt>{{ channel.title }}<span :class="{ valid: channel.valid }">{{ inputStatus(channel.valid) }}</span></dt>
            <dd>{{ displayScore(index === 0 ? 0 : 1) }}<small v-if="model">{{ hitLabel(channel.hit) }}</small></dd>
          </div>
        </dl>
        <p v-if="!model || analysis.state === 'SENSOR_INVALID' || !model.calibrated" class="window-caption">{{ hint }}</p>
        <div v-if="model" class="model-details">
          <header><h5>频带相对基线变化</h5><span>RMS {{ displayModelScore(model.rms_score) }} · FFT {{ displayModelScore(model.fft_score) }}</span></header>
          <dl class="band-deltas">
            <div v-for="(band, i) in SPECTRUM_BANDS" :key="band.range">
              <dt>{{ band.range }}</dt><dd>{{ deltaLabel(model.band_delta_db?.[i]) }}</dd>
            </div>
          </dl>
          <div class="fusion-meta">
            <span>联合命中 <b>{{ model.hit_windows }}/{{ model.confirm_windows }}</b></span>
            <span>双路有效窗口 <b>{{ model.valid_windows }}/{{ model.history_windows }}</b></span>
          </div>
          <div class="window-line trial-calibration">
            <span>正常工况基线 <b :class="{ valid: baseline === '已标定' }">{{ baseline }}</b> · {{ model.baseline_count ?? 0 }} 窗</span>
            <el-button size="small" :loading="starting" :disabled="model.calibrating || analysis.state === 'ALARM' || !analysis.audioValid || !analysis.vibrationValid" @click="startBaseline">采集设备基线</el-button>
          </div>
        </div>
        <div v-else class="leak-trial" :data-tone="trialTone">
          <header>
            <h5>500–1500 Hz 声振试判</h5>
            <span class="state-pill" :data-state="trialTone">{{ trialLabel }}</span>
          </header>
          <template v-if="trial">
            <dl class="score-list trial-values">
              <div :class="{ 'trial-hit-row': trialAudioHit }"><dt>水音频带占比</dt><dd>{{ measurement(trial.band_pct, '%') }} / ≥ {{ trial.band_pct_limit }}%</dd></div>
              <div :class="{ 'trial-hit-row': trialAudioHit }"><dt>频带能量估算</dt><dd>{{ measurement(trial.band_estimate_dbfs, ' dBFS') }} / ≥ {{ trial.band_dbfs_limit.toFixed(1) }} dBFS</dd></div>
              <div><dt>振动合成 RMS</dt><dd><span :class="{ 'previous-reading': previousVibration }">{{ measurement(trial.vibration_rms_mg ?? previousVibration?.rms ?? null, ' mg') }}<small v-if="previousVibration"> 上次有效</small></span> / {{ limit(trial.vibration_rms_limit_mg) }}</dd></div>
              <div><dt>振动最大轴峰峰值</dt><dd><span :class="{ 'previous-reading': previousVibration }">{{ measurement(trial.vibration_p2p_mg ?? previousVibration?.p2p ?? null, ' mg') }}<small v-if="previousVibration"> 上次有效</small></span> / {{ limit(trial.vibration_p2p_limit_mg) }}</dd></div>
            </dl>
            <p v-if="trial.vibration_rms_mg === null" class="window-caption">
              本窗口振动无有效值（{{ analysis.window?.vibration_samples ?? 0 }} 组 XYZ）<template v-if="previousVibration"> · 上次有效值接收于 {{ previousVibrationTime }}</template>
            </p>
            <div class="fusion-meta">
              <span>水音 {{ hitLabel(trial.audio_hit) }}</span>
              <span v-if="analysis.trialVibrationHit" class="trial-motion-hit">检测到晃动</span>
              <span v-else>振动 {{ hitLabel(trial.vibration_hit) }}</span>
              <span>连续双路命中 {{ trial.consecutive_windows }}/{{ trial.confirm_windows }}</span>
            </div>
          </template>
          <div class="window-line trial-calibration">
            <span>{{ trial ? `正常工况标定 ${trial.baseline_windows}/${trial.baseline_target} · ${calibrationLabel}` : '等待后端试判结果' }}</span>
            <el-button size="small" :loading="starting" :disabled="!trial || trial.state === 'INCOMPLETE' || trial.calibrating" @click="startBaseline">采集正常基线</el-button>
          </div>
          <p class="window-caption">离线漏水参考 {{ trialReference }} · 跳过的 1 秒窗口不计入连续命中</p>
        </div>
      </article>
    </div>
  </section>
</template>

<script setup lang="ts">
import { computed, nextTick, onBeforeUnmount, onMounted, ref, watch } from 'vue'
import * as echarts from 'echarts'
import { ElMessage, ElMessageBox } from 'element-plus'
import { Activity, Clock3, Gauge } from 'lucide-vue-next'
import { apiPost } from './api'
import { FUSION_LABELS, formatFusionScore, formatSignalWindow, fusionScoreValues, type SignalAnalysis } from './audioFusion'
import { SPECTRUM_BANDS, type LeakTrialState } from './audioSpectrum'

const props = defineProps<{ deviceId: string; online: boolean; analysis: SignalAnalysis }>()
const analysis = computed(() => props.analysis)
const windowLabel = computed(() => analysis.value.window ? formatSignalWindow(analysis.value.window) : '—')
const inputStatus = (valid: boolean) => valid ? '有效' : analysis.value.window ? '无效' : '缺失'
const axisStatus = computed(() => '三轴' + inputStatus(analysis.value.vibrationValid))
const vibrationRms = computed(() => analysis.value.axes ? Math.hypot(...analysis.value.axes).toFixed(1) : '—')
const baseline = computed(() => {
  const window = analysis.value.window
  if (!window) return '—'
  if (window.calibrating) return '标定中'
  return window.calibrated === true ? '已标定' : '未标定'
})
const hint = computed(() => {
  const { state, window } = analysis.value
  if (!props.online) return '设备离线，等待新的声振窗口'
  if (state === 'WAITING') return '等待设备上报 1 秒声振窗口'
  if (state === 'SENSOR_INVALID') return analysis.value.model ? '当前窗口无法完成联合判定' : '采样缺失、超时或窗口无效，暂不显示评分'
  if (state === 'DISABLED') return '当前使用设备原有阈值报警'
  if (window?.calibrating) return '正在采集正常工况基线'
  if (state === 'UNCALIBRATED') return '完成基线标定后显示评分'
  return '评分来自设备同一声振窗口'
})
const model = computed(() => analysis.value.model)
const channels = computed(() => [
  { title: '水音异常评分', valid: analysis.value.audioValid, hit: model.value?.audio_hit ?? null },
  { title: '振动异常评分', valid: analysis.value.vibrationValid, hit: model.value?.vibration_hit ?? null },
])
const displayModelScore = (value: number | null | undefined) => value == null ? '—' : value.toFixed(1)
const deltaLabel = (value: number | undefined) => value === undefined ? '—' : `${value > 0 ? '+' : ''}${value.toFixed(1)} dB`
const scoreValues = computed(() => fusionScoreValues(analysis.value))
const displayScore = (index: 0 | 1 | 2) => formatFusionScore(analysis.value, index)
const trial = computed(() => analysis.value.trial)
const previousVibration = computed(() => analysis.value.previousTrialVibration)
const previousVibrationTime = computed(() => previousVibration.value
  ? new Date(previousVibration.value.received).toLocaleTimeString('zh-CN', { hour12: false }) : '')
const trialLabels: Record<LeakTrialState, string> = {
  INCOMPLETE: '数据不完整', CALIBRATING: '标定中', WAITING_BASELINE: '待正常基线',
  DUAL_MATCH: '声振联合命中', DUAL_PENDING: '双路命中待确认', AUDIO_ONLY: '疑似水音异常',
  VIBRATION_ONLY: '仅检测到晃动', NO_MATCH: '试判未命中'
}
const trialAudioHit = computed(() => analysis.value.trialAudioHit)
const trialLabel = computed(() => {
  if (!trial.value) return '等待试判数据'
  if (trialAudioHit.value && ['INCOMPLETE', 'WAITING_BASELINE', 'CALIBRATING'].includes(trial.value.state)) {
    return '水音命中 · 待联合确认'
  }
  if (analysis.value.trialVibrationHit && trial.value.state === 'INCOMPLETE') return '振动命中 · 待水音确认'
  return trialLabels[trial.value.state]
})
const trialTone = computed(() => {
  if (model.value) {
    return analysis.value.modelTone === 'alarm' ? 'ALARM'
      : analysis.value.modelTone === 'suspect' ? 'SUSPECT' : ''
  }
  return trialAudioHit.value && analysis.value.trialVibrationHit ? 'ALARM'
    : trialAudioHit.value || analysis.value.trialVibrationHit ? 'SUSPECT' : ''
})
const fusionTone = computed(() => model.value ? trialTone.value || (analysis.value.state === 'NORMAL' ? 'NORMAL' : '') : analysis.value.state)
const fusionLabel = computed(() => {
  const { state, modelTone, trialAudioHit, trialVibrationHit } = analysis.value
  if (model.value) {
    if (modelTone === 'alarm') return state === 'ALARM' ? '声振联合试判已确认' : '综合分超过 80'
    if (modelTone === 'suspect') return trialAudioHit ? '仅水音命中' : '仅振动命中'
    if (trialAudioHit && trialVibrationHit) return '双路命中 · 综合分未超过 80'
    if (state === 'ALARM') return '联合试判已确认 · 等待恢复'
  }
  return FUSION_LABELS[state]
})
const trialReference = 'F407_1 #2203412660'
const calibrationLabel = computed(() => trial.value?.calibrating ? '采样中'
  : trial.value?.calibration_expired ? '超时，请重新采集'
  : trial.value?.vibration_rms_limit_mg != null ? '已完成' : '待采集')
const measurement = (value: number | null, unit: string) => value == null ? '—' : value.toFixed(1) + unit
const limit = (value: number | null) => value == null ? '待标定' : `> ${value.toFixed(1)} mg`
const hitLabel = (hit: boolean | null) => hit == null ? '待判定' : hit ? '命中' : '未命中'
const starting = ref(false)

async function startBaseline() {
  const deviceId = props.deviceId
  const useMcu = model.value !== undefined
  try {
    const storage = useMcu ? '设备重启后需要重采' : '后端重启后需要重采'
    await ElMessageBox.confirm(`请确认当前管道无漏水，设备处于要标定的正常工况。将重新采集 30 个有效窗口，${storage}。`,
      '采集正常工况基线', { confirmButtonText: '开始采集', cancelButtonText: '取消' })
  } catch { return }
  if (deviceId !== props.deviceId) return
  starting.value = true
  try {
    const endpoint = useMcu ? 'calibration?windows=30' : 'leak-trial/baseline'
    await apiPost(`/api/devices/${encodeURIComponent(deviceId)}/signal/${endpoint}`, {})
    ElMessage.success('已开始采集正常工况基线')
  } catch (error) {
    ElMessage.error(error instanceof Error ? error.message : '未能开始标定')
  } finally {
    starting.value = false
  }
}

const hasTrend = computed(() => analysis.value.trend.some(([, value]) => value !== null))
const chartEl = ref<HTMLDivElement>()
const chartSignature = computed(() => JSON.stringify(analysis.value.trend))
let chart: echarts.ECharts | undefined, observer: ResizeObserver | undefined
let disposed = false

async function drawTrend() {
  if (!hasTrend.value) { chart?.clear(); return }
  await nextTick()
  if (disposed || !chartEl.value || !hasTrend.value) return
  const points = analysis.value.trend
  chart ??= echarts.init(chartEl.value)
  chart.setOption({
    animation: false,
    grid: { top: 15, left: 42, right: 22, bottom: 27 },
    tooltip: { trigger: 'axis', valueFormatter: (value: unknown) => typeof value === 'number' ? value.toFixed(1) + ' mg' : '无有效数据' },
    xAxis: { type: 'time', axisLabel: { color: '#89b9ca', fontSize: 10, hideOverlap: true },
      axisLine: { lineStyle: { color: '#234453' } }, splitLine: { show: false } },
    yAxis: { type: 'value', min: 0, splitNumber: 3,
      axisLabel: { color: '#89b9ca', fontSize: 10 }, splitLine: { lineStyle: { color: '#1b3745' } } },
    series: [{ name: '振动 RMS', type: 'line', data: points, connectNulls: true,
      symbol: 'circle', symbolSize: 5,
      itemStyle: { color: '#b4bbff', borderColor: '#242b58', borderWidth: 1 },
      lineStyle: { color: '#a8b4ff', width: 2 },
      areaStyle: { color: new echarts.graphic.LinearGradient(0, 0, 0, 1, [
        { offset: 0, color: 'rgba(151, 162, 255, .34)' },
        { offset: 1, color: 'rgba(151, 162, 255, .02)' },
      ]) } }]
  }, true)
  chart.resize()
}

watch(chartSignature, () => void drawTrend(), { flush: 'post' })
onMounted(() => {
  observer = new ResizeObserver(() => chart?.resize())
  if (chartEl.value) observer.observe(chartEl.value)
  void drawTrend()
})
onBeforeUnmount(() => { disposed = true; observer?.disconnect(); chart?.dispose() })
</script>

<style scoped>
.fusion-section { --muted: #9ab4c7; --line: #244052; color: #e7f5ff; }
.fusion-heading, .fusion-card header, .window-line {
  display: flex; align-items: center; justify-content: space-between; flex-wrap: wrap; gap: 7px 12px;
}
.fusion-heading { margin-bottom: 10px; }
.fusion-heading h3, .card-header h4 {
  display: flex; align-items: center; gap: 8px; margin: 0; color: #e9f8ff; font-size: 15px;
}
.fusion-heading h3 svg { color: #56cfe2; }
.fusion-heading > span { display: inline-flex; align-items: center; gap: 6px; color: var(--muted); font-size: 12px; }
.fusion-grid { display: grid; grid-template-columns: minmax(0, 1.12fr) minmax(0, 1fr); gap: 14px; }
.fusion-card {
  min-width: 0; padding: 15px; border: 1px solid var(--line); border-radius: 9px;
  background: linear-gradient(165deg, #0d2534, #081b28 75%);
}
.vibration-card { display: flex; flex-direction: column; }
.vibration-card h4 svg { color: #adb6ff; }
.decision-card { --score-accent: #63cddd; }
.decision-card[data-state="NORMAL"] { --score-accent: #80dfab; }
.decision-card[data-state="SUSPECT"] { --score-accent: #ffce77; border-color: #826334; }
.decision-card[data-state="ALARM"] { --score-accent: #ff8b93; border-color: #aa515e; }
.decision-card h4 svg { color: var(--score-accent); }
.window-line, .window-caption, .fusion-meta { color: var(--muted); font-size: 12px; }
.window-caption { margin: 9px 0 0; }
.vibration-reading {
  display: flex; align-items: flex-end; flex-wrap: wrap; justify-content: space-between;
  gap: 4px 12px; margin: 12px 0 8px; color: var(--muted); font-size: 12px;
}
.vibration-reading strong, .score-top strong {
  display: block; margin-top: 3px; color: #edf4ff; font-size: 30px; line-height: 1.08;
  font-weight: 650; font-variant-numeric: tabular-nums;
}
.vibration-reading small, .score-top small, .vibration-axes small { color: var(--muted); font-size: 11px; }
.vibration-plot {
  display: grid; grid-template-columns: minmax(0, 1fr); flex: 1; min-height: 148px;
  margin-bottom: 10px; overflow: hidden; border-radius: 6px;
  border: 1px solid #263752; background: #081925;
}
.vibration-chart { min-height: 148px; }
.vibration-empty { display: grid; place-items: center; min-height: 148px; color: var(--muted); font-size: 12px; }
.vibration-axes { display: grid; grid-template-columns: repeat(3, minmax(0, 1fr)); gap: 8px; }
.vibration-axes > div, .channel-scores > div, .band-deltas > div {
  padding: 7px 9px; border: 1px solid var(--line); border-radius: 6px; background: #0b202e;
}
.vibration-axes span { display: flex; align-items: center; gap: 6px; color: var(--muted); font-size: 12px; }
.vibration-axes i { width: 6px; height: 6px; border-radius: 50%; background: #adb6ff; }
.vibration-axes strong { display: block; margin-top: 3px; font-size: 16px; font-variant-numeric: tabular-nums; }
.score-focus { margin: 10px 0 8px; padding: 9px 11px; border: 1px solid var(--line); border-radius: 7px; background: #081925; }
.score-focus-scaled { box-shadow: inset 3px 0 var(--score-accent); }
.score-top { display: flex; align-items: center; justify-content: space-between; gap: 6px; }
.score-top span { font-size: 13px; font-weight: 600; }
.score-top strong { margin: 0; color: var(--score-accent); }
.score-track { position: relative; height: 5px; margin: 9px 0 5px; border-radius: 5px; background: #213a4b; }
.score-fill { height: 100%; border-radius: inherit; background: var(--score-accent); }
.score-track i { position: absolute; inset: -2px auto -2px 80%; width: 1px; background: #e5989c; }
.score-scale { position: relative; display: flex; justify-content: space-between; color: var(--muted); font-size: 10px; }
.score-scale span:nth-child(2) { position: absolute; left: 80%; transform: translateX(-50%); white-space: nowrap; }
.channel-scores { display: grid; grid-template-columns: repeat(2, minmax(0, 1fr)); gap: 8px; margin: 0; }
.channel-scores dt, .channel-scores dd { display: flex; align-items: baseline; flex-wrap: wrap; justify-content: space-between; gap: 3px 6px; }
.channel-scores dt { font-size: 12px; }
.channel-scores dd { margin: 4px 0 0; font-size: 17px; font-weight: 600; font-variant-numeric: tabular-nums; }
.channel-scores small, .channel-scores dt span { color: var(--muted); font-size: 11px; font-weight: 400; }
.channel-scores [data-hit="true"] small { color: var(--score-accent); font-weight: 600; }
.model-details { margin-top: 11px; }
.model-details header span { color: var(--muted); font-size: 11px; }
.model-details h5 { margin: 0; font-size: 12px; }
.band-deltas { display: grid; grid-template-columns: repeat(auto-fit, minmax(82px, 1fr)); gap: 5px; margin: 7px 0; }
.band-deltas > div { padding: 5px 6px; text-align: center; }
.band-deltas dt { color: var(--muted); font-size: 10px; white-space: nowrap; }
.band-deltas dd { margin: 3px 0 0; font-size: 12px; font-variant-numeric: tabular-nums; }
.score-list { margin: 5px 0 8px; }
.score-list > div { display: flex; justify-content: space-between; align-items: center; gap: 8px; min-height: 25px; font-size: 12px; }
.score-list dd { margin: 0; font-variant-numeric: tabular-nums; }
.state-pill { display: inline-flex; align-items: center; gap: 5px; padding: 3px 8px; border-radius: 10px; background: #243847; color: #d0dce5; font-size: 11px; }
.state-pill::before { content: ''; width: 5px; height: 5px; border-radius: 50%; background: currentColor; }
.state-pill[data-state="NORMAL"] { background: #123b30; color: #79e2ac; }
.state-pill[data-state="SUSPECT"] { background: #493819; color: #ffcf78; }
.state-pill[data-state="ALARM"] { background: #512a32; color: #ff9b9e; }
.fusion-meta { display: flex; flex-wrap: wrap; gap: 4px 12px; }
.fusion-meta b { font-weight: 500; color: #d0dce5; }
.valid, .channel-scores dt span.valid { color: #79e2ac; }
.leak-trial { margin-top: 10px; padding-top: 9px; border-top: 1px solid #234453; }
.leak-trial[data-tone="SUSPECT"] { border-top-color: #b47a2b; }
.leak-trial[data-tone="ALARM"] { --trial-hit-color: #ff9b9e; border-top-color: #ff7581; }
.leak-trial h5 { margin: 0; color: #dff7ff; font-size: 12px; }
.trial-values dd { font-size: 12px; text-align: right; }
.trial-values .previous-reading { color: #8bb9ca; }
.previous-reading small { font-size: 10px; }
.trial-values .trial-hit-row, .trial-values .trial-hit-row dd, .trial-motion-hit { color: var(--trial-hit-color, #ffcf81); }
.trial-motion-hit { font-weight: 600; }
.trial-calibration { margin: 9px 0 0; padding-top: 8px; border-top: 1px solid var(--line); }
.trial-calibration .el-button {
  --el-button-bg-color: #102d3d; --el-button-border-color: #385c70; --el-button-text-color: #cae8f4;
  --el-button-hover-bg-color: #1a3b4d; --el-button-hover-border-color: #5c9bb1; --el-button-hover-text-color: #effbff;
  --el-button-disabled-bg-color: #12232f; --el-button-disabled-border-color: #263b47; --el-button-disabled-text-color: #8299a7;
}
@media (max-width: 900px) { .fusion-grid { grid-template-columns: minmax(0, 1fr); gap: 10px; } }
@media (max-width: 480px) { .fusion-card { padding: 11px; } .band-deltas { grid-template-columns: repeat(auto-fit, minmax(76px, 1fr)); } }
</style>
