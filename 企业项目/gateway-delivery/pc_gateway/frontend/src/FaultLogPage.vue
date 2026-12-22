<template>
  <section class="detail-page fault-page" aria-label="故障日志">
    <div class="fault-shell">
      <header class="fault-header">
        <div><h2>故障日志</h2><span>{{ deviceId }} <i :class="fresh ? 'fresh' : 'old'">{{ fresh ? '实时指标' : '最近留存指标' }}</i></span></div>
        <div class="fault-actions">
          <span class="updated">{{ diagnostics?.received_at ? `更新于 ${formatDate(diagnostics.received_at)}` : '尚未收到设备诊断' }}</span>
          <el-button :icon="Refresh" :loading="loading" title="刷新日志" aria-label="刷新日志" @click="load" />
          <el-button :icon="ArrowLeft" @click="$emit('close')">返回</el-button>
        </div>
      </header>

      <p v-if="error" class="fault-error" role="alert">{{ error }}</p>
      <section class="fault-metrics" aria-label="设备诊断指标">
        <article><span>复位原因</span><strong class="reset-text">{{ diagnostics?.reset_labels?.join('、') || '--' }}</strong><small>{{ diagnostics?.reset_reason != null ? hex(diagnostics.reset_reason) : '--' }}</small></article>
        <article><span>离线区剩余可写容量</span><strong>{{ diagnostics?.storage_ready ? bytes(diagnostics.offline_free_bytes) : '--' }}</strong><small>{{ diagnostics?.storage_ready ? `记录槽总量 ${bytes(diagnostics.offline_capacity_bytes)}` : '存储尚未就绪' }}</small></article>
        <article><span>未确认记录</span><strong>{{ number(diagnostics?.offline_records) }}</strong><small>条</small></article>
        <article><span>未确认覆盖数</span><strong :class="diagnostics?.offline_overwritten ? 'warning' : ''">{{ number(diagnostics?.offline_overwritten) }}</strong><small>条 · 累计留存</small></article>
      </section>

      <section class="fault-resources" aria-label="任务栈和队列">
        <div class="resource-heading"><h3>任务栈最小余量</h3><span>{{ diagnostics?.stack_warning_words != null ? `警告 ≤ ${diagnostics.stack_warning_words * 4} B · 错误 ≤ ${diagnostics.stack_critical_words! * 4} B` : '尚未收到栈水位' }}</span></div>
        <div class="stack-grid">
          <div v-for="(task, index) in tasks" :key="task.name" class="stack-item" :class="stackClass(index)">
            <div><span>{{ task.name }}</span><strong>{{ stackBytes(index) }}</strong></div>
            <meter :value="diagnostics?.stack_min_words?.[index] ?? 0" :max="task.words" :title="`${task.name} 栈总量 ${task.words * 4} B`" />
          </div>
        </div>
        <dl class="resource-counters">
          <div><dt>日志队列峰值 / 丢弃</dt><dd>{{ number(diagnostics?.log_queue_peak) }} / {{ number(diagnostics?.log_drops) }}</dd></div>
          <div><dt>传感器队列峰值 / 丢弃</dt><dd>{{ number(diagnostics?.sensor_queue_peak) }} / {{ number(diagnostics?.sensor_drops) }}</dd></div>
          <div><dt>音频池峰值 / 分配失败</dt><dd>{{ number(diagnostics?.audio_pool_peak) }} / {{ number(diagnostics?.audio_pool_failures) }}</dd></div>
          <div><dt>音频队列丢弃</dt><dd>{{ number(diagnostics?.audio_queue_drops) }}</dd></div>
          <div><dt>故障日志丢弃</dt><dd>{{ number(diagnostics?.fault_log_drops) }}</dd></div>
          <div><dt>任务失联掩码</dt><dd :class="diagnostics?.stale_mask ? 'warning' : ''">{{ diagnostics?.stale_mask != null ? hex(diagnostics.stale_mask) : '--' }}</dd></div>
        </dl>
      </section>

      <section class="fault-records" aria-label="持久化故障记录">
        <div class="fault-toolbar">
          <h3>持久化记录 <small>{{ total }} 条</small></h3>
          <label>级别
            <select v-model="severity" @change="resetPage"><option value="">全部级别</option><option value="1">信息</option><option value="2">警告</option><option value="3">错误</option></select>
          </label>
          <label>每页
            <select v-model.number="pageSize" @change="resetPage"><option :value="10">10 条</option><option :value="20">20 条</option><option :value="50">50 条</option></select>
          </label>
        </div>
        <div class="fault-table-scroll" :aria-busy="loading">
          <table class="fault-table">
            <thead><tr><th>记录号</th><th>接收时间</th><th>设备运行时间</th><th>级别</th><th>事件</th><th>内容 / 复位原因</th></tr></thead>
            <tbody>
              <tr v-for="item in records" :key="item.record_id">
                <td>#{{ item.record_id }}</td><td>{{ formatDate(item.received_at) }}</td><td>{{ uptime(item.device_uptime_ms) }}</td>
                <td><span :class="['severity', `level-${item.severity}`]">{{ levels[item.severity] || '未知' }}</span></td>
                <td>{{ item.event }}</td><td class="fault-message"><strong v-if="item.reset_labels.length">{{ item.reset_labels.join('、') }}</strong><span>{{ item.message }}</span></td>
              </tr>
              <tr v-if="!records.length"><td colspan="6" class="fault-empty">{{ loading ? '正在读取日志…' : severity ? '暂无该级别的故障日志' : '暂无已接收的故障日志' }}</td></tr>
            </tbody>
          </table>
        </div>
        <footer class="fault-pagination">
          <span>共 {{ total }} 条</span>
          <el-pagination v-model:current-page="page" :page-size="pageSize" :total="total" :pager-count="5" layout="prev, pager, next" @current-change="load" />
        </footer>
      </section>
    </div>
  </section>
</template>

<script setup lang="ts">
import { computed, onBeforeUnmount, onMounted, ref, watch } from 'vue'
import { ArrowLeft, Refresh } from '@element-plus/icons-vue'
import { apiGet } from './api'

interface Diagnostics {
  diagnostics_schema?: number
  received_at: string
  reset_reason?: number
  reset_labels: string[]
  offline_capacity_bytes?: number
  offline_free_bytes?: number
  offline_records?: number
  offline_overwritten?: number
  storage_ready?: number
  stack_warning_words?: number
  stack_critical_words?: number
  stack_min_words?: number[]
  log_queue_peak?: number
  log_drops?: number
  sensor_queue_peak?: number
  sensor_drops?: number
  audio_pool_peak?: number
  audio_pool_failures?: number
  audio_queue_drops?: number
  fault_log_drops?: number
  stale_mask?: number
}
interface FaultRecord {
  record_id: number
  received_at: string
  device_uptime_ms: number
  severity: number
  event: string
  message: string
  reset_labels: string[]
}
const props = defineProps<{ deviceId: string; online: boolean }>()
defineEmits<{ close: [] }>()
const diagnostics = ref<Diagnostics | null>(null)
const records = ref<FaultRecord[]>([])
const total = ref(0)
const page = ref(1)
const pageSize = ref(20)
const severity = ref('')
const loading = ref(false)
const error = ref('')
const now = ref(Date.now())
const levels: Record<number, string> = { 1: '信息', 2: '警告', 3: '错误' }
const tasks = [
  { name: 'Audio', words: 1024 }, { name: 'Supervisor', words: 512 },
  { name: 'Sensor', words: 1024 }, { name: 'EventRecorder', words: 768 },
  { name: 'Process', words: 1024 }, { name: 'Network', words: 1024 },
  { name: 'Storage', words: 768 }, { name: 'UiMonitor', words: 1024 }
]
const fresh = computed(() => props.online && diagnostics.value?.diagnostics_schema === 1 && now.value - Date.parse(diagnostics.value.received_at) < 30000)
let revision = 0
let timer: number | undefined
const number = (value?: number) => value == null ? '--' : value.toLocaleString()
const hex = (value: number) => `0x${value.toString(16).toUpperCase().padStart(2, '0')}`
const bytes = (value?: number) => value == null ? '--' : value < 1024 ? `${value} B` : value < 1048576 ? `${(value / 1024).toFixed(1)} KiB` : `${(value / 1048576).toFixed(2)} MiB`
const formatDate = (value: string) => new Date(value).toLocaleString()
function uptime(ms: number) {
  const seconds = Math.floor(ms / 1000)
  return `${Math.floor(seconds / 3600)}h ${Math.floor(seconds % 3600 / 60)}m ${seconds % 60}s`
}
function stackBytes(index: number) {
  const words = diagnostics.value?.stack_min_words?.[index]
  return words == null ? '--' : `${words * 4} B`
}
function stackClass(index: number) {
  const d = diagnostics.value
  const words = d?.stack_min_words?.[index]
  if (words == null || !d) return ''
  if (words <= (d.stack_critical_words ?? 64)) return 'critical'
  return words <= (d.stack_warning_words ?? 128) ? 'warning' : ''
}
async function load() {
  const request = ++revision
  const requestedPage = page.value
  loading.value = true
  try {
    const query = new URLSearchParams({ page: String(requestedPage), page_size: String(pageSize.value) })
    if (severity.value) query.set('severity', severity.value)
    const base = `/api/devices/${encodeURIComponent(props.deviceId)}`
    const [logs, snapshot] = await Promise.all([
      apiGet<{ items: FaultRecord[]; total: number }>(`${base}/faults?${query}`),
      apiGet<{ diagnostics: Diagnostics | null }>(`${base}/diagnostics`)
    ])
    if (request !== revision) return
    records.value = logs.items
    total.value = logs.total
    diagnostics.value = snapshot.diagnostics
    error.value = ''
    const maxPage = Math.max(1, Math.ceil(logs.total / pageSize.value))
    if (requestedPage > maxPage) { page.value = maxPage; void load() }
  } catch {
    if (request === revision) error.value = '日志读取失败，请检查后台服务后刷新。'
  } finally {
    if (request === revision) loading.value = false
  }
}
function resetPage() { page.value = 1; records.value = []; void load() }
watch(() => props.deviceId, () => { diagnostics.value = null; resetPage() })
onMounted(() => {
  void load()
  timer = window.setInterval(() => { now.value = Date.now(); if (!loading.value) void load() }, 5000)
})
onBeforeUnmount(() => { revision++; window.clearInterval(timer) })
</script>

<style scoped>
.fault-page { overflow: auto; background: #03121b; padding: 24px; }
.fault-shell { max-width: 1680px; margin: 0 auto; display: grid; gap: 20px; min-width: 0; }
.fault-shell > section { min-width: 0; }
.fault-header, .fault-actions, .fault-toolbar, .fault-pagination, .resource-heading { display: flex; align-items: center; gap: 14px; flex-wrap: wrap; }
.fault-header, .fault-pagination, .resource-heading { justify-content: space-between; }
h2, h3, p { margin: 0; }
h2 { font-size: 24px; margin-bottom: 7px; }
h3 { font-size: 14px; }
small, .updated, .resource-heading > span, .fault-header > div > span { color: #89b6c6; font-size: 12px; }
.fault-header i { font-style: normal; margin-left: 12px; }
.fresh { color: #43efa1; } .old { color: #ffbe65; }
.fault-metrics { display: grid; grid-template-columns: repeat(4, minmax(0, 1fr)); border-block: 1px solid #174253; }
.fault-metrics article { padding: 18px 16px; min-width: 0; }
.fault-metrics article + article { border-left: 1px solid #174253; }
.fault-metrics span { color: #89b6c6; font-size: 12px; }
.fault-metrics strong { display: block; font-size: 26px; line-height: 1.4; margin: 7px 0 3px; overflow-wrap: anywhere; }
.fault-metrics .reset-text { font-size: 19px; }
.fault-resources { border-bottom: 1px solid #174253; padding-bottom: 16px; }
.stack-grid { display: grid; grid-template-columns: repeat(8, minmax(0, 1fr)); gap: 20px; padding: 20px 0; }
.stack-item { min-width: 0; }
.stack-item > div { display: flex; flex-wrap: wrap; justify-content: space-between; gap: 5px; font-size: 12px; }
.stack-item span { color: #a7c4ce; }
.stack-item meter { display: block; width: 100%; height: 6px; margin-top: 9px; border: none; border-radius: 0; background: #17333f; }
.stack-item meter::-webkit-meter-bar { border: none; border-radius: 0; background: #17333f; }
.stack-item meter::-webkit-meter-optimum-value { background: #2fd5bc; }
.stack-item.warning meter::-webkit-meter-optimum-value { background: #ffbd61; }
.stack-item.critical meter::-webkit-meter-optimum-value { background: #ff6d62; }
.resource-counters { margin: 0; display: flex; flex-wrap: wrap; gap: 14px 30px; font-size: 12px; }
.resource-counters div { display: flex; gap: 12px; }
dt { color: #89b6c6; } dd { margin: 0; font-variant-numeric: tabular-nums; }
.warning, .level-2 { color: #ffbd61; } .critical, .level-3, .fault-error { color: #ff7269; }
.fault-toolbar { padding: 0 0 14px; }
.fault-toolbar h3 { margin-right: auto; }
.fault-toolbar h3 small { margin-left: 8px; }
.fault-toolbar label { font-size: 12px; color: #a7c4ce; display: flex; gap: 8px; align-items: center; }
.fault-toolbar select { background: #09232f; color: #dff7ff; border: 1px solid #296074; border-radius: 4px; padding: 6px 9px; min-width: 85px; }
.fault-table-scroll { overflow-x: auto; min-height: 180px; }
.fault-table { table-layout: fixed; width: 100%; min-width: 850px; border-collapse: collapse; font-size: 12px; }
.fault-table th, .fault-table td { text-align: left; padding: 12px 10px; border-bottom: 1px solid #17333f; vertical-align: top; }
.fault-table th { color: #89b6c6; font-weight: 500; }
.fault-table th:nth-child(1) { width: 80px; } .fault-table th:nth-child(2) { width: 176px; }
.fault-table th:nth-child(3) { width: 140px; } .fault-table th:nth-child(4) { width: 74px; }
.fault-table th:nth-child(5) { width: 126px; }
.fault-table tbody tr { cursor: default; }
.fault-message { overflow-wrap: anywhere; line-height: 1.7; }
.fault-message strong { display: block; font-weight: 500; color: #e4f3f8; }
.fault-message span { color: #a9c7d1; font-family: Consolas, monospace; }
.fault-table .fault-empty { text-align: center; padding: 60px 10px; color: #89b6c6; }
.severity { display: inline-block; padding-left: 9px; border-left: 2px solid currentColor; white-space: nowrap; }
.level-1 { color: #6fd4e7; }
.fault-pagination { padding-top: 16px; font-size: 12px; color: #89b6c6; }
.fault-pagination :deep(.el-pagination) { --el-pagination-bg-color: transparent; --el-pagination-text-color: #bcd8e3; --el-pagination-button-disabled-bg-color: transparent; --el-pagination-hover-color: #35d9ef; }
.fault-error { padding: 10px 0; font-size: 13px; }
@media (max-width: 1200px) { .stack-grid { grid-template-columns: repeat(4, minmax(0, 1fr)); } }
@media (max-width: 700px) {
  .fault-page { padding: 16px; } .fault-shell { gap: 16px; }
  .fault-metrics { grid-template-columns: repeat(2, minmax(0, 1fr)); }
  .fault-metrics article { padding: 12px 8px; } .fault-metrics article:nth-child(3) { border-left: 0; }
  .fault-metrics strong { font-size: 23px; } .fault-metrics .reset-text { font-size: 16px; }
  .fault-actions { width: 100%; } .updated { flex: 1; min-width: 140px; }
  .stack-grid { grid-template-columns: repeat(2, minmax(0, 1fr)); gap: 16px; }
  .fault-toolbar h3 { width: 100%; } .fault-pagination { gap: 6px; }
}
</style>
