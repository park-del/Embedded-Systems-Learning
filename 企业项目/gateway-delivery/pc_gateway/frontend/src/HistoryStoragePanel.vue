<template>
  <section class="history-storage" aria-label="服务器历史存储">
    <div class="storage-heading"><span>服务器历史存储</span><strong>{{ stats ? storageBytes(stats.used_bytes) : '--' }} / {{ stats ? storageBytes(stats.reference_bytes) : '--' }}</strong></div>
    <div class="storage-track" role="progressbar" aria-label="历史存储预警容量占用" aria-valuemin="0" aria-valuemax="100" :aria-valuenow="level?.width" :aria-valuetext="level ? `${level.percent.toFixed(1)}%` : '无法获取存储占用'">
      <i v-if="level" :style="{ width: `${level.width}%`, backgroundColor: level.color }"></i>
    </div>
    <div class="storage-state" :style="{ color: level?.color }"><span>{{ level?.label ?? '暂无法获取存储信息' }}</span><span>{{ level ? `${level.percent.toFixed(1)}%` : '--' }}</span></div>
    <div class="storage-footer">
      <small title="包含共享 SQLite 数据库、WAL、PCM/WAV 和待删除隔离文件；不包含固件。占用不等于可释放空间，参考容量不限制上传。">含共享数据库</small>
      <el-button class="clear-history-button" type="danger" plain :loading="clearing" :disabled="confirming || clearing" @click="confirmClear"><Trash2 v-if="!clearing" :size="14" aria-hidden="true" />{{ clearing ? '正在清理历史数据…' : '清空历史数据' }}</el-button>
    </div>
  </section>
</template>

<script setup lang="ts">
import { computed, h, onBeforeUnmount, onMounted, ref } from 'vue'
import { ElMessage, ElMessageBox } from 'element-plus'
import { Trash2 } from 'lucide-vue-next'
import { apiGet } from './api'
import { storageBytes, storageLevel } from './historyStorage'

interface StorageStats {
  used_bytes: number
  reference_bytes: number
  audio_files: number
  audio_bytes: number
  records: Record<string, number>
  admin_enabled: boolean
}
const emit = defineEmits<{ cleared: [] }>()
const stats = ref<StorageStats | null>(null)
const clearing = ref(false)
const confirming = ref(false)
const level = computed(() => stats.value ? storageLevel(stats.value.used_bytes, stats.value.reference_bytes) : null)
let timer: number | undefined
let disposed = false
let loading = false

async function refresh(preserveOnFailure = false) {
  if (loading) return
  loading = true
  try {
    const value = await apiGet<StorageStats>('/api/storage/stats')
    if (!disposed) stats.value = value
  } catch {
    if (!disposed && !preserveOnFailure) stats.value = null
  } finally { loading = false }
}

async function confirmClear() {
  if (clearing.value || confirming.value) return
  confirming.value = true
  let token = ''
  try {
    const response = await ElMessageBox.prompt(h('div', { class: 'history-confirm-content' }, [
      h('p', '此操作将永久删除服务器中已保存的：'),
      h('ul', ['温湿度历史记录', '振动历史数据', '水音历史记录及 PCM/WAV 音频文件', '故障日志与历史告警', '其他已经持久化的监测历史数据'].map(text => h('li', text))),
      h('p', '删除后无法通过平台恢复，但不会影响设备连接、MQTT 通信和后续新数据上传。'),
      h('p', '设备配置、固件和 OTA 记录保留；正在采集或升级时暂不允许清理。'),
      stats.value ? h('p', `当前历史记录 ${Object.values(stats.value.records).reduce((sum, count) => sum + count, 0)} 条，音频文件 ${stats.value.audio_files} 个；文件占用 ${storageBytes(stats.value.audio_bytes)}。实际回收空间以清理结果为准。`) : null,
      stats.value && !stats.value.admin_enabled ? h('p', { style: { color: '#f16a6a' } }, '服务器管理员密码未配置，当前无法执行清理。') : null,
      h('p', '管理员密码')
    ]), '确认清空服务器历史数据？', {
      confirmButtonText: '确认永久清空', cancelButtonText: '取消',
      confirmButtonClass: 'el-button--danger', type: 'warning', inputType: 'password',
      inputPlaceholder: '输入服务器管理员密码', inputValidator: value => value.length >= 6 || '请输入至少 6 个字符的管理员密码',
      closeOnPressEscape: true, closeOnClickModal: false, distinguishCancelAndClose: true
    })
    token = response.value
  } catch {
    return
  } finally { confirming.value = false }
  clearing.value = true
  try {
    const response = await fetch('/api/storage/clear-history', {
      method: 'POST', headers: { 'Content-Type': 'application/json', Authorization: `Bearer ${token}` },
      body: JSON.stringify({ confirm: 'CLEAR_SERVER_HISTORY' })
    })
    const result = await response.json()
    if (result.committed) emit('cleared')
    if (!response.ok || result.status !== 'success') {
      throw new Error(result.errors?.join('；') || result.detail || '历史清理失败')
    }
    ElMessage.success('历史数据已清空，可以继续接收新数据')
    await refresh(true)
  } catch (error) {
    ElMessage.error(error instanceof Error ? error.message : '历史清理请求失败')
  } finally {
    token = ''
    clearing.value = false
  }
}
onMounted(() => {
  void refresh()
  timer = window.setInterval(() => { if (!clearing.value && !confirming.value) void refresh() }, 15000)
})
onBeforeUnmount(() => { disposed = true; window.clearInterval(timer) })
</script>

<style scoped>
.history-storage { width: 100%; padding: 14px 0 0; border-top: 1px solid #184453; margin-top: 18px; }
.storage-heading, .storage-state, .storage-footer { display: flex; justify-content: space-between; align-items: center; gap: 8px; flex-wrap: wrap; }
.storage-heading { font-size: 12px; color: #ccecf5; }
.storage-heading strong { font-size: 12px; font-weight: 500; font-variant-numeric: tabular-nums; }
.storage-track { height: 7px; background: #183441; border-radius: 4px; overflow: hidden; margin: 10px 0 8px; }
.storage-track i { display: block; height: 100%; border-radius: inherit; transition: width 250ms ease-out, background-color 250ms ease-out; }
.storage-state { color: #8ebdcd; font-size: 11px; }
.storage-footer { margin-top: 12px; }
small { color: #719cab; font-size: 10px; }
.clear-history-button { margin-left: auto; --el-button-text-color: #f16a6a; --el-button-bg-color: rgba(35, 16, 25, 0.4); --el-button-border-color: #a84450; --el-button-hover-text-color: #ffb2b2; --el-button-hover-bg-color: #40202c; --el-button-hover-border-color: #f16a6a; transition: box-shadow 190ms ease-out, background-color 190ms ease-out; }
.clear-history-button:not(:disabled):hover { cursor: pointer; box-shadow: 0 0 12px #f16a6a30; }
.clear-history-button :deep(.el-button__text), .clear-history-button :deep(span) { display: inline-flex; gap: 6px; align-items: center; }
</style>
