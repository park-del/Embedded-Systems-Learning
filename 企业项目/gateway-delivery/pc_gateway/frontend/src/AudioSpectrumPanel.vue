<template>
  <section class="spectrum-layout" aria-label="水音频谱与频带能量">
    <article class="spectrum-card fft-card">
      <header>
        <h3><AudioLines :size="17" aria-hidden="true" />FFT 频谱</h3>
        <div v-if="frame" class="fft-meta">
          <span v-if="peakPoint" class="fft-peak">主峰 <strong>{{ peakPoint[0].toFixed(1) }} Hz</strong></span>
          <span>{{ formatTime(frame.captured_at) }} · {{ frame.fft_size }} 点 FFT</span>
        </div>
        <span v-else>0–8 kHz · dBFS</span>
      </header>
      <div class="spectrum-plot">
        <div ref="chartEl" v-show="frame" class="spectrum-chart" role="img" aria-label="水音 FFT 频谱，横轴 0 到 8 kHz，纵轴 dBFS"></div>
        <div v-if="!frame" class="spectrum-empty" role="status">等待频谱数据</div>
      </div>
    </article>
    <article class="spectrum-card band-card">
      <header>
        <h3><ChartNoAxesColumnIncreasing :size="16" class="band-icon" aria-hidden="true" />频带能量</h3>
        <span>{{ frame ? '占当前频谱总能量' : '等待频谱数据' }}</span>
      </header>
      <div class="band-list">
        <div v-for="(band, index) in SPECTRUM_BANDS" :key="band.range" class="band-row">
          <div class="band-label"><strong>{{ band.label }}</strong><span>{{ band.range }}</span></div>
          <div class="band-track" role="progressbar" :aria-label="`${band.range} 能量占比`" :aria-valuemin="0" :aria-valuemax="100" :aria-valuenow="frame?.band_energy_pct[index]" :aria-valuetext="frame ? `${frame.band_energy_pct[index].toFixed(1)}%` : '等待频谱数据'"><span :style="{ width: (frame?.band_energy_pct[index] ?? 0) + '%', backgroundColor: bandEnergyColor(frame?.band_energy_pct[index] ?? 0) }"></span></div>
          <span class="band-value">{{ frame ? `${frame.band_energy_pct[index].toFixed(1)}%` : '--' }}</span>
        </div>
      </div>
    </article>
  </section>
</template>

<script setup lang="ts">
import { nextTick, onBeforeUnmount, onMounted, ref } from 'vue'
import * as echarts from 'echarts'
import { AudioLines, ChartNoAxesColumnIncreasing } from 'lucide-vue-next'
import type { Telemetry } from './api'
import { bandEnergyColor, latestSpectrum, spectrumPoints, SPECTRUM_BANDS, SPECTRUM_REFRESH_MS, type AudioSpectrum, type SpectrumRow } from './audioSpectrum'

const props = defineProps<{ deviceId: string; online: boolean; history: Telemetry[]; liveTelemetry?: SpectrumRow[] }>()
const frame = ref<AudioSpectrum>(), chartEl = ref<HTMLDivElement>()
const peakPoint = ref<[number, number]>()
let chart: echarts.ECharts | undefined, observer: ResizeObserver | undefined, timer: number | undefined
let disposed = false
const formatTime = (time: string) => new Date(time).toLocaleTimeString('zh-CN', { hour12: false })
const spectrumTooltip = (point?: number[]) => point
  ? `<span style="color:#b5c9df">${point[0].toFixed(1)} Hz</span><br/>幅值 <strong style="color:#68e9b8">${point[1].toFixed(2)} dBFS</strong>` : ''

async function refresh() {
  const incoming = latestSpectrum([props.history, props.liveTelemetry ?? []], props.deviceId, props.online, Date.now())
  if (incoming?.captured_at === frame.value?.captured_at && incoming?.fft_size === frame.value?.fft_size) return
  const points = incoming ? spectrumPoints(incoming) : []
  const peak = points.find(([frequency]) => frequency === incoming?.peak_frequency_hz)
  frame.value = incoming
  peakPoint.value = peak
  if (!incoming) { chart?.clear(); return }
  await nextTick()
  if (disposed || !chartEl.value) return
  chart ??= echarts.init(chartEl.value)
  chart.setOption({
    animation: false, color: ['#12C8F5'],
    grid: { top: 27, left: 50, right: 25, bottom: 39 },
    tooltip: { trigger: 'axis', triggerOn: 'mousemove', hideDelay: 0, confine: true, padding: [8, 12],
      className: 'acoustic-chart-tooltip',
      backgroundColor: '#081c35', borderColor: '#2873ad',
      position: (point: number[], _params: unknown, element: HTMLElement, _rect: unknown,
        size: { contentSize: number[]; viewSize: number[] }) => {
        const [x, y] = point
        const [width, height] = size.contentSize
        const left = Math.max(4, Math.min(x - 16, size.viewSize[0] - width - 4))
        const above = y >= height + 16
        element.dataset.tipSide = above ? 'above' : 'below'
        element.style.setProperty('--tip-anchor', Math.max(7, Math.min(x - left, width - 7)) + 'px')
        return [left, above ? y - height - 10 : Math.min(y + 10, size.viewSize[1] - height - 4)]
      },
      extraCssText: 'border-radius: 5px; box-shadow: 0 3px 10px rgba(0, 8, 23, .38);',
      textStyle: { color: '#e4f5ff', fontSize: 12 },
      axisPointer: { type: 'line', lineStyle: { color: 'rgba(114, 176, 203, .65)', type: 'dashed' } },
      formatter: (params: unknown) => spectrumTooltip((params as { value: number[] }[])[0]?.value) },
    xAxis: { type: 'value', min: 0, max: 8000, interval: 1000, name: 'kHz', nameLocation: 'middle', nameGap: 25,
      nameTextStyle: { color: '#a7c6d8', fontSize: 11 },
      axisLabel: { color: '#a7bbd1', fontSize: 11, hideOverlap: true, formatter: (value: number) => String(value / 1000) },
      axisTick: { show: false }, axisLine: { lineStyle: { color: '#29435f' } },
      splitLine: { show: true, lineStyle: { color: 'rgba(123, 174, 205, .07)' } } },
    yAxis: { type: 'value', name: 'dBFS', max: (extent: { max: number }) => Math.max(0, Math.ceil(extent.max)),
      nameGap: 12, nameTextStyle: { color: '#a7c6d8', fontSize: 11 },
      axisLabel: { color: '#a7bbd1', fontSize: 11 },
      splitLine: { lineStyle: { color: 'rgba(123, 174, 205, .15)' } } },
    series: [{ name: 'FFT 频谱', type: 'line', data: points, showSymbol: false, smooth: false,
      lineStyle: { color: '#48DBFF', width: 2.5, shadowBlur: 5, shadowColor: 'rgba(18, 200, 245, .38)' },
      emphasis: { lineStyle: { width: 2.5 } },
      areaStyle: { origin: 'start', color: { type: 'linear', x: 0, y: 0, x2: 0, y2: 1, colorStops: [
        { offset: 0, color: 'rgba(18, 200, 245, .16)' },
        { offset: 1, color: 'rgba(18, 200, 245, .02)' },
      ] } },
      markPoint: { symbol: 'circle', symbolSize: 8, label: { show: false },
        itemStyle: { color: '#72efbf', borderColor: '#e3fff9', borderWidth: 1.5, shadowBlur: 7, shadowColor: '#12C8F5' },
        tooltip: { trigger: 'item', formatter: () => spectrumTooltip(peak) },
        data: peak ? [{ coord: peak }] : [] } }]
  }, true)
  chart.resize()
}

onMounted(() => {
  observer = new ResizeObserver(() => chart?.resize())
  if (chartEl.value) observer.observe(chartEl.value)
  void refresh()
  timer = window.setInterval(() => void refresh(), SPECTRUM_REFRESH_MS)
})
onBeforeUnmount(() => { disposed = true; window.clearInterval(timer); observer?.disconnect(); chart?.dispose() })
</script>

<style scoped>
.spectrum-layout { display: grid; grid-template-columns: minmax(0, 1.15fr) minmax(0, 1fr); gap: 16px; }
.spectrum-card { min-width: 0; border: 1px solid #153746; background: #020e16; padding: 12px 14px; }
.spectrum-card header { display: flex; align-items: center; justify-content: space-between; gap: 8px; flex-wrap: wrap; }
.spectrum-card h3 { margin: 0; color: #dff7ff; font-size: 15px; }
.spectrum-card header span { color: #89b9ca; font-size: 11px; }
.spectrum-plot, .spectrum-chart { height: 220px; }
.spectrum-empty { display: grid; place-items: center; height: 100%; color: #89b9ca; font-size: 13px; }
.fft-card {
  border-color: #1a3652;
  border-radius: 9px;
  background: linear-gradient(150deg, #0b213c, #07182e 72%);
}
.fft-card h3 { display: flex; align-items: center; gap: 8px; color: #e9f8ff; }
.fft-card h3 svg { color: #12C8F5; }
.fft-meta { display: flex; align-items: center; flex-wrap: wrap; gap: 5px 10px; }
.fft-meta .fft-peak {
  padding: 2px 6px;
  border: 1px solid #2a5465;
  border-radius: 4px;
  background: #0c2835;
  color: #9cd6e5;
}
.fft-peak strong { color: #8cf0d9; font-weight: 600; font-variant-numeric: tabular-nums; }
.fft-card .spectrum-plot {
  margin-top: 6px;
  height: 214px;
  box-shadow: inset 0 0 0 1px #1a3652;
  border-radius: 6px;
  overflow: hidden;
  background: linear-gradient(180deg, #06172e, #041428);
}
.fft-card .spectrum-chart { height: 100%; }
.band-card {
  border-color: #1a3652;
  border-radius: 9px;
  background: linear-gradient(150deg, #0b213c, #07182e 72%);
}
.band-card header { padding-bottom: 6px; border-bottom: 1px solid rgba(123, 174, 205, .14); }
.band-card h3 { display: flex; align-items: center; gap: 8px; color: #e9f8ff; }
.band-icon {
  box-sizing: content-box;
  padding: 4px;
  border-radius: 6px;
  color: #48dbff;
  background: rgba(72, 219, 255, .10);
}
.band-list { min-height: 220px; display: grid; grid-template-rows: repeat(5, minmax(0, 1fr)); }
.band-row { display: grid; grid-template-columns: 170px minmax(0, 1fr) 66px; align-items: center; gap: 12px; }
.band-row + .band-row { border-top: 1px solid rgba(123, 174, 205, .10); }
.band-label { display: flex; align-items: center; justify-content: space-between; gap: 8px; font-size: 12px; }
.band-label strong { color: #dff7ff; font-weight: 500; }
.band-label span { color: #89b9ca; font-size: 11px; white-space: nowrap; }
.band-track { height: 8px; border-radius: 5px; overflow: hidden; background: #193349; }
.band-track > span { display: block; height: 100%; border-radius: inherit; background: #24c6e5; transition: width 220ms ease-out; }
.band-value { color: #e2f7ff; font-size: 16px; font-weight: 700; text-align: right; font-variant-numeric: tabular-nums; white-space: nowrap; }
@media (max-width: 1000px) { .spectrum-layout { grid-template-columns: minmax(0, 1fr); } }
@media (max-width: 480px) {
  .spectrum-card { padding: 12px; }
  .band-row { grid-template-columns: 118px minmax(0, 1fr) 60px; gap: 7px; }
  .band-label { gap: 5px; font-size: 11px; }
  .band-label span { font-size: 10px; }
}
</style>
