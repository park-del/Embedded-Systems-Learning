<template>
  <section class="detail-page device-management-page" aria-label="设备管理">
    <div class="device-management-shell">
      <header>
        <h2>设备管理</h2>
        <el-button :icon="ArrowLeft" @click="$emit('close')">返回</el-button>
      </header>
      <div class="device-table-scroll">
        <table aria-label="设备列表">
          <thead><tr><th>设备名称</th><th>版本号</th><th>连接状态</th><th>告警状态（近 5 分钟）</th><th>最近报警时间</th><th>操作</th></tr></thead>
          <tbody>
            <tr v-for="row in rows" :key="row.id">
              <td class="device-name">{{ row.name }}</td>
              <td>{{ row.version }}</td>
              <td><span :class="['device-state', row.online ? 'healthy' : 'offline']"><i aria-hidden="true"></i>{{ row.online ? '在线' : '离线' }}</span></td>
              <td><span :class="['device-state', row.alarm == null ? 'unknown' : row.alarm ? 'warning' : 'healthy']"><i v-if="row.alarm != null" aria-hidden="true"></i>{{ row.alarm == null ? '--' : row.alarm ? '警报' : '正常' }}</span></td>
              <td class="alarm-time">{{ row.alarm ? new Date(row.alarm.received_at).toLocaleString('zh-CN', { hour12: false }) : '--' }}</td>
              <td><el-button type="danger" plain :loading="!!restarting[row.id]" :disabled="!row.online || !mqttConnected" @click="restartDevice(row.id)"><RotateCw :size="14" />重启设备</el-button></td>
            </tr>
          </tbody>
        </table>
      </div>
    </div>
  </section>
</template>

<script setup lang="ts">
import { computed, onBeforeUnmount, onMounted, ref, watch } from 'vue'
import { ArrowLeft } from '@element-plus/icons-vue'
import { RotateCw } from 'lucide-vue-next'
import { ElMessage, ElMessageBox } from 'element-plus'
import { apiGet, apiPost, type AlarmEvent, type Device } from './api'
import { recentThresholdAlarm } from './recentThresholdAlarm'

const props = defineProps<{ devices: Device[], onlineTimeoutMs: number, mqttConnected: boolean, alarmRevision: number }>()
defineEmits<{ close: [] }>()

// Display names do not change the deployed MQTT device identifiers.
const entries = [1, 2, 3].map((index) => ({ id: `F407_${index}`, name: `F047_${index}` }))
const alarmEvents = ref<Record<string, AlarmEvent[] | undefined>>({})
const restarting = ref<Record<string, boolean>>({})
const now = ref(Date.now())
let timer: number | undefined
let clock: number | undefined
let disposed = false
let loading = false
let refreshPending = false

const rows = computed(() => entries.map((entry) => {
  const device = props.devices.find((item) => item.id === entry.id && !item.mock)
  const online = Boolean(device?.online && device.last_seen && now.value - Date.parse(device.last_seen) <= props.onlineTimeoutMs)
  const version = device?.firmware_version
  return {
    ...entry,
    online,
    version: version ? (/^v/i.test(version) ? version : `v${version}`) : '--',
    alarm: alarmEvents.value[entry.id] ? recentThresholdAlarm(alarmEvents.value[entry.id]!, now.value, 5 * 60 * 1000) || (false as const) : null
  }
}))

async function refreshAlarms() {
  now.value = Date.now()
  if (loading) { refreshPending = true; return }
  loading = true
  try {
    for (const entry of entries) {
      if (disposed) return
      if (!props.devices.some((device) => device.id === entry.id && !device.mock)) {
        alarmEvents.value[entry.id] = undefined
        continue
      }
      try {
        const events = await apiGet<AlarmEvent[]>(`/api/devices/${entry.id}/alarms?limit=500`)
        if (disposed) return
        alarmEvents.value[entry.id] = events
      } catch {
        if (!disposed) alarmEvents.value[entry.id] = undefined
      }
    }
  } finally {
    loading = false
    if (refreshPending && !disposed) { refreshPending = false; void refreshAlarms() }
  }
}

async function restartDevice(id: string) {
  if (restarting.value[id] || !props.mqttConnected || !rows.value.find(row => row.id === id)?.online) return
  restarting.value[id] = true
  try {
    try {
      await ElMessageBox.confirm(`确认重启设备 ${id}？正在进行的采集或升级可能被中断，设备将短暂离线。`, '确认重启设备', {
        confirmButtonText: '确认重启', cancelButtonText: '取消', type: 'warning', confirmButtonClass: 'el-button--danger'
      })
    } catch { return }
    if (disposed) return
    if (!props.mqttConnected || !rows.value.find(row => row.id === id)?.online) throw new Error('设备或 MQTT 已离线，未发送重启命令')
    const result = await apiPost<{ published: boolean }>(`/api/devices/${id}/control`, { action: 'reset', target: 'all' })
    if (!result.published) throw new Error('重启命令未发布')
    ElMessage.success('重启命令已下发，请等待设备重新上线；尚未确认重启完成')
  } catch (error) {
    ElMessage.error(error instanceof Error ? error.message : String(error))
  } finally { restarting.value[id] = false }
}

watch(() => props.alarmRevision, () => void refreshAlarms())
onMounted(() => {
  void refreshAlarms()
  timer = window.setInterval(() => void refreshAlarms(), 3000)
  clock = window.setInterval(() => { now.value = Date.now() }, 1000)
})
onBeforeUnmount(() => {
  disposed = true
  window.clearInterval(timer)
  window.clearInterval(clock)
})
</script>

<style scoped>
.device-management-page { overflow: auto; background: #03121b; }
.device-management-shell { max-width: 1440px; margin: 0 auto; color: #e5f6fc; }
header { display: flex; align-items: center; justify-content: space-between; gap: 16px; padding-bottom: 22px; }
h2 { margin: 0; font-size: 24px; }
.device-table-scroll { overflow-x: auto; border-top: 1px solid #184453; }
table { width: 100%; min-width: 960px; border-collapse: collapse; table-layout: fixed; }
.alarm-time { font-size: 13px; overflow-wrap: anywhere; }
.el-button svg { margin-right: 6px; }
th, td { padding: 22px 24px; text-align: left; border-bottom: 1px solid #173744; font-size: 15px; }
th { color: #8ebdcd; font-size: 13px; font-weight: 500; background: #061e2a; }
tbody tr { cursor: default; }
.device-name { font-weight: 600; }
.device-state { display: inline-flex; align-items: center; gap: 8px; white-space: nowrap; }
.device-state i { width: 7px; height: 7px; border-radius: 50%; background: currentColor; }
.healthy { color: #30e5ad; }
.offline, .warning { color: #ff8058; }
.unknown { color: #8ebdcd; }
@media (max-width: 600px) {
  .device-management-page { padding: 18px 12px; }
  th, td { padding: 18px 12px; }
  h2 { font-size: 20px; }
}
</style>
