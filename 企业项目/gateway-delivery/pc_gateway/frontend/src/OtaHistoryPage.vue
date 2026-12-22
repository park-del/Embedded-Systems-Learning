<template>
  <section class="detail-page ota-history-page" aria-label="OTA 升级记录">
    <div class="ota-history-shell">
      <header>
        <div><h2>OTA 升级记录</h2><span class="muted">{{ deviceId }}</span></div>
        <div class="history-actions">
          <el-button :icon="Refresh" :loading="loading" title="刷新升级记录" aria-label="刷新升级记录" @click="load" />
          <el-button :icon="ArrowLeft" @click="$emit('close')">返回</el-button>
        </div>
      </header>
      <p v-if="error" class="history-error" role="alert">{{ error }}</p>
      <div class="history-toolbar">
        <span>最近 {{ jobs.length }} 条记录</span>
        <label>升级结果
          <select v-model="filter" @change="page = 1">
            <option value="all">全部</option><option value="SUCCESS">成功</option>
            <option value="FAILED">失败</option><option value="ongoing">未完成</option>
            <option value="CANCELLED">已取消</option>
          </select>
        </label>
      </div>
      <div class="history-scroll" :aria-busy="loading">
        <table>
          <thead><tr><th>发起时间 / 任务编号</th><th>目标版本</th><th>升级结果</th><th>固件传输进度</th><th>更新时间</th><th>结果详情</th></tr></thead>
          <tbody>
            <tr v-for="job in visibleJobs" :key="job.request_id">
              <td>{{ date(job.created_at) }}<small>{{ job.request_id }}</small></td>
              <td>{{ versions[job.firmware_id] || '--' }}</td>
              <td><strong :class="['job-status', statusClass(job)]">{{ status(job) }}</strong></td>
              <td>
                <div class="transfer-progress"><progress :value="percent(job)" max="100" :aria-label="`${job.request_id} 固件传输进度`"></progress><span>{{ percent(job) }}%</span></div>
                <small>{{ bytes(job.received_bytes) }} / {{ bytes(job.total_bytes) }}</small>
              </td>
              <td>{{ date(job.updated_at) }}</td>
              <td class="job-message">{{ job.message || '--' }}
                <small v-if="job.error_code && String(job.error_code) !== '0'">错误码：{{ job.error_code }}</small>
                <small v-if="job.confirmed_at">启动确认：{{ date(job.confirmed_at) }}</small>
              </td>
            </tr>
            <tr v-if="!visibleJobs.length"><td colspan="6" class="history-empty">{{ loading ? '正在读取升级记录…' : error ? '升级记录暂不可用' : '暂无升级记录' }}</td></tr>
          </tbody>
        </table>
      </div>
      <footer>
        <span>共 {{ filteredJobs.length }} 条</span>
        <el-pagination v-model:current-page="page" :page-size="pageSize" :total="filteredJobs.length" :pager-count="5" layout="prev, pager, next" />
      </footer>
    </div>
  </section>
</template>

<script setup lang="ts">
import { computed, onBeforeUnmount, onMounted, ref, watch } from 'vue'
import { ArrowLeft, Refresh } from '@element-plus/icons-vue'
import { apiGet, type Firmware } from './api'

interface HistoryJob {
  request_id: string
  firmware_id: number
  phase: string
  message: string
  received_bytes: number
  total_bytes: number
  error_code: string | number
  paused: number
  created_at: string
  updated_at: string
  confirmed_at: string | null
}
const props = defineProps<{ deviceId: string }>()
defineEmits<{ close: [] }>()
const jobs = ref<HistoryJob[]>([])
const versions = ref<Record<number, string>>({})
const loading = ref(false)
const error = ref('')
const filter = ref('all')
const page = ref(1)
const pageSize = 10
let timer: number | undefined
let revision = 0
const terminal = ['SUCCESS', 'FAILED', 'CANCELLED']
const labels: Record<string, string> = {
  PENDING: '等待下发', STARTING: '建立会话', TRANSFERRING: '传输中', FINALIZING: '校验中',
  READY: '待安装', INSTALLING: '重启安装', WAITING_CONFIRM: '等待启动确认',
  SUCCESS: '升级成功', FAILED: '升级失败', CANCELLED: '已取消'
}
const filteredJobs = computed(() => jobs.value.filter((job) => filter.value === 'all'
  || (filter.value === 'ongoing' ? !terminal.includes(job.phase) : job.phase === filter.value)))
const visibleJobs = computed(() => filteredJobs.value.slice((page.value - 1) * pageSize, page.value * pageSize))

function status(job: HistoryJob) {
  return job.paused && !terminal.includes(job.phase) ? '已暂停' : labels[job.phase] || job.phase || '未知'
}
function statusClass(job: HistoryJob) {
  return job.phase === 'SUCCESS' ? 'success' : job.phase === 'FAILED' ? 'failed' : job.phase === 'CANCELLED' ? 'muted' : 'pending'
}
function percent(job: HistoryJob) {
  return job.total_bytes > 0 ? Math.min(100, Math.max(0, Math.round(job.received_bytes / job.total_bytes * 100))) : 0
}
function bytes(value: number) { return `${(value / 1024).toFixed(1)} KiB` }
function date(value: string) {
  return value && Number.isFinite(Date.parse(value)) ? new Date(value).toLocaleString('zh-CN', { hour12: false }) : '--'
}

async function load() {
  const request = ++revision
  loading.value = true
  try {
    const records = await apiGet<HistoryJob[]>(`/api/devices/${encodeURIComponent(props.deviceId)}/ota/jobs?limit=200`)
    if (request !== revision) return
    jobs.value = records
    page.value = Math.min(page.value, Math.max(1, Math.ceil(filteredJobs.value.length / pageSize)))
    error.value = ''
    try {
      const firmwares = await apiGet<Firmware[]>('/api/firmware')
      if (request !== revision) return
      versions.value = Object.fromEntries(firmwares.map((firmware) => [firmware.id, firmware.version]))
    } catch {
      if (request === revision) error.value = '固件版本信息加载失败，升级记录仍可查看。'
    }
  } catch {
    if (request === revision) error.value = '升级记录刷新失败，请稍后重试。已有记录为上次读取结果。'
  } finally {
    if (request === revision) loading.value = false
  }
}
watch(() => props.deviceId, () => {
  jobs.value = []
  page.value = 1
  void load()
})
onMounted(() => {
  void load()
  timer = window.setInterval(() => { if (!loading.value) void load() }, 5000)
})
onBeforeUnmount(() => {
  revision++
  window.clearInterval(timer)
})
</script>

<style scoped>
.ota-history-page { overflow: auto; background: #03121b; }
.ota-history-shell { max-width: 1600px; margin: 0 auto; color: #e5f6fc; }
header, .history-toolbar, footer { display: flex; align-items: center; justify-content: space-between; gap: 16px; flex-wrap: wrap; }
header { padding-bottom: 24px; }
h2 { margin: 0 0 8px; font-size: 24px; }
.history-actions { display: flex; }
.muted, small, .history-toolbar, footer { color: #8ebdcd; }
.history-toolbar { padding: 12px 0; font-size: 13px; }
label { display: flex; align-items: center; gap: 10px; }
select { background: #062330; border: 1px solid #276074; color: #e5f6fc; padding: 7px 10px; border-radius: 4px; }
.history-scroll { overflow-x: auto; border-top: 1px solid #184453; }
table { width: 100%; min-width: 1040px; border-collapse: collapse; }
th, td { text-align: left; padding: 18px 14px; border-bottom: 1px solid #173744; font-size: 13px; }
th { background: #061e2a; color: #8ebdcd; font-weight: 500; white-space: nowrap; }
tbody tr { cursor: default; }
td { vertical-align: top; }
small { display: block; margin-top: 6px; font-size: 11px; }
.job-message { max-width: 340px; overflow-wrap: anywhere; line-height: 1.6; }
.job-status { white-space: nowrap; font-weight: 500; }
.success { color: #30e5ad; }
.failed, .history-error { color: #ff8058; }
.pending { color: #ffd16b; }
.transfer-progress { display: flex; align-items: center; gap: 8px; min-width: 130px; }
progress { width: 80px; height: 6px; accent-color: #28c9ef; }
progress::-webkit-progress-bar { background: #163644; border-radius: 3px; }
progress::-webkit-progress-value { background: #28c9ef; border-radius: 3px; }
.transfer-progress span { min-width: 34px; font-variant-numeric: tabular-nums; }
.history-empty { padding: 50px 16px; text-align: center; color: #8ebdcd; }
footer { padding: 18px 0; font-size: 13px; }
@media (max-width: 600px) {
  .ota-history-page { padding: 18px 12px; }
  h2 { font-size: 20px; }
}
</style>
