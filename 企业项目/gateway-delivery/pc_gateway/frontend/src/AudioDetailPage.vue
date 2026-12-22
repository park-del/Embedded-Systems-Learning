<template>
  <section class="sound-page" aria-label="管道声振融合监测">
    <header class="sound-header">
      <div><h2>管道声振融合监测</h2><span>{{ deviceId }} · {{ online ? '在线' : '离线' }}</span></div>
      <el-button @click="emit('close')">返回</el-button>
    </header>
    <div v-if="notice" class="leak-notice" :data-tone="notice.tone" role="status">
      <TriangleAlert :size="25" aria-hidden="true" />
      <div><strong>{{ notice.title }}</strong><span>{{ notice.detail }}</span></div>
    </div>
    <div class="sound-summary">
      <article><span>当前水音 RMS</span><strong>{{ currentRms }} <small>dBFS</small></strong></article>
      <article><span>音频采样参数</span><strong>{{ sampleRate }}</strong><small>{{ sampleFormat }}</small></article>
      <article><span>最近录音状态</span><strong class="state-value">{{ captureStatus(latestCapture) }}</strong><small>{{ latestCapture ? formatTime(latestCapture.created_at) : '尚无采集记录' }}</small></article>
    </div>
    <section class="sound-section rms-section">
      <div class="sound-section-heading">
        <h3><Activity :size="17" aria-hidden="true" />水音 RMS 趋势</h3>
        <el-radio-group v-model="rangeMinutes" class="rms-range" size="small" aria-label="趋势时间范围"><el-radio-button v-for="range in ranges" :key="range.value" :value="range.value">{{ range.label }}</el-radio-button></el-radio-group>
      </div>
      <p v-if="trendError" class="sound-error" role="alert">{{ trendError }}</p>
      <div class="sound-trend-area">
        <div ref="chartEl" class="sound-trend" v-show="points.length > 0" role="img" aria-label="水音 RMS 随时间变化的趋势，单位 dBFS"></div>
        <el-empty v-if="!points.length" :description="trendLoading ? '正在加载水音数据' : '此时间范围内暂无水音 RMS 数据'" :image-size="64" />
      </div>
    </section>
    <AudioSpectrumPanel :device-id="deviceId" :online="online" :history="rows" :live-telemetry="liveTelemetry" />
    <AudioFusionPanel :device-id="deviceId" :online="online" :analysis="fusionAnalysis" />
    <section class="sound-section">
      <div class="sound-section-heading"><h3>手动录音采集</h3><span>{{ online ? '设备在线' : '设备离线' }}</span></div>
      <div class="sound-controls">
        <label>采集时长 <el-select v-model="duration" aria-label="采集时长"><el-option :value="10" label="10 秒" /></el-select></label>
        <el-button type="primary" :loading="starting" :disabled="!online || !mqttConnected || activeCapture" @click="startCapture"><Mic :size="15" />开始采集</el-button>
        <div class="capture-status" aria-live="polite"><strong>{{ captureStatus(latestCapture) }}</strong><span>{{ captureHint }}</span></div>
      </div>
    </section>
    <section class="sound-section">
      <div class="sound-section-heading"><h3>采集历史</h3><div class="history-tools"><span>最近 {{ captures.length }} 条 / 最多 100 条</span><el-button size="small" :loading="historyLoading" @click="refreshHistory(true)"><RefreshCw :size="14" />刷新</el-button></div></div>
      <p v-if="historyError" class="sound-error" role="alert">{{ historyError }}</p>
      <div class="sound-table-wrap">
        <table class="sound-table"><thead><tr><th>采集时间</th><th>时长</th><th>上传状态</th><th>音频文件状态</th><th>操作</th><th class="upload-time-heading" title="服务器接收首个 PCM 数据包至全部数据包收齐；含重传和中断等待，不含采集、WAV 生成及结束确认">上传耗时</th></tr></thead>
          <tbody><tr v-for="capture in pagedCaptures" :key="capture.capture_id" :class="{ selected: selected?.capture_id === capture.capture_id }">
            <td>{{ formatTime(capture.created_at) }}</td><td>{{ capture.duration_sec }} 秒</td>
            <td><span>{{ captureStatus(capture) }}</span><small v-if="capture.status === 'FAILED'">{{ capture.error_message }}</small></td>
            <td>{{ fileLabel(capture) }}</td>
            <td><div class="record-actions"><el-button size="small" :disabled="!playable(capture)" @click="play(capture)"><Play :size="14" />播放</el-button><el-button size="small" :disabled="!playable(capture) || downloading === capture.capture_id" :loading="downloading === capture.capture_id" @click="download(capture)"><Download :size="14" />下载</el-button>
              <div class="record-seek">
                <input type="range" min="0" :max="recordDuration(capture)" step="0.01" :value="selected?.capture_id === capture.capture_id ? playbackTime : 0" :disabled="!playable(capture)" :aria-label="`${formatTime(capture.created_at)} 录音播放进度`" @input="seekRecording(capture, Number(($event.target as HTMLInputElement).value))" />
                <span>{{ formatPlaybackTime(selected?.capture_id === capture.capture_id ? playbackTime : 0) }} / {{ formatPlaybackTime(recordDuration(capture)) }}</span>
              </div>
              <div class="record-volume">
                <button type="button" :disabled="!playable(capture)" :title="muted ? '取消静音' : '静音'" :aria-label="muted ? '取消静音' : '静音'" :aria-pressed="muted" @click="toggleMute"><VolumeX v-if="muted || volume === 0" :size="16" /><Volume2 v-else :size="16" /></button>
                <input type="range" min="0" max="100" step="1" :value="volume" :disabled="!playable(capture)" :aria-label="`${formatTime(capture.created_at)} 播放音量`" @input="setVolume(Number(($event.target as HTMLInputElement).value))" />
                <span>{{ muted ? 0 : volume }}%</span>
              </div>
            </div></td>
            <td class="upload-time" :class="{ 'upload-time-unknown': uploadDuration(capture) === '--' }" :title="capture.packet_elapsed_ms == null ? '尚无完整数据包计时；旧录音不使用 WAV 完成时间估算' : '服务器接收首个 PCM 数据包至全部数据包收齐；含重传和中断等待，不含采集、WAV 生成及结束确认'">{{ uploadDuration(capture) }}</td>
          </tr></tbody>
        </table>
      </div>
      <el-empty v-if="!captures.length" :description="historyLoading ? '正在加载录音记录' : '暂无录音记录'" :image-size="48" />
      <el-pagination v-if="captures.length" v-model:current-page="page" :page-size="10" :total="captures.length" layout="total, prev, pager, next" small />
      <div class="sound-player">
        <div><strong>{{ selected ? formatTime(selected.created_at) : '未选择录音' }}</strong><span>{{ playerError || (selected ? `${selected.duration_sec} 秒 · WAV` : '暂无正在播放的录音') }}</span></div>
        <audio v-show="selected" ref="player" controls preload="none" aria-label="统一录音播放器" @volumechange="syncVolume" @loadedmetadata="applyPendingSeek" @timeupdate="syncPlayback" @durationchange="syncPlayback" @ended="syncPlayback" @error="playbackError"></audio>
      </div>
    </section>
  </section>
</template>

<script setup lang="ts">
import { computed, nextTick, onBeforeUnmount, onMounted, ref, watch } from 'vue'
import { ElMessage } from 'element-plus'
import { Activity, Download, Mic, Play, RefreshCw, TriangleAlert, Volume2, VolumeX } from 'lucide-vue-next'
import * as echarts from 'echarts'
import AudioSpectrumPanel from './AudioSpectrumPanel.vue'
import AudioFusionPanel from './AudioFusionPanel.vue'
import { leakNotice, type SignalAnalysis } from './audioFusion'
import type { SpectrumRow } from './audioSpectrum'
import { apiGet, apiPost, type AudioCapture, type AudioWaveform, type Telemetry } from './api'
import { captureStatus, hasWav, nearestPoint, peakPoints, rmsPoints, uploadDuration, pcmProgress } from './audioDetail'

const props = defineProps<{ deviceId: string; online: boolean; mqttConnected: boolean; liveTelemetry?: SpectrumRow[]; fusionAnalysis: SignalAnalysis; updates: AudioCapture[] }>()
const emit = defineEmits<{ close: []; capture: [value: AudioCapture] }>()
const ranges = [{ label: '1 分钟', value: 1 }, { label: '5 分钟', value: 5 }, { label: '30 分钟', value: 30 }, { label: '24 小时', value: 1440 }]
const rangeMinutes = ref(5), now = ref(Date.now()), duration = ref(10), page = ref(1)
const notice = computed(() => leakNotice(props.fusionAnalysis))
const rows = ref<Telemetry[]>([]), captures = ref<AudioCapture[]>([])
const trendLoading = ref(false), historyLoading = ref(false), starting = ref(false)
const trendError = ref(''), historyError = ref(''), playerError = ref(''), downloading = ref('')
const selected = ref<AudioCapture>(), player = ref<HTMLAudioElement>(), chartEl = ref<HTMLDivElement>()
const playbackTime = ref(0), playbackDuration = ref(0)
const volume = ref(100), muted = ref(false)
let pendingSeek: number | undefined
const files = ref<Record<string, { signature: string; state: string; checkedAt?: number }>>({})
let chart: echarts.ECharts | undefined, observer: ResizeObserver | undefined, timer: number | undefined
let disposed = false, trendRequest = 0, playRequest = 0, historyRequest = 0
const controller = new AbortController()
const points = computed(() => rmsPoints(rows.value, now.value - rangeMinutes.value * 60000, now.value))
const latestCapture = computed(() => captures.value[0])
const activeCapture = computed(() => captures.value.some(capture => !['READY', 'FAILED', 'CANCELLED'].includes(capture.status)))
const pagedCaptures = computed(() => captures.value.slice((page.value - 1) * 10, page.value * 10))
const currentRms = computed(() => {
  const valid = rows.value.filter(row => row.audio_rms_dbfs != null)
  const last = valid[valid.length - 1]
  return props.online && last && now.value - Date.parse(last.server_ts) < 15000 ? last.audio_rms_dbfs!.toFixed(1) : '--'
})
const sampleRate = computed(() => latestCapture.value?.sample_rate_hz ? `${latestCapture.value.sample_rate_hz / 1000} kHz` : '--')
const sampleFormat = computed(() => latestCapture.value ? `${latestCapture.value.sample_format} · ${latestCapture.value.channels} 声道` : '暂无采样参数')
const captureHint = computed(() => {
  const capture = latestCapture.value
  if (!capture) return '等待手动采集'
  if (capture.status === 'FAILED') return capture.error_message || '采集失败'
  if (capture.status === 'READY') return `${fileLabel(capture)} · ${pcmProgress(capture)}`
  if (!capture.mqtt_published) return '服务器未确认命令发布'
  return `${pcmProgress(capture)}${props.online ? '' : ' · 设备离线，等待恢复上传'}`
})
const formatTime = (value: string) => new Date(value).toLocaleString('zh-CN', { hour12: false })
const signature = (capture: AudioCapture) => `${capture.status}:${capture.wav_path}:${capture.pcm_bytes}:${capture.updated_at}`
const wavUrl = (capture: AudioCapture) => `/api/audio/captures/${encodeURIComponent(capture.capture_id)}/wav`
function playable(capture: AudioCapture) { return hasWav(capture) && files.value[capture.capture_id]?.signature === signature(capture) && files.value[capture.capture_id]?.state === 'ready' }
function fileLabel(capture: AudioCapture) {
  if (capture.status === 'FAILED') return '无可用音频'
  if (capture.status !== 'READY') return '尚未完成上传'
  if (!hasWav(capture)) return '文件不可用或已清理'
  const state = files.value[capture.capture_id]?.state
  return ({ ready: '可播放 WAV', missing: '文件不存在或已清理', error: '文件验证失败，可刷新重试', checking: '正在验证文件' } as Record<string, string>)[state ?? 'checking']
}
function mergeCaptures(incoming: AudioCapture[]) {
  const map = new Map(captures.value.map(row => [row.capture_id, row]))
  for (const row of incoming) {
    if (row.device_id !== props.deviceId) continue
    const previous = map.get(row.capture_id)
    if (!previous || Date.parse(row.updated_at) >= Date.parse(previous.updated_at)) map.set(row.capture_id, row)
  }
  captures.value = [...map.values()].sort((a, b) => Date.parse(b.created_at) - Date.parse(a.created_at)).slice(0, 100)
}
async function validateFiles() {
  await Promise.all(pagedCaptures.value.filter(hasWav).map(async capture => {
    const key = capture.capture_id, stamp = signature(capture)
    const previous = files.value[key]
    if (previous?.signature === stamp && (previous.state === 'checking' || Date.now() - (previous.checkedAt ?? 0) < 15000)) return
    files.value[key] = { signature: stamp, state: 'checking' }
    try {
      const response = await fetch(`/api/audio/captures/${encodeURIComponent(key)}/waveform?points=16`, { signal: controller.signal })
      let state = response.status === 404 || response.status === 409 ? 'missing' : 'error'
      if (response.ok) {
        const waveform: AudioWaveform = await response.json()
        state = waveform.frame_count > 0 ? 'ready' : 'missing'
      }
      if (!disposed && files.value[key]?.signature === stamp) {
        files.value[key] = { signature: stamp, state, checkedAt: Date.now() }
        if (state !== 'ready' && selected.value?.capture_id === key) { stopPlayback(); playerError.value = '文件已不可用或已清理' }
      }
    } catch { if (!disposed && files.value[key]?.signature === stamp) files.value[key] = { signature: stamp, state: 'error', checkedAt: Date.now() } }
  }))
}
async function refreshHistory(retry = false) {
  if (historyLoading.value) return
  historyLoading.value = true
  const revision = ++historyRequest
  try {
    const result = await apiGet<AudioCapture[]>(`/api/devices/${encodeURIComponent(props.deviceId)}/audio/captures?limit=100`)
    if (disposed || revision !== historyRequest) return
    // Preserve newer WebSocket states that arrived while this list request was in flight.
    const newer = captures.value.filter(local => result.some(row => row.capture_id === local.capture_id && Date.parse(local.updated_at) > Date.parse(row.updated_at)))
    captures.value = result
    mergeCaptures(newer)
    page.value = Math.min(page.value, Math.max(1, Math.ceil(result.length / 10)))
    historyError.value = ''
    if (retry) files.value = {}
    if (selected.value && !result.some(capture => capture.capture_id === selected.value?.capture_id && hasWav(capture))) stopPlayback()
    void validateFiles()
  } catch (error) { if (!disposed) historyError.value = `录音记录加载失败：${String(error)}` }
  finally { historyLoading.value = false }
}
async function refreshTrend(full = false) {
  const revision = ++trendRequest, minutes = rangeMinutes.value
  trendLoading.value = true
  try {
    const result = await apiGet<Telemetry[]>(`/api/devices/${encodeURIComponent(props.deviceId)}/telemetry?since_hours=${minutes / 60}&limit=${full ? 50000 : 100}`)
    if (disposed || revision !== trendRequest) return
    now.value = Date.now()
    const map = new Map((full ? [] : rows.value).map(row => [row.id, row]))
    for (const row of result) map.set(row.id, row)
    rows.value = [...map.values()].filter(row => Date.parse(row.server_ts) >= now.value - minutes * 60000).sort((a, b) => Date.parse(a.server_ts) - Date.parse(b.server_ts))
    trendError.value = ''
  } catch (error) { if (!disposed && revision === trendRequest) trendError.value = `趋势加载失败：${String(error)}` }
  finally { if (!disposed && revision === trendRequest) { trendLoading.value = false; renderChart() } }
}
function renderChart() {
  void nextTick(() => {
    if (disposed || !chartEl.value || !points.value.length) return
    chart ??= echarts.init(chartEl.value)
    const raw = points.value
    chart.setOption({ animation: false, color: ['#12C8F5'], grid: { top: 29, left: 53, right: 24, bottom: 30 },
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
        formatter: (params: unknown) => {
          const first = (params as { axisValue: number }[])[0]
          const point = first && nearestPoint(raw, Number(first.axisValue))
          if (!point) return ''
          const time = new Date(point[0])
          const label = rangeMinutes.value === 1440
            ? formatTime(time.toISOString())
            : time.toLocaleTimeString('zh-CN', { hour12: false })
          return `<span style="color:#b5c9df">${label}</span><br/>RMS: <strong style="color:#68e9b8">${point[1].toFixed(2)} dBFS</strong>`
        } },
      xAxis: { type: 'time', min: now.value - rangeMinutes.value * 60000, max: now.value,
        axisLabel: { color: '#a7bbd1', fontSize: 11, hideOverlap: true, margin: 10 },
        axisTick: { show: false }, axisLine: { lineStyle: { color: '#29435f' } },
        splitLine: { show: true, lineStyle: { color: 'rgba(123, 174, 205, .07)' } } },
      yAxis: { type: 'value', name: 'dBFS', nameGap: 12, nameTextStyle: { color: '#a7c6d8', fontSize: 11 },
        axisLabel: { color: '#a7bbd1', fontSize: 11 },
        splitLine: { lineStyle: { color: 'rgba(123, 174, 205, .15)' } } },
      series: [{ name: '水音 RMS', type: 'line', data: raw, sampling: 'lttb', showSymbol: false, smooth: false,
        lineStyle: { color: '#48DBFF', width: 2.8, shadowBlur: 5, shadowColor: 'rgba(18, 200, 245, .38)' },
        symbol: 'circle', symbolSize: 7,
        emphasis: { lineStyle: { width: 2.8 }, itemStyle: { color: '#72efbf', borderColor: '#e3fff9', borderWidth: 1.5, shadowBlur: 7, shadowColor: '#12C8F5' } },
        areaStyle: { origin: 'start', color: { type: 'linear', x: 0, y: 0, x2: 0, y2: 1, colorStops: [
          { offset: 0, color: 'rgba(18, 200, 245, .25)' },
          { offset: 0.6, color: 'rgba(18, 200, 245, .09)' },
          { offset: 1, color: 'rgba(18, 200, 245, .02)' },
        ] } } },
        { name: '区间极值', type: 'scatter', data: peakPoints(raw), symbolSize: 4, itemStyle: { color: '#6ef1d7', opacity: 0.85 } }]
    }, true)
    chart.resize()
  })
}
async function startCapture() {
  if (starting.value || activeCapture.value || !props.online || !props.mqttConnected) return
  starting.value = true
  try {
    const result = await apiPost<{ capture: AudioCapture; mqtt_published: boolean }>(`/api/devices/${encodeURIComponent(props.deviceId)}/audio/captures`, { duration_sec: duration.value })
    if (disposed) return
    mergeCaptures([result.capture]); emit('capture', result.capture); page.value = 1
    if (result.capture.status === 'FAILED') ElMessage.error(result.capture.error_message || '采集失败')
    else if (result.mqtt_published) ElMessage.success('采集命令已下发，等待设备响应')
    else ElMessage.warning('命令尚未发布，请检查 MQTT 连接')
  } catch (error) { if (!disposed) ElMessage.error(`采集请求失败：${String(error)}`) }
  finally { starting.value = false }
}
function stopPlayback() {
  ++playRequest
  pendingSeek = undefined
  playbackTime.value = 0
  playbackDuration.value = 0
  player.value?.pause()
  player.value?.removeAttribute('src')
  player.value?.load()
  selected.value = undefined
}
function recordDuration(capture: AudioCapture) {
  return selected.value?.capture_id === capture.capture_id && playbackDuration.value > 0
    ? playbackDuration.value : Math.max(0, capture.duration_sec)
}
function formatPlaybackTime(seconds: number) {
  const value = Math.max(0, Math.floor(Number.isFinite(seconds) ? seconds : 0))
  return `${Math.floor(value / 60)}:${String(value % 60).padStart(2, '0')}`
}
function syncPlayback() {
  if (!player.value || !selected.value) return
  if (Number.isFinite(player.value.duration)) playbackDuration.value = player.value.duration
  if (pendingSeek === undefined) playbackTime.value = player.value.currentTime || 0
}
function setVolume(value: number) {
  if (!Number.isFinite(value)) return
  volume.value = Math.round(Math.max(0, Math.min(100, value)))
  muted.value = false
  if (player.value) { player.value.volume = volume.value / 100; player.value.muted = false }
}
function toggleMute() {
  muted.value = !muted.value
  if (player.value) player.value.muted = muted.value
}
function syncVolume() {
  if (!player.value) return
  volume.value = Math.round(player.value.volume * 100)
  muted.value = player.value.muted
}
function applyPendingSeek() {
  if (!player.value || !selected.value) return
  if (pendingSeek !== undefined && Number.isFinite(player.value.duration)) {
    player.value.currentTime = Math.min(pendingSeek, player.value.duration)
    pendingSeek = undefined
  }
  syncPlayback()
}
function seekRecording(capture: AudioCapture, seconds: number) {
  if (!playable(capture) || !player.value) return
  const target = Math.max(0, Math.min(seconds, recordDuration(capture)))
  if (selected.value?.capture_id !== capture.capture_id) { void play(capture, target); return }
  playbackTime.value = target
  pendingSeek = target
  if (player.value.readyState >= 1) applyPendingSeek()
}
async function play(capture: AudioCapture, offset = 0) {
  if (!playable(capture) || !player.value) return
  stopPlayback(); const request = playRequest
  pendingSeek = offset
  playbackTime.value = offset
  selected.value = capture; playerError.value = ''; player.value.src = wavUrl(capture)
  try { await player.value.play() } catch (error) {
    if (!disposed && request === playRequest) playerError.value = `无法播放：${String(error)}`
  }
}
function playbackError() {
  if (!selected.value || !player.value?.getAttribute('src')) return
  files.value[selected.value.capture_id] = { signature: signature(selected.value), state: 'error' }
  playerError.value = '播放失败，文件可能不可用，请刷新验证'
}
async function download(capture: AudioCapture) {
  if (!playable(capture) || downloading.value) return
  downloading.value = capture.capture_id
  try {
    const response = await fetch(wavUrl(capture), { signal: controller.signal })
    if (!response.ok) {
      files.value[capture.capture_id] = { signature: signature(capture), state: response.status === 404 ? 'missing' : 'error' }
      throw new Error(`HTTP ${response.status}`)
    }
    const blob = await response.blob()
    if (disposed) return
    const url = URL.createObjectURL(blob), link = document.createElement('a')
    link.href = url; link.download = `${capture.capture_id}.wav`; link.click()
    window.setTimeout(() => URL.revokeObjectURL(url), 1000)
  } catch (error) { if (!disposed) ElMessage.error(`下载失败：${String(error)}`) }
  finally { downloading.value = '' }
}
watch(rangeMinutes, () => { rows.value = []; void refreshTrend(true) })
watch(pagedCaptures, () => void validateFiles())
watch(() => props.updates, value => mergeCaptures(value))
onMounted(() => {
  void refreshTrend(true); void refreshHistory()
  observer = new ResizeObserver(() => chart?.resize())
  if (chartEl.value) observer.observe(chartEl.value)
  timer = window.setInterval(() => { now.value = Date.now(); if (!trendLoading.value) void refreshTrend(); void refreshHistory() }, 5000)
})
onBeforeUnmount(() => { disposed = true; ++trendRequest; ++historyRequest; controller.abort(); window.clearInterval(timer); observer?.disconnect(); stopPlayback(); chart?.dispose() })
</script>

<style scoped>
.sound-page { position: fixed; inset: 0; z-index: 20; overflow-y: auto; background: #03131d; color: #dff7ff; padding: 20px 28px; display: flex; flex-direction: column; gap: 16px; }
.sound-header, .sound-section-heading, .sound-controls, .history-tools, .record-actions, .sound-player { display: flex; align-items: center; justify-content: space-between; gap: 12px; }
.sound-header h2 { margin: 0 0 4px; font-size: 24px; }
.sound-header span, .sound-section-heading span, .sound-summary span, .sound-summary small { color: #89b9ca; font-size: 12px; }
.leak-notice { position: sticky; top: 0; z-index: 3; display: flex; flex: none; align-items: center; gap: 12px; padding: 12px 16px; border: 1px solid #b47a2b; border-left: 5px solid #ffbe54; border-radius: 6px; background: #302312; color: #ffcf81; box-shadow: 0 3px 10px #0005; }
.leak-notice[data-tone="alarm"] { border-color: #e96b77; border-left-color: #ff5364; background: #411c25; color: #ffc3c9; }
.leak-notice svg { flex: none; }
.leak-notice strong, .leak-notice span { display: block; }
.leak-notice strong { font-size: 17px; }
.leak-notice span { margin-top: 3px; color: #f6e7d9; font-size: 12px; line-height: 1.5; }
.sound-summary { display: grid; grid-template-columns: repeat(3, minmax(0, 1fr)); gap: 16px; }
.sound-summary article { border-left: 2px solid #24c6e5; background: #061e2b; padding: 10px 14px; min-width: 0; }
.sound-summary span, .sound-summary strong { display: block; }
.sound-summary strong { font-size: 24px; margin-top: 5px; color: #fff; }
.sound-summary .state-value { font-size: 18px; line-height: 27px; overflow-wrap: anywhere; }
.sound-section { border-top: 1px solid #1a4253; padding: 14px 0 0; min-width: 0; }
.sound-section-heading { margin-bottom: 12px; flex-wrap: wrap; }
h3 { font-size: 15px; margin: 0; }
.sound-trend-area, .sound-trend { height: 300px; }
.rms-section {
  padding: 13px 14px 12px;
  border: 1px solid #1a3652;
  border-radius: 9px;
  background: linear-gradient(150deg, #0b213c, #07182e 72%);
}
.rms-section .sound-section-heading { position: relative; }
.rms-section .sound-section-heading::after {
  position: absolute;
  inset: auto 0 -6px;
  border-bottom: 1px solid rgba(123, 174, 205, .12);
  content: '';
}
.rms-section h3 { display: flex; align-items: center; gap: 8px; color: #e9f8ff; }
.rms-section h3 svg { color: #12C8F5; }
.rms-range {
  gap: 2px;
  padding: 3px;
  border: 1px solid #294658;
  border-radius: 7px;
  background: #081824;
}
.rms-range :deep(.el-radio-button__inner) {
  padding: 5px 9px;
  border: 0;
  border-radius: 4px;
  background: transparent;
  box-shadow: none;
  color: #a8c5d6;
}
.rms-range :deep(.el-radio-button__inner:hover) { color: #e3f6ff; background: #153343; }
.rms-range :deep(.el-radio-button__original-radio:checked + .el-radio-button__inner) {
  background: #0d77c0;
  box-shadow: none;
  color: #eefaff;
}
.rms-range :deep(.el-radio-button__original-radio:focus-visible + .el-radio-button__inner) {
  outline: 1px solid #7cddff;
  outline-offset: -1px;
}
.sound-trend-area { overflow: hidden; border: 1px solid #1a3652; border-radius: 6px; background: linear-gradient(180deg, #06172e, #041428); }
.sound-page :deep(.acoustic-chart-tooltip[data-tip-side]::before) {
  position: absolute;
  left: var(--tip-anchor);
  width: 8px;
  height: 8px;
  border: solid #2873ad;
  border-width: 0 1px 1px 0;
  background: #081c35;
  content: '';
  pointer-events: none;
}
.sound-page :deep(.acoustic-chart-tooltip[data-tip-side='above']::before) {
  bottom: -5px;
  transform: translateX(-50%) rotate(45deg);
}
.sound-page :deep(.acoustic-chart-tooltip[data-tip-side='below']::before) {
  top: -5px;
  transform: translateX(-50%) rotate(225deg);
}
.sound-trend-area .el-empty { height: 100%; padding: 0; }
.sound-controls { justify-content: flex-start; flex-wrap: wrap; padding: 4px 0 12px; }
.sound-controls label { display: flex; align-items: center; gap: 12px; font-size: 13px; }
.sound-controls .el-select { width: 110px; }
.capture-status { display: flex; flex-direction: column; gap: 4px; margin-left: 12px; font-size: 13px; }
.capture-status span { color: #89b9ca; overflow-wrap: anywhere; }
.sound-table-wrap { overflow-x: auto; }
.sound-table { width: 100%; min-width: 660px; }
.sound-table td, .sound-table th { padding: 9px 10px; }
.sound-table tr { cursor: default; }
.sound-table td small { display: block; color: #f16a6a; max-width: 380px; overflow-wrap: anywhere; }
.sound-table tr.selected { background: #0b2a38; }
.sound-table .upload-time-heading { min-width: 100px; text-align: right; white-space: nowrap; }
.sound-table .upload-time { text-align: right; white-space: nowrap; color: #5ad7ed; font-variant-numeric: tabular-nums; }
.sound-table .upload-time-unknown { color: #7899a8; }
.record-actions { justify-content: flex-start; }
.record-actions .el-button + .el-button { margin-left: 0; }
.record-seek { display: flex; align-items: center; gap: 8px; min-width: 210px; }
.record-seek input { width: 140px; height: 20px; margin: 0; accent-color: #24c6e5; cursor: pointer; }
.record-seek input:disabled { cursor: not-allowed; opacity: 0.4; }
.record-seek span { color: #89b9ca; white-space: nowrap; font-size: 11px; font-variant-numeric: tabular-nums; }
.record-volume { display: flex; align-items: center; gap: 6px; flex-shrink: 0; }
.record-volume button { display: grid; place-items: center; width: 26px; height: 26px; padding: 0; border: 1px solid #23647d; border-radius: 4px; background: #061e2c; color: #65d6ff; cursor: pointer; }
.record-volume input { width: 72px; height: 20px; margin: 0; accent-color: #24c6e5; cursor: pointer; }
.record-volume span { width: 32px; color: #89b9ca; font-size: 11px; font-variant-numeric: tabular-nums; text-align: right; }
.record-volume :disabled { cursor: not-allowed; opacity: 0.4; }
.sound-page :deep(.el-button > span) { display: inline-flex; align-items: center; gap: 5px; }
.sound-page .el-pagination { margin-top: 12px; justify-content: flex-end; }
.sound-player { border-top: 1px solid #1a4253; margin-top: 14px; padding: 12px 0 0; flex-wrap: wrap; }
.sound-player strong, .sound-player span { display: block; font-size: 13px; }
.sound-player span { color: #89b9ca; margin-top: 4px; }
.sound-player audio { width: min(560px, 100%); height: 36px; }
.sound-error { color: #f16a6a; font-size: 13px; overflow-wrap: anywhere; }
@media (max-width: 680px) {
  .sound-page { padding: 14px; gap: 12px; }
  .sound-summary { grid-template-columns: 1fr; gap: 8px; }
  .sound-summary strong { font-size: 20px; }
  .sound-controls { gap: 10px; }
  .capture-status { margin-left: 0; flex-basis: 100%; }
  .sound-trend-area, .sound-trend { height: 280px; }
}
</style>
