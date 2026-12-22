<template>
  <main class="digital-twin">
    <header class="topbar">
      <div class="brand">
        <span class="brand-mark" aria-hidden="true">
          <svg viewBox="0 0 24 24" role="img">
            <path d="M12 6v5M12 11l-5 5M12 11l5 5" />
            <circle cx="12" cy="5" r="2" />
            <circle cx="6" cy="17" r="2" />
            <circle cx="18" cy="17" r="2" />
          </svg>
        </span>
        <div>
          <strong>工业输水管网智能边缘网关</strong>
          <small>STM32F407 Edge Gateway Console</small>
        </div>
      </div>
      <nav class="nav-tabs" aria-label="主导航">
        <button type="button" :class="{ active: activeNavigation === 'overview' }" :aria-current="activeNavigation === 'overview' ? 'page' : undefined" @click="navigateTo('overview')"><MapIcon class="nav-icon" aria-hidden="true" /><span class="nav-label">厂区概览</span></button>
        <button type="button" :class="{ active: activeNavigation === 'devices' }" :aria-current="activeNavigation === 'devices' ? 'page' : undefined" @click="navigateTo('devices')"><Cpu class="nav-icon" aria-hidden="true" /><span class="nav-label">设备管理</span></button>
        <button type="button" :class="{ active: activeNavigation === 'ota' }" :aria-current="activeNavigation === 'ota' ? 'page' : undefined" @click="navigateTo('ota')"><Download class="nav-icon" aria-hidden="true" /><span class="nav-label">OTA 升级</span></button>
        <button type="button" :class="{ active: activeNavigation === 'faults' }" :aria-current="activeNavigation === 'faults' ? 'page' : undefined" @click="navigateTo('faults')"><FileWarning class="nav-icon" aria-hidden="true" /><span class="nav-label">故障日志</span></button>
      </nav>
      <div class="status-strip">
        <span>{{ currentTime }}</span>
        <span :class="['status-dot', wifiOnline ? 'online' : 'offline']"></span>
        <span>{{ wifiOnline ? 'WiFi 已连接' : 'WiFi 未连接' }}</span>
        <span class="mode-pill">{{ dataMode === 'live' ? '实时' : '本地' }}</span>
      </div>
    </header>

    <section class="workspace">
      <aside class="left-rail">
        <button :class="{ active: !alarmPageOpen }" @click="closeAlarmPage">区域监测</button>
        <button>环境监测</button>
        <button>设备巡检</button>
        <button :class="{ active: alarmPageOpen }" @click="openAlarmPage">告警事件</button>
      </aside>

      <section ref="scenePanelEl" class="scene-panel">
        <img
          class="pipeline-scene"
          @load="updateFirstDeviceAnchor"
          src="/assets/pipeline-digital-twin.png"
          alt="工业管道、储罐、水泵和三台监测设备组成的数字孪生场景"
        />
        <div class="scene-vignette"></div>

        <div class="scene-label source-label">水源 / 储罐</div>
        <div class="scene-label pump-label">泵站 / 出水口</div>

        <article
          class="pipeline-node node-one"
          :data-fusion-state="firstDeviceStatus.tone"
          :title="firstDeviceAlarmTime ? '最近阈值报警接收时间 ' + firstDeviceAlarmTime : undefined"
          role="button"
          tabindex="0"
          aria-label="查看设备1告警事件"
          @click="openFirstDeviceAlarm"
          @keydown.enter="openFirstDeviceAlarm"
          @keydown.space.prevent="openFirstDeviceAlarm"
        >
          <header class="node-one-header">
            <b aria-hidden="true">1</b>
            <div>
              <strong>设备1</strong>
              <span>{{ defaultDeviceId }}</span>
            </div>
            <em :data-online="firstDeviceOnline">{{ firstDeviceOnline ? '在线' : '离线' }}</em>
          </header>
          <div class="node-one-index">
            <span>声振异常指数</span>
            <strong>{{ firstDeviceScore }}<small v-if="firstDeviceScore !== '—'">/100</small></strong>
          </div>
          <div class="node-one-status">
            <component :is="fusionStatusIcon[firstDeviceStatus.tone]" :size="14" aria-hidden="true" />
            {{ firstDeviceStatus.text }}
          </div>
        </article>
        <article class="pipeline-node node-two offline">
          <b>2</b>
          <div>
            <strong>设备2</strong>
            <span>ID: F407_2</span>
            <em>离线</em>
          </div>
        </article>
        <article class="pipeline-node node-three offline">
          <b>3</b>
          <div>
            <strong>设备3</strong>
            <span>ID: F407_3</span>
            <em>离线</em>
          </div>
        </article>

        <div class="scene-legend" aria-label="工业管道场景图例">
          <span><i class="legend-flow"></i>气 / 水体流动方向</span>
          <span><i class="legend-device"></i>监测设备</span>
          <span><i class="legend-pipe"></i>管道</span>
        </div>
      </section>

      <aside class="right-panel">
        <section class="glass-card connection-card">
          <div class="card-title">
            <span>无线链路</span>
            <b :class="wifiOnline ? 'ok' : 'warn'">{{ wifiOnline ? 'ONLINE' : 'OFFLINE' }}</b>
          </div>
          <div :class="['wifi-name', { offline: !wifiOnline }]">{{ wifiDisplayName }}</div>
          <div class="kv">
            <span>设备</span>
            <strong>{{ currentDevice?.id ?? '--' }}</strong>
          </div>
          <div class="kv">
            <span>固件</span>
            <strong :title="`设备最近上报的实际运行版本：${currentDevice?.firmware_version || '暂无数据'}${deviceOnline ? '' : '（设备离线，为最后留存值）'}`">{{ formatFirmwareVersion(currentDevice?.firmware_version) }}</strong>
          </div>
        </section>

        <section class="metric-grid">
          <article class="metric-card metric-card-clickable" @dblclick="openMetricDetail('temperature')">
            <span>温度</span>
            <strong>{{ displayNumber(latest?.temperature_c, 1) }}</strong>
            <em>°C</em>
          </article>
          <article class="metric-card metric-card-clickable" @dblclick="openMetricDetail('humidity')">
            <span>湿度</span>
            <strong>{{ displayNumber(latest?.humidity_pct, 1) }}</strong>
            <em>%RH</em>
          </article>
          <article class="metric-card metric-card-clickable" @dblclick="openMetricDetail('vibration')">
            <span>振动</span>
            <strong>{{ vibrationValue }}</strong>
            <em>mg RMS</em>
          </article>
          <article class="metric-card metric-card-clickable" role="button" tabindex="0" @click="diagnosticsOpen = true" @keydown.enter="diagnosticsOpen = true">
            <span>CPU</span>
            <strong>{{ cpuEstimate }}</strong>
            <em>%</em>
          </article>
          <article class="metric-card metric-card-clickable metric-card-wide audio-metric-card" @dblclick="openAudioDetail">
            <div class="audio-metric-main">
              <span>水音 RMS</span>
              <div class="audio-metric-reading">
                <strong>{{ waterSoundRms }}</strong>
                <em>dBFS</em>
              </div>
            </div>
            <div class="audio-metric-status">
              <strong>{{ waterSoundStatus }}</strong>
              <em>{{ waterSoundFormat }}</em>
            </div>
            <div class="audio-level" role="meter" aria-label="实时水音强度" aria-valuemin="-80" aria-valuemax="0" :aria-valuenow="audioRmsValue ?? undefined">
              <div class="audio-level-track">
                <i v-if="audioLevelPercent != null" class="audio-level-marker" :style="{ left: `${audioLevelPercent}%` }"></i>
              </div>
              <div class="audio-level-ticks" aria-hidden="true">
                <span>-80</span><span>-60</span><span>-40</span><span>-20</span><span>0</span>
              </div>
            </div>
          </article>
        </section>

        <section class="glass-card ota-card">
          <div class="card-title">
            <span>OTA 升级</span>
            <button type="button" class="ota-history-link" title="查看每次升级的进度和结果" @click="navigateTo('ota')">升级记录</button>
          </div>
          <el-select v-model="selectedFirmwareId" placeholder="选择已上传固件" class="dark-select" aria-label="已上传固件列表">
            <el-option
              v-for="fw in firmwares"
              :key="fw.id"
              :label="`${fw.version} / ${fw.size} bytes`"
              :value="fw.id"
            />
          </el-select>
          <el-input
            v-model="firmwareVersion"
            class="ota-version-input"
            placeholder="例如 v1.4.0"
            maxlength="32"
            :aria-invalid="!otaVersionValid"
          >
            <template #prepend>目标固件版本</template>
          </el-input>
          <div class="upload-line">
            <input type="file" accept=".bin" @change="onFileChange" />
            <el-button type="primary" :disabled="!selectedFile || !otaVersionValid" @click="uploadFirmware">上传</el-button>
          </div>
          <el-button
            class="ota-button"
            type="danger"
            :loading="otaStarting"
            :disabled="!currentDeviceId || !selectedFirmwareId || !selectedFirmwareVersionValid || (firmwareVersion !== '' && !otaVersionValid) || !deviceOnline || !mqttConnected"
            @click="startOta"
          >
            下发升级命令
          </el-button>
        </section>
      </aside>
    </section>

    <footer class="bottom-board">
      <section class="glass-card chart-card">
        <div class="card-title trend-title">
          <div>
            <span>实时趋势</span>
            <b>{{ trendSampleCount }} samples</b>
          </div>
          <el-segmented v-model="trendView" :options="trendViewOptions" size="small" />
        </div>
        <div ref="chartEl" class="chart"></div>
      </section>

      <div class="overview-summary">
      <section class="glass-card table-card">
        <div class="card-title">
          <span>设备信息列表</span>
          <b>{{ dashboardDevices.length }} 台</b>
        </div>
        <table>
          <thead>
            <tr>
              <th>设备名称</th>
              <th>状态</th>
              <th>固件v</th>
              <th>数据源</th>
            </tr>
          </thead>
          <tbody>
            <tr
              v-for="device in dashboardDevices"
              :key="device.id"
              :class="{ 'demo-device-row': isDemoDevice(device) }"
              @click="selectDevice(device)"
            >
              <td>{{ device.id }}</td>
              <td :class="isDeviceOnline(device) ? 'ok' : 'warn'">{{ isDeviceOnline(device) ? '在线' : '离线' }}</td>
              <td>{{ formatFirmwareVersion(device.firmware_version) }}</td>
              <td>{{ isDemoDevice(device) ? '演示' : (device.mock ? '模拟' : '实机') }}</td>
            </tr>
          </tbody>
        </table>
      </section>
      <div class="history-storage-placement"><HistoryStoragePanel @cleared="refreshClearedHistory" /></div>
      </div>
    </footer>

    <section v-if="activeMetric" class="detail-page">
      <div :class="['detail-shell', { 'vibration-detail-shell': activeMetric === 'vibration' }]">
        <header class="detail-header">
          <div>
            <span>{{ activeMetric === 'vibration' ? (vibrationChartMode === 'feature' ? '默认最近 15 秒' : '原始波形') : '最近 1 分钟' }}</span>
            <h2>{{ activeMetricConfig.title }}实时数据</h2>
          </div>
          <button type="button" @click="closeMetricDetail">返回</button>
        </header>
        <div class="detail-summary">
          <article>
            <span>当前值</span>
            <strong>{{ formatMetricValue(activeMetricConfig.value(latest)) }}</strong>
            <em>{{ activeMetricConfig.unit }}</em>
          </article>
          <article>
            <span>样本数</span>
            <strong>{{ recentMinuteTelemetry.length }}</strong>
            <em>条</em>
          </article>
          <article>
            <span>设备</span>
            <strong>{{ currentDeviceId }}</strong>
            <em>{{ deviceOnline ? '在线' : '离线' }}</em>
          </article>
        </div>
        <section v-if="activeMetric === 'vibration'" class="vibration-capture-bar">
          <div class="vibration-capture-group">
            <span>视图</span>
            <el-radio-group v-model="vibrationChartMode" size="small" @change="renderDetailChart">
              <el-radio-button value="feature">实时特征</el-radio-button>
              <el-radio-button value="raw">原始波形</el-radio-button>
            </el-radio-group>
          </div>
          <div class="vibration-capture-group">
            <span>采集时长</span>
            <el-radio-group v-model="vibrationDurationSec" size="small" :disabled="vibrationCapturing">
              <el-radio-button v-for="seconds in [5, 10, 30, 60]" :key="seconds" :value="seconds">
                {{ seconds }} 秒
              </el-radio-button>
            </el-radio-group>
            <el-button type="primary" :loading="vibrationCapturing" @click="startVibrationCapture">
              开始采集
            </el-button>
          </div>
          <strong :class="{ ready: vibrationCapture?.status === 'READY' }">
            {{ vibrationCaptureStatusText }}
          </strong>
        </section>
        <div ref="detailChartEl" class="detail-chart"></div>
        <table class="detail-table">
          <thead>
            <tr>
              <th>时间</th>
              <template v-if="activeMetric === 'vibration'">
                <th>X 轴</th>
                <th>Y 轴</th>
                <th>Z 轴</th>
              </template>
              <th v-else>{{ activeMetricConfig.title }}</th>
              <th>设备运行时间</th>
            </tr>
          </thead>
          <tbody>
            <tr v-for="row in recentMinuteTelemetry" :key="row.id">
              <td>{{ new Date(row.server_ts).toLocaleTimeString() }}</td>
              <template v-if="activeMetric === 'vibration'">
                <td>{{ formatMetricValue(row.vibration_x_mg) }} mg RMS</td>
                <td>{{ formatMetricValue(row.vibration_y_mg) }} mg RMS</td>
                <td>{{ formatMetricValue(row.vibration_z_mg) }} mg RMS</td>
              </template>
              <td v-else>{{ formatMetricValue(activeMetricConfig.value(row)) }} {{ activeMetricConfig.unit }}</td>
              <td>{{ Math.round(row.device_uptime_ms / 1000) }} s</td>
            </tr>
            <tr v-if="recentMinuteTelemetry.length === 0">
              <td :colspan="activeMetric === 'vibration' ? 5 : 3">最近 1 分钟暂无数据</td>
            </tr>
          </tbody>
        </table>
      </div>
    </section>

    <DeviceManagementPage v-if="deviceManagementOpen" :key="historyRevision" :devices="devices" :online-timeout-ms="onlineTimeoutMs" :mqtt-connected="mqttConnected" :alarm-revision="deviceAlarmRevision" @close="deviceManagementOpen = false" />
    <OtaHistoryPage v-if="otaHistoryOpen" :device-id="currentDeviceId" @close="otaHistoryOpen = false" />
    <SystemDiagnosticsPage v-if="diagnosticsOpen" :key="`${currentDeviceId}:${historyRevision}`" :device-id="currentDeviceId" :online="deviceOnline" :cpu="latest?.cpu_load_pct ?? null" :update="diagnosticsUpdate" @close="diagnosticsOpen = false" />
    <FaultLogPage v-if="faultPageOpen" :key="historyRevision" :device-id="currentDeviceId" :online="deviceOnline" @close="faultPageOpen = false" />

    <AudioDetailPage v-if="audioDetailOpen" :key="`${currentDeviceId}:${historyRevision}`" :device-id="currentDeviceId" :online="deviceOnline" :mqtt-connected="mqttConnected" :live-telemetry="spectrumUpdate ? [...telemetry, spectrumUpdate] : telemetry" :fusion-analysis="fusionAnalysis" :updates="audioCaptures" @close="closeAudioDetail" @capture="capture => audioCaptures = [capture, ...audioCaptures.filter(item => item.capture_id !== capture.capture_id)]" />

    <section v-if="alarmPageOpen" class="detail-page">
      <div class="detail-shell alarm-shell">
        <header class="detail-header">
          <div>
            <span>自动事件记录</span>
            <h2>报警事件</h2>
          </div>
          <button type="button" @click="closeAlarmPage">返回</button>
        </header>

        <div class="detail-summary alarm-summary">
          <article>
            <span>水音触发阈值</span>
            <div class="alarm-threshold-control">
              <el-input-number
                v-model="audioThresholdDbfs"
                :min="-80"
                :max="-1"
                :step="1"
                :precision="0"
                controls-position="right"
                aria-label="水音触发阈值，单位 dBFS"
                :disabled="audioThresholdSaving"
              />
              <em>dBFS</em>
              <el-button
                type="primary"
                :loading="audioThresholdSaving"
                :disabled="dataMode !== 'live' || !deviceOnline || !mqttConnected || audioThresholdSaving"
                @click="saveAudioThreshold"
              >下发</el-button>
            </div>
            <small class="alarm-threshold-status">{{ audioThresholdStatus }}</small>
          </article>
          <article>
            <span>自动录音</span>
            <strong>10</strong>
            <em>秒 · PCM16 单声道</em>
          </article>
          <article>
            <span>事件记录</span>
            <strong>{{ alarms.length }}</strong>
            <em>条</em>
          </article>
        </div>

        <section class="alarm-content">
          <div class="glass-card alarm-list-card">
            <div class="card-title">
              <span>事件列表</span>
              <b>{{ activeAlarmCount }} 个触发事件</b>
            </div>
            <table>
              <thead>
                <tr>
                  <th>接收时间</th>
                  <th>类型</th>
                  <th>状态</th>
                  <th>测量值</th>
                  <th>录音</th>
                </tr>
              </thead>
              <tbody>
                <tr
                  v-for="alarm in alarms"
                  :key="`${alarm.alarm_id}-${alarm.state}`"
                  :class="{ selected: selectedAlarm?.alarm_id === alarm.alarm_id }"
                  @click="selectAlarm(alarm)"
                >
                  <td>{{ new Date(alarm.received_at).toLocaleString() }}</td>
                  <td>{{ formatAlarmType(alarm.alarm_type) }}</td>
                  <td :class="alarm.state ? 'alarm-active' : 'alarm-cleared'">
                    {{ alarm.state ? '已触发' : '已恢复' }}
                  </td>
                  <td>{{ formatAlarmValue(alarm) }}</td>
                  <td>{{ formatAlarmCaptureStatus(alarm) }}</td>
                </tr>
                <tr v-if="alarms.length === 0">
                  <td colspan="5">暂无报警事件</td>
                </tr>
              </tbody>
            </table>
          </div>

          <div class="glass-card alarm-wave-card">
            <div class="card-title">
              <span>音频信号</span>
              <b>{{ waveformTitle }}</b>
            </div>
            <div ref="alarmWaveformEl" class="alarm-waveform"></div>
            <div v-if="selectedAlarm?.capture?.wav_path" class="alarm-audio-player">
              <audio
                :src="`/api/audio/captures/${selectedAlarm.capture.capture_id}/wav`"
                controls
                preload="metadata"
              ></audio>
              <a :href="`/api/audio/captures/${selectedAlarm.capture.capture_id}/wav`" download>下载 WAV</a>
            </div>
          </div>
        </section>
      </div>
    </section>

    <el-dialog
      v-model="otaDialogVisible"
      class="ota-progress-dialog"
      title="OTA 固件升级"
      width="min(620px, calc(100vw - 32px))"
      :close-on-click-modal="otaTerminal"
      :close-on-press-escape="otaTerminal"
      :show-close="otaTerminal"
    >
      <div class="ota-progress-head">
        <div>
          <span>目标设备</span>
          <strong>{{ currentDeviceId }}</strong>
        </div>
        <div>
          <span>目标版本</span>
          <strong>{{ otaTargetVersion }}</strong>
        </div>
      </div>
      <el-progress
        :percentage="otaProgressPercent"
        :status="otaProgressStatus"
        :stroke-width="14"
      />
      <div class="ota-stage-list">
        <div
          v-for="(stage, index) in otaStages"
          :key="stage.key"
          :class="['ota-stage', { active: index === otaStageIndex, done: index < otaStageIndex || otaSucceeded, failed: otaFailed && index === otaStageIndex }]"
        >
          <i>{{ index < otaStageIndex || otaSucceeded ? '✓' : index + 1 }}</i>
          <span>{{ stage.label }}</span>
        </div>
      </div>
      <div :class="['ota-progress-message', { failed: otaFailed, success: otaSucceeded }]">
        <strong>{{ otaStatusTitle }}</strong>
        <span>{{ otaJob?.message || '正在创建升级任务...' }}</span>
      </div>
      <template #footer>
        <el-button v-if="otaFailed" type="primary" @click="startOta">重新升级</el-button>
        <el-button v-if="otaTerminal" @click="otaDialogVisible = false">关闭</el-button>
      </template>
    </el-dialog>
  </main>
</template>

<script setup lang="ts">
import * as echarts from 'echarts'
import { computed, nextTick, onBeforeUnmount, onMounted, ref, watch } from 'vue'
import { ElMessage, ElMessageBox } from 'element-plus'
import FaultLogPage from './FaultLogPage.vue'
import SystemDiagnosticsPage from './SystemDiagnosticsPage.vue'
import DeviceManagementPage from './DeviceManagementPage.vue'
import OtaHistoryPage from './OtaHistoryPage.vue'
import HistoryStoragePanel from './HistoryStoragePanel.vue'
import AudioDetailPage from './AudioDetailPage.vue'
import type { SpectrumRow } from './audioSpectrum'
import { deviceFusionStatus, formatFusionScore, signalAnalysis } from './audioFusion'
import { audioThresholdPcm, audioThresholdPoints, DEFAULT_AUDIO_THRESHOLD_DBFS } from './audioThreshold'
import { Map as MapIcon, CircleCheck, CircleHelp, Cpu, Download, FileWarning, Siren, TriangleAlert } from 'lucide-vue-next'
import { recentThresholdAlarm } from './recentThresholdAlarm'
import {
  apiGet, apiPost, type AlarmEvent, type AudioCapture, type AudioWaveform,
  type Device, type Firmware, type Telemetry
} from './api'

type MetricKey = 'temperature' | 'humidity' | 'vibration' | 'cpu'
type TrendView = 'environment' | 'audio'

interface OtaJob {
  request_id: string
  device_id: string
  firmware_id: number
  phase: string
  stage: string
  message: string
  received_bytes: number
  total_bytes: number
  error_code: number | string
}

interface OtaJobResponse {
  job: OtaJob
  phase_label?: string
  accepted?: boolean
  message?: string
}

interface VibrationCapture {
  capture_id: number
  device_id: string
  status: 'REQUESTED' | 'CAPTURING' | 'UPLOADING' | 'READY' | 'FAILED'
  duration_sec?: number
  sample_rate_hz: number
  range_g?: number
  sample_count?: number
  received_packets?: number
  total_packets?: number
  fifo_overrun?: boolean
  result_code?: number | null
  error_message?: string
  x?: number[]
  y?: number[]
  z?: number[]
}

const devices = ref<Device[]>([])
const telemetry = ref<Telemetry[]>([])
const historyRevision = ref(0)
const firmwares = ref<Firmware[]>([])
const defaultDeviceId = 'F407_1'
const currentDeviceId = ref(defaultDeviceId)
const mqttConnected = ref(false)
const chartEl = ref<HTMLDivElement>()
const scenePanelEl = ref<HTMLElement>()
let sceneResizeObserver: ResizeObserver | undefined

function updateFirstDeviceAnchor() {
  const panel = scenePanelEl.value
  const image = panel?.querySelector<HTMLImageElement>('.pipeline-scene')
  if (!panel || !image?.naturalWidth || !image.naturalHeight) return

  // Match the top-aligned cover crop so trimming floor space keeps all labels attached.
  const scale = Math.max(panel.clientWidth / image.naturalWidth, panel.clientHeight / image.naturalHeight)
  const offsetX = (panel.clientWidth - image.naturalWidth * scale) / 2
  for (const [name, x, y] of [['one', 542, 303], ['two', 922, 376], ['three', 1335, 448]] as const) {
    panel.style.setProperty(`--device-${name}-x`, `${offsetX + x * scale}px`)
    panel.style.setProperty(`--device-${name}-y`, `${y * scale}px`)
  }
}
const detailChartEl = ref<HTMLDivElement>()
const firmwareVersion = ref('')
const firmwareTarget = ref('stm32f407zg')
const selectedFile = ref<File | null>(null)
const selectedFirmwareId = ref<number>()
const currentTime = ref('')
const configuredWifiName = 'YOUR_WIFI_SSID'
const dataMode = ref<'live' | 'local'>('local')
const onlineTimeoutMs = ref(10_000)
const trendView = ref<TrendView>('environment')
const activeMetric = ref<MetricKey | null>(null)
const detailTelemetry = ref<Telemetry[]>([])
const detailLoading = ref(false)
const vibrationChartMode = ref<'feature' | 'raw'>('feature')
const vibrationDurationSec = ref(10)
const vibrationCapture = ref<VibrationCapture | null>(null)
const vibrationCapturing = ref(false)
const audioDetailOpen = ref(false)
const firstDeviceSpectrumHistory = ref<SpectrumRow[]>([])
const selectedSpectrumHistory = ref<SpectrumRow[]>([])
const spectrumHistory = computed(() => currentDeviceId.value === defaultDeviceId
  ? firstDeviceSpectrumHistory.value : selectedSpectrumHistory.value)
const spectrumUpdate = computed(() => spectrumHistory.value[spectrumHistory.value.length - 1])
const faultPageOpen = ref(false)
const deviceManagementOpen = ref(false)
const diagnosticsOpen = ref(false)
const diagnosticsUpdate = ref(null)
const deviceAlarmRevision = ref(0)
const otaHistoryOpen = ref(false)
type NavigationPage = 'overview' | 'devices' | 'ota' | 'faults'
const activeNavigation = computed<NavigationPage>(() => deviceManagementOpen.value ? 'devices'
  : otaHistoryOpen.value ? 'ota' : faultPageOpen.value ? 'faults' : 'overview')

function navigateTo(page: NavigationPage) {
  closeMetricDetail()
  closeAudioDetail()
  closeAlarmPage()
  deviceManagementOpen.value = page === 'devices'
  otaHistoryOpen.value = page === 'ota'
  faultPageOpen.value = page === 'faults'
}
const audioCaptures = ref<AudioCapture[]>([])
const alarmPageOpen = ref(false)
const alarms = ref<AlarmEvent[]>([])
const audioThresholdDbfs = ref(DEFAULT_AUDIO_THRESHOLD_DBFS)
const audioThresholdChartDbfs = ref(DEFAULT_AUDIO_THRESHOLD_DBFS)
const audioThresholdSaving = ref(false)
const audioThresholdStatus = ref('上电默认 -40 dBFS；当前设备配置未读取')
const firstDeviceAlarms = ref<AlarmEvent[]>([])
const alarmClock = ref(Date.now())
const firstDeviceRecentAlarm = computed(() => recentThresholdAlarm(firstDeviceAlarms.value, alarmClock.value))
const firstDeviceAlarmTime = computed(() => firstDeviceRecentAlarm.value
  ? new Date(firstDeviceRecentAlarm.value.received_at).toLocaleString('zh-CN', {
      month: '2-digit', day: '2-digit', hour: '2-digit', minute: '2-digit', second: '2-digit', hour12: false
    })
  : '')
let firstDeviceAlarmTimer: number | undefined
let firstDeviceAlarmLoading = false
let firstDeviceAlarmDisposed = false
const selectedAlarm = ref<AlarmEvent | null>(null)
const alarmWaveform = ref<AudioWaveform | null>(null)
const alarmWaveformEl = ref<HTMLDivElement>()
const otaDialogVisible = ref(false)
const otaStarting = ref(false)
const otaJob = ref<OtaJob | null>(null)
const otaTargetVersion = ref('--')
const otaInstallRequested = ref(false)
const otaSuccessNotified = ref(false)
let otaPollTimer: number | undefined
let vibrationPollTimer: number | undefined
let otaPollBusy = false
let chart: echarts.ECharts | undefined
let detailChart: echarts.ECharts | undefined
let alarmWaveformChart: echarts.ECharts | undefined
let detailZoomInitialized = false

const otaStages = [
  { key: 'WAITING_DEVICE', label: '等待设备' },
  { key: 'ERASING', label: '擦除暂存区' },
  { key: 'DOWNLOADING', label: '下载固件' },
  { key: 'VERIFYING', label: '完整性校验' },
  { key: 'REBOOTING', label: '重启安装' },
  { key: 'CONFIRMING', label: '自检确认' },
  { key: 'SUCCESS', label: '升级成功' }
] as const

const otaFailed = computed(() => otaJob.value?.phase === 'FAILED' || otaJob.value?.phase === 'CANCELLED')
const otaSucceeded = computed(() => otaJob.value?.phase === 'SUCCESS')
const otaTerminal = computed(() => otaFailed.value || otaSucceeded.value)
const otaStageIndex = computed(() => {
  const index = otaStages.findIndex((item) => item.key === otaJob.value?.stage)
  return index >= 0 ? index : 0
})
const otaProgressPercent = computed(() => {
  const job = otaJob.value
  if (!job) return 0
  if (otaSucceeded.value) return 100
  if (job.phase === 'TRANSFERRING') {
    const ratio = job.total_bytes > 0 ? job.received_bytes / job.total_bytes : 0
    return Math.max(10, Math.min(75, Math.round(10 + ratio * 65)))
  }
  return [5, 10, 75, 84, 91, 97, 100][otaStageIndex.value]
})
const otaProgressStatus = computed(() => otaFailed.value ? 'exception' : (otaSucceeded.value ? 'success' : undefined))
const otaStatusTitle = computed(() => {
  if (otaSucceeded.value) return 'OTA 升级成功'
  if (otaFailed.value) return 'OTA 升级失败'
  return otaStages[otaStageIndex.value]?.label ?? '正在处理'
})

const sampleFirmwares: Firmware[] = [
  {
    id: 1,
    version: '1.0.1',
    target: 'stm32f407zg',
    size: 19888,
    sha256: 'local-demo-firmware',
    uploaded_at: new Date().toISOString()
  }
]

const demoDeviceIds = new Set(['F407_2', 'F407_3'])
const demoDevices: Device[] = ['F407_2', 'F407_3'].map((id) => ({
  id,
  firmware_version: '',
  online: 0,
  last_seen: '',
  rssi: null,
  uptime_ms: 0,
  mock: 1,
  wifi_online: 0,
  wifi_ssid: ''
}))
const f4071OfflinePlaceholder: Device = {
  id: defaultDeviceId,
  firmware_version: '',
  online: 0,
  last_seen: '',
  rssi: null,
  uptime_ms: 0,
  mock: 0,
  wifi_online: 0,
  wifi_ssid: ''
}

const currentDevice = computed(() => devices.value.find((item) => item.id === currentDeviceId.value))
const firstDevice = computed(() => devices.value.find((item) => item.id === defaultDeviceId))
const firstDeviceOnline = computed(() => firstDevice.value ? isDeviceOnline(firstDevice.value) : false)
const firstDeviceFusion = computed(() => signalAnalysis(firstDeviceSpectrumHistory.value, defaultDeviceId, firstDeviceOnline.value, alarmClock.value))
const fusionAnalysis = computed(() => currentDeviceId.value === defaultDeviceId ? firstDeviceFusion.value
  : signalAnalysis(spectrumHistory.value, currentDeviceId.value, deviceOnline.value, alarmClock.value))
const firstDeviceScore = computed(() => formatFusionScore(firstDeviceFusion.value, 2))
const firstDeviceStatus = computed(() => deviceFusionStatus(firstDeviceFusion.value, firstDeviceOnline.value))
const fusionStatusIcon = { normal: CircleCheck, suspect: TriangleAlert, alarm: Siren, unavailable: CircleHelp }
const dashboardDevices = computed(() => {
  const realF407 = devices.value.find((item) => item.id === defaultDeviceId) ?? f4071OfflinePlaceholder
  return [realF407, ...demoDevices]
})
const latest = computed(() => telemetry.value.length > 0 ? telemetry.value[telemetry.value.length - 1] : undefined)
const deviceOnline = computed(() => currentDevice.value ? isDeviceOnline(currentDevice.value) : false)
const audioRmsValue = computed(() => {
  const value = latest.value?.audio_rms_dbfs
  return deviceOnline.value && value != null && Number.isFinite(value) ? value : null
})
const waterSoundRms = computed(() => audioRmsValue.value?.toFixed(1) ?? '--')
const audioLevelPercent = computed(() => audioRmsValue.value == null ? null : Math.max(0, Math.min(100, (audioRmsValue.value + 80) / 80 * 100)))
const wifiOnline = computed(() => deviceOnline.value && Boolean(currentDevice.value?.wifi_online))
const wifiDisplayName = computed(() => wifiOnline.value ? (currentDevice.value?.wifi_ssid || configuredWifiName) : '未连接')
const vibrationValue = computed(() => {
  const value = vibrationTotalMg(latest.value)
  return value == null ? '--' : `${Math.round(value)}`
})
const cpuEstimate = computed(() => {
  if (latest.value?.cpu_load_pct != null) return Math.round(latest.value.cpu_load_pct)
  return '--'
})
const metricConfigs: Record<MetricKey, { title: string, unit: string, value: (row?: Telemetry) => number | null | undefined }> = {
  temperature: { title: '温度', unit: '°C', value: (row) => row?.temperature_c },
  humidity: { title: '湿度', unit: '%RH', value: (row) => row?.humidity_pct },
  vibration: { title: '振动', unit: 'mg RMS', value: vibrationTotalMg },
  cpu: { title: 'CPU', unit: '%', value: (row) => row?.cpu_load_pct }
}
const activeMetricConfig = computed(() => metricConfigs[activeMetric.value ?? 'temperature'])
const trendViewOptions = [
  { label: '环境与振动', value: 'environment' },
  { label: '管道水音', value: 'audio' }
]
const audioTrendRows = computed(() => telemetry.value.filter((item) => item.audio_rms_dbfs != null))
const trendSampleCount = computed(() => trendView.value === 'audio' ? audioTrendRows.value.length : telemetry.value.length)
const latestAudioCapture = computed(() => audioCaptures.value[0])
const latestAudioStatus = computed(() => latestAudioCapture.value ? formatAudioStatus(latestAudioCapture.value.status) : '待采集')
const waterSoundStatus = computed(() => latestAudioCapture.value?.wav_path ? '可播放' : latestAudioStatus.value)
const waterSoundFormat = computed(() => {
  const sampleRate = latestAudioCapture.value?.sample_rate_hz
  return `${sampleRate && sampleRate > 0 ? `${sampleRate / 1000} kHz` : '-- kHz'} · PCM`
})
const activeAlarmCount = computed(() => alarms.value.filter((alarm) => alarm.state === 1).length)
const waveformTitle = computed(() => {
  const alarm = selectedAlarm.value
  if (!alarm) return '请选择水音事件'
  if (alarm.capture?.wav_path) return `${alarm.capture.duration_sec} s · ${alarm.capture.sample_rate_hz / 1000} kHz`
  return formatAlarmCaptureStatus(alarm)
})
const waveformPlaceholder = computed(() => {
  const alarm = selectedAlarm.value
  if (!alarm) return '从左侧事件列表选择一条水音报警'
  if (alarm.alarm_type !== 2 || alarm.state !== 1) return '该事件没有关联水音录音'
  if (alarm.capture?.status === 'FAILED') return alarm.capture.error_message || '录音上传失败'
  if (!deviceOnline.value) return '设备当前离线，录音保留在设备 Flash，联网后自动续传'
  return '设备正在采集或上传 PCM，完成后将自动显示音频信号'
})
const recentMinuteTelemetry = computed(() => {
  const cutoff = Date.now() - 60_000
  const source = detailTelemetry.value.length > 0 ? detailTelemetry.value : telemetry.value
  return source.filter((item) => Date.parse(item.server_ts) >= cutoff)
})
const vibrationCaptureStatusText = computed(() => {
  const capture = vibrationCapture.value
  if (!capture) return '尚未采集原始波形'
  if (capture.status === 'READY') {
    return `${capture.sample_count ?? 0} 组样本${capture.fifo_overrun ? ' · FIFO 溢出' : ' · 数据完整'}`
  }
  if (capture.status === 'UPLOADING') {
    return `上传中 · 已收到 ${capture.received_packets ?? 0} 包`
  }
  if (capture.status === 'FAILED') {
    return capture.error_message || `采集失败 · 结果码 ${capture.result_code ?? '--'}`
  }
  return capture.status === 'CAPTURING' ? '设备采集中' : '等待设备确认'
})

function displayNumber(value: number | null | undefined, digits: number) {
  return value == null ? '--' : value.toFixed(digits)
}

function vibrationTotalMg(row?: Telemetry) {
  if (!row) return null
  if (row.noise_raw != null) return row.noise_raw
  const x = row.vibration_x_mg
  const y = row.vibration_y_mg
  const z = row.vibration_z_mg
  if (x == null || y == null || z == null) return null
  return Math.sqrt(x ** 2 + y ** 2 + z ** 2)
}

function formatAudioStatus(status: string) {
  const map: Record<string, string> = {
    REQUESTED: '命令已发布',
    ACCEPTED: '已接受',
    CAPTURING: '采集中',
    RECORDING: '采集中',
    RECORDED: '本地已保存',
    UPLOADING: '上传中',
    READY: '可播放',
    FAILED: '失败'
  }
  return map[status] ?? status
}


function formatAlarmType(alarmType: number) {
  if (alarmType === 1) return '振动'
  if (alarmType === 2) return '水音'
  return `设备告警 ${alarmType}`
}

function pcmRmsToDbfs(value: number) {
  return 20 * Math.log10(Math.max(Math.abs(value) / 32768, 1e-9))
}

function formatAlarmValue(alarm: AlarmEvent) {
  if (alarm.alarm_type === 2) {
    return `${pcmRmsToDbfs(alarm.value).toFixed(1)} dBFS / 阈值 ${pcmRmsToDbfs(alarm.threshold).toFixed(1)} dBFS`
  }
  if (alarm.alarm_type === 1) return `${alarm.value} mg / 阈值 ${alarm.threshold} mg`
  return `${alarm.value} / ${alarm.threshold}`
}

function formatAlarmCaptureStatus(alarm: AlarmEvent) {
  if (alarm.alarm_type !== 2 || alarm.state !== 1) return '--'
  if (!alarm.capture) return '等待录音'
  return formatAudioStatus(alarm.capture.status)
}

function formatMetricValue(value: number | null | undefined) {
  if (value == null) return '--'
  return Number.isInteger(value) ? String(value) : value.toFixed(1)
}

function formatFirmwareVersion(version: string | null | undefined) {
  if (!version) return '--'
  const clean = version.replace(/^[vV]/, '')
  const display = /^\d+\.\d+\.\d+\.0$/.test(clean) ? clean.slice(0, -2) : clean
  return `v${display}`
}

function isDeviceOnline(device: Device) {
  if (demoDeviceIds.has(device.id)) return false
  if (!device.online || !device.last_seen) return false
  const lastSeenMs = Date.parse(device.last_seen)
  if (Number.isNaN(lastSeenMs)) return false
  return Date.now() - lastSeenMs <= onlineTimeoutMs.value
}

function isDemoDevice(device: Device) {
  return demoDeviceIds.has(device.id)
}

function upsertDevice(row: Device) {
  const index = devices.value.findIndex((item) => item.id === row.id)
  if (index >= 0) {
    devices.value.splice(index, 1, row)
  } else {
    devices.value = [row, ...devices.value]
  }
}

function updateClock() {
  alarmClock.value = Date.now()
  currentTime.value = new Date().toLocaleTimeString('zh-CN', { hour12: false })
}

function selectDevice(row?: Device) {
  if (!row || isDemoDevice(row)) return
  currentDeviceId.value = row.id
  loadTelemetry()
  connectWs()
}

async function loadDevices() {
  try {
    devices.value = await apiGet<Device[]>('/api/devices')
    dataMode.value = 'live'
  } catch {
    devices.value = []
    dataMode.value = 'local'
  }
  currentDeviceId.value = defaultDeviceId
}

async function loadTelemetry() {
  const revision = historyRevision.value
  try {
    const records = await apiGet<Telemetry[]>(`/api/devices/${currentDeviceId.value}/telemetry?limit=300`)
    if (revision !== historyRevision.value) return
    telemetry.value = records
    dataMode.value = 'live'
  } catch {
    telemetry.value = []
    dataMode.value = 'local'
  }
  renderChart()
}

async function loadDetailTelemetry() {
  const revision = historyRevision.value
  detailLoading.value = true
  try {
    const records = await apiGet<Telemetry[]>(
      `/api/devices/${currentDeviceId.value}/telemetry?limit=50000&since_hours=24`
    )
    if (revision !== historyRevision.value) return
    detailTelemetry.value = records
    dataMode.value = 'live'
  } catch {
    if (revision !== historyRevision.value) return
    detailTelemetry.value = telemetry.value
    dataMode.value = 'local'
  } finally {
    detailLoading.value = false
  }
}

async function loadFirmwares() {
  try {
    firmwares.value = await apiGet<Firmware[]>('/api/firmware')
    dataMode.value = 'live'
  } catch {
    firmwares.value = sampleFirmwares
    dataMode.value = 'local'
  }
  if (!selectedFirmwareId.value && firmwares.value[0]) {
    selectedFirmwareId.value = firmwares.value[0].id
  }
}

async function loadAudioCaptures() {
  const revision = historyRevision.value
  try {
    const records = await apiGet<AudioCapture[]>(`/api/devices/${currentDeviceId.value}/audio/captures?limit=20`)
    if (revision !== historyRevision.value) return
    audioCaptures.value = records
    dataMode.value = 'live'
  } catch {
    audioCaptures.value = []
  }
}

async function loadHealth() {
  try {
    const health = await apiGet<{ mqtt: { connected: boolean }, device_online_timeout_sec?: number }>('/api/health')
    mqttConnected.value = health.mqtt.connected
    onlineTimeoutMs.value = Math.max(3000, (health.device_online_timeout_sec ?? 10) * 1000)
    dataMode.value = 'live'
  } catch {
    mqttConnected.value = false
    dataMode.value = 'local'
  }
}

function renderChart() {
  nextTick(() => {
    if (!chartEl.value) return
    chart ??= echarts.init(chartEl.value)
    const x = telemetry.value.map((item) => new Date(item.server_ts).toLocaleTimeString())
    const isAudioView = trendView.value === 'audio'
    const audioPoints = telemetry.value.map((item) => item.audio_rms_dbfs)
    const thresholdPoints = audioThresholdPoints(audioPoints, audioThresholdChartDbfs.value)
      .flatMap((value, index): [number, number][] => value === null ? [] : [[index, value]])
    const thresholdLabel = `达到阈值 ≥ ${audioThresholdChartDbfs.value} dBFS`
    chart.setOption({
      backgroundColor: 'transparent',
      color: isAudioView ? ['#65d6ff'] : ['#20e0ff', '#42f29b', '#ffb34a'],
      grid: { top: 28, right: 18, bottom: 26, left: isAudioView ? 54 : 38 },
      tooltip: { trigger: 'axis', backgroundColor: 'rgba(4, 18, 31, 0.92)', borderColor: '#1f8fbf', textStyle: { color: '#dff7ff' } },
      legend: {
        data: isAudioView ? ['水音 RMS', thresholdLabel] : ['温度', '湿度', '振动'],
        right: 8,
        textStyle: { color: '#a9d8e8' }
      },
      graphic: isAudioView && audioTrendRows.value.length === 0
        ? {
            type: 'text',
            left: 'center',
            top: 'middle',
            style: {
              text: '等待 INMP441 RMS 数据',
              fill: '#7daec1',
              fontSize: 14
            }
          }
        : undefined,
      xAxis: {
        type: 'category',
        data: x,
        axisLine: { lineStyle: { color: '#23647d' } },
        axisLabel: { color: '#7daec1' }
      },
      yAxis: {
        type: 'value',
        name: isAudioView ? 'dBFS' : '',
        nameTextStyle: { color: '#7daec1' },
        splitLine: { lineStyle: { color: 'rgba(82, 170, 201, 0.14)' } },
        axisLabel: { color: '#7daec1' }
      },
      series: isAudioView
        ? [
            {
              name: '水音 RMS',
              type: 'line',
              smooth: true,
              symbol: 'none',
              connectNulls: false,
              data: audioPoints
            },
            {
              name: thresholdLabel,
              type: 'scatter',
              symbol: 'circle',
              symbolSize: 9,
              z: 10,
              itemStyle: { color: '#F16A6A', borderColor: '#fff', borderWidth: 1 },
              data: thresholdPoints
            }
          ]
        : [
            { name: '温度', type: 'line', smooth: true, symbol: 'none', data: telemetry.value.map((item) => item.temperature_c) },
            { name: '湿度', type: 'line', smooth: true, symbol: 'none', data: telemetry.value.map((item) => item.humidity_pct) },
            { name: '振动', type: 'line', smooth: true, symbol: 'none', data: telemetry.value.map(vibrationTotalMg) }
          ]
    }, true)
  })
}

async function openMetricDetail(metric: MetricKey) {
  activeMetric.value = metric
  detailZoomInitialized = false
  if (metric !== 'vibration') vibrationChartMode.value = 'feature'
  await loadDetailTelemetry()
  renderDetailChart()
}

function closeMetricDetail() {
  stopVibrationPolling()
  activeMetric.value = null
  detailTelemetry.value = []
  detailChart?.dispose()
  detailChart = undefined
  detailZoomInitialized = false
}

function stopVibrationPolling() {
  if (vibrationPollTimer != null) window.clearInterval(vibrationPollTimer)
  vibrationPollTimer = undefined
}

async function pollVibrationCapture() {
  const revision = historyRevision.value
  const capture = vibrationCapture.value
  if (!capture || capture.status === 'READY' || capture.status === 'FAILED') {
    stopVibrationPolling()
    vibrationCapturing.value = false
    return
  }
  try {
    const record = await apiGet<VibrationCapture>(
      `/api/devices/${currentDeviceId.value}/vibration/captures/${capture.capture_id}`
    )
    if (revision !== historyRevision.value) return
    vibrationCapture.value = record
    renderDetailChart()
    if (vibrationCapture.value.status === 'READY') {
      stopVibrationPolling()
      vibrationCapturing.value = false
      ElMessage.success('振动原始波形采集完成')
    } else if (vibrationCapture.value.status === 'FAILED') {
      stopVibrationPolling()
      vibrationCapturing.value = false
      ElMessage.error(vibrationCapture.value.error_message || '设备拒绝振动采集命令')
    }
  } catch {
    // A transient HTTP failure must not cancel a capture already running on the device.
  }
}

async function startVibrationCapture() {
  vibrationCapturing.value = true
  vibrationChartMode.value = 'raw'
  stopVibrationPolling()
  try {
    vibrationCapture.value = await apiPost<VibrationCapture>(
      `/api/devices/${currentDeviceId.value}/vibration/captures`,
      { duration_sec: vibrationDurationSec.value }
    )
    renderDetailChart()
    vibrationPollTimer = window.setInterval(() => void pollVibrationCapture(), 1000)
    ElMessage.success('振动采集命令已发布')
  } catch (error) {
    vibrationCapturing.value = false
    ElMessage.error(error instanceof Error ? error.message : '振动采集命令发布失败')
  }
}

async function openAudioDetail() {
  audioDetailOpen.value = true
  activeMetric.value = null
}

function closeAudioDetail() {
  audioDetailOpen.value = false
  detailTelemetry.value = []
}

async function refreshFirstDeviceAlarms() {
  if (firstDeviceAlarmLoading || firstDeviceAlarmDisposed) return
  firstDeviceAlarmLoading = true
  const revision = historyRevision.value
  try {
    const events = await apiGet<AlarmEvent[]>(`/api/devices/${defaultDeviceId}/alarms?limit=500`)
    if (!firstDeviceAlarmDisposed && revision === historyRevision.value) firstDeviceAlarms.value = events
  } catch {
    // Preserve known alerts on network failure; the clock still expires them.
  } finally {
    firstDeviceAlarmLoading = false
  }
}

async function openFirstDeviceAlarm() {
  const recent = firstDeviceRecentAlarm.value
  currentDeviceId.value = defaultDeviceId
  await openAlarmPage()
  if (!alarmPageOpen.value || !recent) return
  const match = alarms.value.find((alarm) => alarm.alarm_id === recent.alarm_id && alarm.state === 1)
  if (match) await selectAlarm(match)
}

async function loadAlarms() {
  const revision = historyRevision.value
  const previous = selectedAlarm.value
  const records = await apiGet<AlarmEvent[]>(
    `/api/devices/${currentDeviceId.value}/alarms?limit=100`
  )
  if (revision !== historyRevision.value) return
  alarms.value = records
  if (alarms.value.length === 0) {
    selectedAlarm.value = null
    alarmWaveform.value = null
    renderAlarmWaveform()
    return
  }

  const matching = previous
    ? alarms.value.find((item) => item.alarm_id === previous.alarm_id && item.state === previous.state)
    : undefined
  const next = matching
    ?? alarms.value.find((item) => item.alarm_type === 2 && item.state === 1)
    ?? alarms.value[0]
  const wavBecameReady = Boolean(next.capture?.wav_path)
    && next.capture?.wav_path !== previous?.capture?.wav_path
  selectedAlarm.value = next
  if (wavBecameReady || !alarmWaveform.value) await loadAlarmWaveform(next)
}

async function openAlarmPage() {
  closeMetricDetail()
  closeAudioDetail()
  alarmPageOpen.value = true
  try {
    await loadAlarms()
  } catch (error) {
    alarms.value = []
    selectedAlarm.value = null
    alarmWaveform.value = null
    renderAlarmWaveform()
    ElMessage.error(error instanceof Error ? error.message : '报警事件加载失败')
  }
}

async function saveAudioThreshold() {
  if (audioThresholdSaving.value || dataMode.value !== 'live' ||
      !deviceOnline.value || !mqttConnected.value) return
  let pcm: number
  try {
    pcm = audioThresholdPcm(audioThresholdDbfs.value)
  } catch (error) {
    ElMessage.error(error instanceof Error ? error.message : '水音阈值无效')
    return
  }
  audioThresholdSaving.value = true
  try {
    await apiPost(`/api/devices/${currentDeviceId.value}/config`, {
      telemetry_period_ms: 2000,
      vibration_odr_hz: 100,
      vibration_watermark: 16,
      flags: 0,
      vibration_threshold_mg: 0,
      audio_threshold_pcm: pcm
    })
    audioThresholdChartDbfs.value = audioThresholdDbfs.value
    renderChart()
    audioThresholdStatus.value = `已发布 ${audioThresholdDbfs.value} dBFS；以新告警阈值核对是否生效，重启后恢复默认`
    ElMessage.success('阈值配置已发布；页面尚不能读取设备 ACK')
  } catch (error) {
    audioThresholdStatus.value = '下发失败，设备阈值未确认'
    ElMessage.error(error instanceof Error ? error.message : '阈值下发失败')
  } finally {
    audioThresholdSaving.value = false
  }
}

function closeAlarmPage() {
  alarmPageOpen.value = false
  alarms.value = []
  selectedAlarm.value = null
  alarmWaveform.value = null
  alarmWaveformChart?.dispose()
  alarmWaveformChart = undefined
}

async function selectAlarm(alarm: AlarmEvent) {
  selectedAlarm.value = alarm
  await loadAlarmWaveform(alarm)
}

async function loadAlarmWaveform(alarm: AlarmEvent) {
  const revision = historyRevision.value
  alarmWaveform.value = null
  if (alarm.alarm_type === 2 && alarm.state === 1 && alarm.capture?.wav_path) {
    try {
      const waveform = await apiGet<AudioWaveform>(
        `/api/audio/captures/${alarm.capture.capture_id}/waveform?points=1200`
      )
      if (revision !== historyRevision.value) return
      alarmWaveform.value = waveform
    } catch {
      alarmWaveform.value = null
    }
  }
  renderAlarmWaveform()
}

function renderAlarmWaveform() {
  nextTick(() => {
    if (!alarmWaveformEl.value || !alarmPageOpen.value) return
    if (!alarmWaveformChart || alarmWaveformChart.getDom() !== alarmWaveformEl.value) {
      alarmWaveformChart?.dispose()
      alarmWaveformChart = echarts.init(alarmWaveformEl.value)
    }
    const envelope = alarmWaveform.value
    const maximum = envelope
      ? envelope.times_ms.map((time, index) => [time / 1000, envelope.maximum[index]])
      : []
    const minimum = envelope
      ? envelope.times_ms.map((time, index) => [time / 1000, envelope.minimum[index]])
      : []
    const absolutePeak = [...maximum, ...minimum].reduce((peak, point) => {
      const value = Number(point[1])
      return Number.isFinite(value) ? Math.max(peak, Math.abs(value)) : peak
    }, 0)
    const paddedPeak = Math.min(1, Math.max(0.001, absolutePeak * 1.2))
    const magnitude = 10 ** Math.floor(Math.log10(paddedPeak))
    const normalizedPeak = paddedPeak / magnitude
    const niceFactor = normalizedPeak <= 1 ? 1 : normalizedPeak <= 2 ? 2 : normalizedPeak <= 5 ? 5 : 10
    const axisLimit = niceFactor * magnitude
    const amplitudeDigits = axisLimit < 0.01 ? 4 : axisLimit < 0.1 ? 3 : 2
    alarmWaveformChart.setOption({
      animation: false,
      backgroundColor: 'transparent',
      color: ['#52f0b4', '#52f0b4'],
      grid: { top: 24, right: 20, bottom: 42, left: 56 },
      tooltip: {
        trigger: 'axis',
        backgroundColor: 'rgba(4, 18, 31, 0.94)',
        borderColor: '#20e0ff',
        textStyle: { color: '#dff7ff' },
        valueFormatter: (value: unknown) => Number(value).toFixed(Math.max(3, amplitudeDigits))
      },
      graphic: maximum.length === 0
        ? {
            type: 'text', left: 'center', top: 'middle',
            style: { text: waveformPlaceholder.value, fill: '#7daec1', fontSize: 14 }
          }
        : undefined,
      xAxis: {
        type: 'value', name: '秒', min: 0,
        max: envelope?.duration_sec ?? 10,
        nameTextStyle: { color: '#9ed2e2' },
        axisLine: { lineStyle: { color: '#23647d' } },
        axisLabel: { color: '#9ed2e2', formatter: (value: number) => value.toFixed(1) }
      },
      yAxis: {
        type: 'value', name: '归一化幅值', min: -axisLimit, max: axisLimit,
        nameTextStyle: { color: '#9ed2e2' },
        axisLabel: {
          color: '#9ed2e2',
          formatter: (value: number) => Math.abs(value) < Number.EPSILON ? '0' : value.toFixed(amplitudeDigits)
        },
        splitLine: { lineStyle: { color: 'rgba(82, 170, 201, 0.14)' } }
      },
      series: [
        {
          name: '正峰值', type: 'line', symbol: 'none', data: maximum,
          lineStyle: { width: 1.5, color: '#52f0b4' },
          areaStyle: { color: 'rgba(82, 240, 180, 0.4)' },
          markLine: {
            silent: true,
            symbol: 'none',
            label: { show: false },
            lineStyle: { color: 'rgba(158, 210, 226, 0.4)', width: 1 },
            data: [{ yAxis: 0 }]
          }
        },
        {
          name: '负峰值', type: 'line', symbol: 'none', data: minimum,
          lineStyle: { width: 1.5, color: '#52f0b4' },
          areaStyle: { color: 'rgba(82, 240, 180, 0.4)' }
        }
      ]
    }, true)
    requestAnimationFrame(() => alarmWaveformChart?.resize())
  })
}


function renderDetailChart() {
  nextTick(() => {
    if (!detailChartEl.value || !activeMetric.value) return
    if (!detailChart || detailChart.getDom() !== detailChartEl.value) {
      detailChart?.dispose()
      detailChart = echarts.init(detailChartEl.value)
    }
    if (activeMetric.value === 'vibration' && vibrationChartMode.value === 'raw') {
      const capture = vibrationCapture.value
      const sampleRate = capture?.sample_rate_hz || 100
      const count = Math.min(capture?.x?.length ?? 0,
                             capture?.y?.length ?? 0,
                             capture?.z?.length ?? 0)
      const makePoints = (values?: number[]) =>
        (values ?? []).slice(0, count).map((value, index) => [index / sampleRate, value])
      detailChart.setOption({
        backgroundColor: 'transparent',
        color: ['#4b8dff', '#55d37a', '#ff8552'],
        grid: { top: 42, right: 24, bottom: 56, left: 64 },
        tooltip: { trigger: 'axis', backgroundColor: 'rgba(4, 18, 31, 0.94)', borderColor: '#20e0ff', textStyle: { color: '#dff7ff' } },
        legend: { top: 8, right: 16, data: ['X 原始码', 'Y 原始码', 'Z 原始码'], textStyle: { color: '#9ed2e2' } },
        graphic: count === 0
          ? { type: 'text', left: 'center', top: 'middle', style: { text: vibrationCaptureStatusText.value, fill: '#7daec1', fontSize: 14 } }
          : undefined,
        dataZoom: [
          { type: 'inside', filterMode: 'none', zoomOnMouseWheel: true, moveOnMouseMove: true },
          { type: 'slider', height: 22, bottom: 4, borderColor: '#1f8fbf', fillerColor: 'rgba(32, 224, 255, 0.18)', handleStyle: { color: '#20e0ff' }, textStyle: { color: '#9ed2e2' } }
        ],
        xAxis: { type: 'value', name: '时间 (s)', axisLine: { lineStyle: { color: '#23647d' } }, axisLabel: { color: '#9ed2e2' }, nameTextStyle: { color: '#9ed2e2' } },
        yAxis: { type: 'value', name: '原始码值', splitLine: { lineStyle: { color: 'rgba(82, 170, 201, 0.14)' } }, axisLabel: { color: '#9ed2e2' }, nameTextStyle: { color: '#9ed2e2' } },
        series: [
          { name: 'X 原始码', type: 'line', symbol: 'none', sampling: 'lttb', data: makePoints(capture?.x) },
          { name: 'Y 原始码', type: 'line', symbol: 'none', sampling: 'lttb', data: makePoints(capture?.y) },
          { name: 'Z 原始码', type: 'line', symbol: 'none', sampling: 'lttb', data: makePoints(capture?.z) }
        ]
      }, true)
      requestAnimationFrame(() => detailChart?.resize())
      return
    }
    const config = activeMetricConfig.value
    const rows = detailTelemetry.value.length > 0 ? detailTelemetry.value : telemetry.value
    const totalPoints = rows
      .map((item) => [Date.parse(item.server_ts), config.value(item)] as [number, number | null | undefined])
      .filter(([time, value]) => !Number.isNaN(time) && value != null) as [number, number][]
    const axisPoints = {
      x: rows
        .map((item) => [Date.parse(item.server_ts), item.vibration_x_mg] as [number, number | null | undefined])
        .filter(([time, value]) => !Number.isNaN(time) && value != null) as [number, number][],
      y: rows
        .map((item) => [Date.parse(item.server_ts), item.vibration_y_mg] as [number, number | null | undefined])
        .filter(([time, value]) => !Number.isNaN(time) && value != null) as [number, number][],
      z: rows
        .map((item) => [Date.parse(item.server_ts), item.vibration_z_mg] as [number, number | null | undefined])
        .filter(([time, value]) => !Number.isNaN(time) && value != null) as [number, number][]
    }
    const chartPoints = activeMetric.value === 'vibration'
      ? [...axisPoints.x, ...axisPoints.y, ...axisPoints.z].sort((a, b) => a[0] - b[0])
      : totalPoints
    const lastPointTime = chartPoints.length > 0 ? chartPoints[chartPoints.length - 1][0] : Date.now()
    const firstPointTime = chartPoints.length > 0 ? chartPoints[0][0] : lastPointTime - 60_000
    const initialWindowMs = activeMetric.value === 'vibration' ? 15_000 : 60_000
    const initialStart = Math.max(firstPointTime, lastPointTime - initialWindowMs)
    const dataZoom = detailZoomInitialized
      ? [
          {
            type: 'inside',
            xAxisIndex: 0,
            filterMode: 'filter',
            zoomOnMouseWheel: true,
            moveOnMouseWheel: false,
            moveOnMouseMove: true
          },
          {
            type: 'slider',
            xAxisIndex: 0,
            filterMode: 'filter',
            height: 22,
            bottom: 4,
            borderColor: '#1f8fbf',
            fillerColor: 'rgba(32, 224, 255, 0.18)',
            handleStyle: { color: '#20e0ff' },
            textStyle: { color: '#9ed2e2' }
          }
        ]
      : [
          {
            type: 'inside',
            xAxisIndex: 0,
            filterMode: 'filter',
            startValue: initialStart,
            endValue: lastPointTime,
            zoomOnMouseWheel: true,
            moveOnMouseWheel: false,
            moveOnMouseMove: true
          },
          {
            type: 'slider',
            xAxisIndex: 0,
            filterMode: 'filter',
            startValue: initialStart,
            endValue: lastPointTime,
            height: 22,
            bottom: 4,
            borderColor: '#1f8fbf',
            fillerColor: 'rgba(32, 224, 255, 0.18)',
            handleStyle: { color: '#20e0ff' },
            textStyle: { color: '#9ed2e2' }
          }
        ]
    detailChart.setOption({
      backgroundColor: 'transparent',
      animation: false,
      color: activeMetric.value === 'vibration' ? ['#4b8dff', '#55d37a', '#ff8552'] : ['#20e0ff'],
      grid: { top: activeMetric.value === 'vibration' ? 42 : 24, right: 24, bottom: 56, left: 56 },
      tooltip: { trigger: 'axis', backgroundColor: 'rgba(4, 18, 31, 0.94)', borderColor: '#20e0ff', textStyle: { color: '#dff7ff' } },
      legend: activeMetric.value === 'vibration'
        ? { top: 8, right: 16, data: ['X 轴', 'Y 轴', 'Z 轴'], textStyle: { color: '#9ed2e2' } }
        : undefined,
      dataZoom,
      xAxis: {
        type: 'time',
        min: firstPointTime,
        max: lastPointTime,
        axisLine: { lineStyle: { color: '#23647d' } },
        axisLabel: {
          color: '#9ed2e2',
          formatter: (value: number) => new Date(value).toLocaleTimeString('zh-CN', { hour12: false })
        }
      },
      yAxis: {
        type: 'value',
        name: config.unit,
        nameTextStyle: { color: '#9ed2e2' },
        splitLine: { lineStyle: { color: 'rgba(82, 170, 201, 0.14)' } },
        axisLabel: { color: '#9ed2e2' }
      },
      series: activeMetric.value === 'vibration'
        ? [
            { name: 'X 轴', type: 'line', smooth: true, symbol: 'circle', symbolSize: 6, data: axisPoints.x },
            { name: 'Y 轴', type: 'line', smooth: true, symbol: 'circle', symbolSize: 6, data: axisPoints.y },
            { name: 'Z 轴', type: 'line', smooth: true, symbol: 'circle', symbolSize: 6, data: axisPoints.z }
          ]
        : [
            {
              name: config.title,
              type: 'line',
              smooth: true,
              symbol: 'circle',
              symbolSize: 7,
              data: totalPoints
            }
          ]
    })
    detailZoomInitialized = true
    requestAnimationFrame(() => detailChart?.resize())
  })
}


let ws: WebSocket | undefined
function refreshClearedHistory() {
  historyRevision.value++
  firstDeviceSpectrumHistory.value = []
  selectedSpectrumHistory.value = []
  telemetry.value = []
  detailTelemetry.value = []
  audioCaptures.value = []
  alarms.value = []
  firstDeviceAlarms.value = []
  selectedAlarm.value = null
  alarmWaveform.value = null
  vibrationCapture.value = null
  vibrationCapturing.value = false
  stopVibrationPolling()
  renderChart()
  renderDetailChart()
  renderAlarmWaveform()
  void loadTelemetry()
  void loadAudioCaptures()
  void refreshFirstDeviceAlarms()
  if (alarmPageOpen.value) void loadAlarms().catch(() => undefined)
}

function connectWs() {
  if (location.protocol === 'file:') return
  ws?.close()
  const proto = location.protocol === 'https:' ? 'wss' : 'ws'
  ws = new WebSocket(`${proto}://${location.host}/ws/devices/${currentDeviceId.value}`)
  ws.onmessage = (event) => {
    const msg = JSON.parse(event.data)
    if (msg.type === 'audio_spectrum' && msg.payload?.device_id === msg.device_id) {
      if (msg.device_id === defaultDeviceId) {
        firstDeviceSpectrumHistory.value = [...firstDeviceSpectrumHistory.value.slice(-63), msg.payload]
      } else if (msg.device_id === currentDeviceId.value) {
        selectedSpectrumHistory.value = [...selectedSpectrumHistory.value.slice(-63), msg.payload]
      }
    }
    if (msg.type === 'history_cleared') refreshClearedHistory()
    if (msg.type === 'telemetry' && msg.device_id === currentDeviceId.value) {
      telemetry.value = [...telemetry.value.slice(-299), msg.payload]
      if (activeMetric.value) {
        const cutoff = Date.now() - 24 * 60 * 60 * 1000
        detailTelemetry.value = [...detailTelemetry.value, msg.payload].filter((item) => Date.parse(item.server_ts) >= cutoff)
      }
      renderChart()
      renderDetailChart()
    }
    if (msg.type === 'status') {
      upsertDevice(msg.payload)
      if (msg.device_id === currentDeviceId.value && msg.diagnostics) diagnosticsUpdate.value = msg.diagnostics
    }
    if (msg.type === 'ota' && msg.payload?.request_id === otaJob.value?.request_id) {
      void applyOtaJob(msg.payload as OtaJob)
    }
    if (msg.type === 'audio' && msg.device_id === currentDeviceId.value) {
      const capture = msg.payload as AudioCapture
      audioCaptures.value = [capture, ...audioCaptures.value.filter((item) => item.capture_id !== capture.capture_id)]
      if (alarmPageOpen.value) void loadAlarms().catch(() => undefined)
    }
    if (msg.type === 'alarm') deviceAlarmRevision.value++
    if (msg.type === 'alarm' && msg.device_id === currentDeviceId.value) {
      void refreshFirstDeviceAlarms()
      if (alarmPageOpen.value) void loadAlarms().catch(() => undefined)
    }
  }
}

function onFileChange(event: Event) {
  selectedFile.value = (event.target as HTMLInputElement).files?.[0] ?? null
}

async function uploadFirmware() {
  if (!selectedFile.value) return
  const version = normalizeOtaVersion(firmwareVersion.value)
  if (!version) {
    ElMessage.error('目标版本必须严格使用 v1.4.0 格式')
    return
  }
  firmwareVersion.value = version
  if (dataMode.value === 'local' || location.protocol === 'file:') {
    const firmware: Firmware = {
      id: Math.max(0, ...firmwares.value.map((item) => item.id)) + 1,
      version,
      target: firmwareTarget.value,
      size: selectedFile.value.size,
      sha256: 'local-file-preview',
      uploaded_at: new Date().toISOString()
    }
    firmwares.value = [firmware, ...firmwares.value]
    selectedFirmwareId.value = firmware.id
    ElMessage.success('已加入本地 OTA 演示列表')
    return
  }
  const data = new FormData()
  data.append('file', selectedFile.value)
  data.append('version', version)
  data.append('target', firmwareTarget.value)
  const resp = await fetch('/api/firmware', { method: 'POST', body: data })
  if (!resp.ok) throw new Error(await resp.text())
  const firmware = await resp.json() as Firmware
  ElMessage.success('固件已上传并计算 SHA-256')
  await loadFirmwares()
  selectedFirmwareId.value = firmware.id
}

function normalizeOtaVersion(value: string): string | null {
  if (!/^v\d+\.\d+\.\d+$/.test(value)) return null
  const numbers = value.slice(1).split('.').map(Number)
  if (numbers.some((part) => part < 0 || part > 255)) return null
  return value
}

const otaVersionValid = computed(() => normalizeOtaVersion(firmwareVersion.value) !== null)
const selectedFirmwareVersionValid = computed(() => {
  const firmware = firmwares.value.find((item) => item.id === selectedFirmwareId.value)
  return normalizeOtaVersion(firmware?.version || '') !== null
})

function runningVersionTriplet(value: string | null | undefined): string | null {
  const match = String(value || '').match(/^v?(\d+)\.(\d+)\.(\d+)(?:\.\d+)?$/)
  return match ? `v${Number(match[1])}.${Number(match[2])}.${Number(match[3])}` : null
}

async function confirmRepeatedUpgrade(targetVersion: string): Promise<boolean> {
  if (runningVersionTriplet(currentDevice.value?.firmware_version) !== targetVersion) return true
  try {
    await ElMessageBox.confirm(
      `设备当前运行版本也是 ${targetVersion}，是否仍要重复升级？`,
      '目标版本与当前版本相同',
      { type: 'warning', confirmButtonText: '确认重复升级', cancelButtonText: '取消' }
    )
    return true
  } catch {
    return false
  }
}

function stopOtaPolling() {
  if (otaPollTimer != null) window.clearInterval(otaPollTimer)
  otaPollTimer = undefined
}

async function applyOtaJob(job: OtaJob) {
  otaJob.value = job

  if (job.phase === 'READY' && !otaInstallRequested.value) {
    otaInstallRequested.value = true
    try {
      const result = await apiPost<OtaJobResponse>(
        `/api/devices/${currentDeviceId.value}/ota/jobs/${job.request_id}/install`,
        {}
      )
      otaJob.value = result.job
      if (!result.accepted) throw new Error(result.message || '设备未接受安装请求')
    } catch (error) {
      otaJob.value = {
        ...job,
        phase: 'FAILED',
        message: error instanceof Error ? error.message : '安装请求失败'
      }
    }
  }

  if (otaFailed.value) {
    stopOtaPolling()
    return
  }
  if (otaSucceeded.value) {
    stopOtaPolling()
    if (!otaSuccessNotified.value) {
      otaSuccessNotified.value = true
      await loadDevices().catch(() => undefined)
      void ElMessageBox.alert(
        `${currentDeviceId.value} 已完成固件写入、重启和启动确认。`,
        'OTA 升级成功',
        { type: 'success', confirmButtonText: '确定' }
      )
    }
  }
}

async function pollOtaJob() {
  const requestId = otaJob.value?.request_id
  if (!requestId || otaPollBusy || otaTerminal.value) return
  otaPollBusy = true
  try {
    const job = await apiGet<OtaJob>(`/api/devices/${currentDeviceId.value}/ota/jobs/${requestId}`)
    await applyOtaJob(job)
  } catch (error) {
    // 短暂网络中断由下一次轮询恢复，不把一次请求失败误判成设备升级失败。
    console.warn('OTA progress polling failed', error)
  } finally {
    otaPollBusy = false
  }
}

async function resumeActiveOta(): Promise<boolean> {
  if (dataMode.value !== 'live') return false
  const jobs = await apiGet<OtaJob[]>(`/api/devices/${currentDeviceId.value}/ota/jobs?limit=20`)
  const active = jobs.find((job) => !['SUCCESS', 'FAILED', 'CANCELLED'].includes(job.phase))
  if (!active) return false
  const firmware = firmwares.value.find((item) => item.id === active.firmware_id)
  otaTargetVersion.value = firmware?.version || '--'
  otaInstallRequested.value = ['INSTALLING', 'WAITING_CONFIRM'].includes(active.phase)
  otaSuccessNotified.value = false
  otaDialogVisible.value = true
  await applyOtaJob(active)
  stopOtaPolling()
  if (!otaTerminal.value) otaPollTimer = window.setInterval(() => void pollOtaJob(), 1000)
  return true
}

async function startOta() {
  if (firmwareVersion.value !== '' && !otaVersionValid.value) {
    ElMessage.error('目标版本必须严格使用 v1.4.0 格式')
    return
  }
  if (dataMode.value === 'local' || location.protocol === 'file:') {
    ElMessage.warning('本地演示模式不能执行实机 OTA')
    return
  }
  const firmware = firmwares.value.find((item) => item.id === selectedFirmwareId.value)
  const version = normalizeOtaVersion(firmware?.version || firmwareVersion.value)
  if (!firmware || !version) {
    ElMessage.error('请选择已关联有效目标版本（例如 v1.4.0）的 BIN 固件')
    return
  }
  if (!await confirmRepeatedUpgrade(version)) return

  try {
    if (await resumeActiveOta()) {
      ElMessage.info('设备已有升级任务，已恢复显示当前进度')
      return
    }
  } catch (error) {
    ElMessage.error(error instanceof Error ? error.message : '无法检查设备升级状态')
    return
  }

  stopOtaPolling()
  otaStarting.value = true
  otaDialogVisible.value = true
  otaJob.value = null
  otaTargetVersion.value = version
  otaInstallRequested.value = false
  otaSuccessNotified.value = false

  try {
    const result = await apiPost<OtaJobResponse>(`/api/devices/${currentDeviceId.value}/ota/jobs`, {
      firmware_id: firmware.id,
      version,
      chunk_size: 256
    })
    await applyOtaJob(result.job)
    if (!otaTerminal.value) {
      otaPollTimer = window.setInterval(() => void pollOtaJob(), 1000)
    }
  } catch (error) {
    if (error instanceof Error && error.message.includes('已有活动 OTA 作业')) {
      try {
        if (await resumeActiveOta()) return
      } catch (resumeError) {
        console.warn('OTA resume failed', resumeError)
      }
    }
    otaJob.value = {
      request_id: '',
      device_id: currentDeviceId.value,
      firmware_id: firmware.id,
      phase: 'FAILED',
      stage: 'WAITING_DEVICE',
      message: error instanceof Error ? error.message : '无法创建 OTA 升级任务',
      received_bytes: 0,
      total_bytes: firmware.size,
      error_code: 'CREATE_FAILED'
    }
  } finally {
    otaStarting.value = false
  }
}

watch(currentDeviceId, () => {
  selectedSpectrumHistory.value = []
  renderChart()
})
watch(trendView, () => renderChart())
watch(() => firstDevice.value?.uptime_ms, (current, previous) => {
  if (current != null && previous != null && current < previous) firstDeviceSpectrumHistory.value = []
})
watch(() => currentDevice.value?.uptime_ms, (current, previous) => {
  if (current != null && previous != null && current < previous) {
    selectedSpectrumHistory.value = []
    audioThresholdChartDbfs.value = DEFAULT_AUDIO_THRESHOLD_DBFS
    audioThresholdStatus.value = '设备已重启，运行阈值恢复上电默认 -40 dBFS'
    renderChart()
  }
})

onMounted(async () => {
  sceneResizeObserver = new ResizeObserver(updateFirstDeviceAnchor)
  if (scenePanelEl.value) sceneResizeObserver.observe(scenePanelEl.value)
  updateFirstDeviceAnchor()
  updateClock()
  setInterval(updateClock, 1000)
  void refreshFirstDeviceAlarms()
  firstDeviceAlarmTimer = window.setInterval(() => void refreshFirstDeviceAlarms(), 5000)
  await Promise.all([loadHealth(), loadDevices(), loadFirmwares()])
  await resumeActiveOta().catch((error) => console.warn('OTA state recovery failed', error))
  await loadAudioCaptures().catch(() => undefined)
  await loadTelemetry().catch(() => undefined)
  connectWs()
  window.addEventListener('resize', () => {
    chart?.resize()
    detailChart?.resize()
    alarmWaveformChart?.resize()
  })
  setInterval(loadHealth, 3000)
  setInterval(loadDevices, 3000)
  setInterval(() => {
    renderChart()
    renderDetailChart()
    if (alarmPageOpen.value) void loadAlarms().catch(() => undefined)
  }, 3000)
})

onBeforeUnmount(() => {
  firstDeviceAlarmDisposed = true
  window.clearInterval(firstDeviceAlarmTimer)
  sceneResizeObserver?.disconnect()
  stopOtaPolling()
  stopVibrationPolling()
  ws?.close()
  chart?.dispose()
  detailChart?.dispose()
  alarmWaveformChart?.dispose()
})
</script>
