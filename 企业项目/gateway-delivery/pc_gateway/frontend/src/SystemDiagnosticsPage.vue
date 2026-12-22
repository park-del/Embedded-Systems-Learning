<template>
  <section class="detail-page diagnostics-page">
    <header><h2>FreeRTOS 系统诊断</h2><el-button @click="$emit('close')">返回</el-button></header>
    <p>{{ deviceId }} · {{ !online ? '设备离线' : fresh ? '快照有效' : '数据已过期或尚未收到' }} · {{ snapshot?.received_at ?? '--' }}</p>
    <p v-if="error" role="alert">{{ error }}</p>
    <div class="metrics">
      <article><small>CPU 使用率</small><strong>{{ online && cpu != null ? `${cpu}%` : '--' }}</strong></article>
      <article><small>运行时间</small><strong>{{ value('uptime_ms') }} ms</strong></article>
      <article><small>已监测业务任务</small><strong>{{ snapshot?.stack_min_words?.length ?? '--' }}</strong></article>
      <article><small>Heap 当前剩余（B）</small><strong>{{ value('heap_free') }}</strong></article>
      <article><small>Heap 最低剩余（B）</small><strong>{{ value('heap_min') }}</strong></article>
      <article><small>任务心跳</small><strong>{{ !fresh || snapshot?.stale_mask == null ? '--' : snapshot.stale_mask ? '任务失联' : '正常' }}</strong></article>
    </div>
    <section><h3>任务栈历史最低剩余</h3>
      <el-empty v-if="!snapshot?.stack_min_words?.length" description="尚未收到任务栈快照" />
      <details v-for="(words, index) in snapshot?.stack_min_words ?? []" :key="index">
        <summary><span>{{ names[index] ?? index }}</span><div class="stack-bar"><el-progress v-if="usage(index)" :percentage="Number(usage(index)!.percent.toFixed(1))" :color="fresh ? usage(index)!.color : '#72848c'" /><span v-else>容量未知</span></div><strong :class="{ warning: words <= (snapshot?.stack_warning_words ?? 128) }">{{ words * 4 }} B</strong></summary>
        <p>历史最大使用率：{{ usage(index)?.percent.toFixed(1) ?? '--' }}% · 最低剩余 {{ words * 4 }} B · 栈容量 {{ usage(index)?.total ?? '--' }} B（{{ snapshot?.stack_capacity_bytes ? '设备上报' : 'schema 1 固件配置' }}）</p>
        <p>历史最低剩余不是瞬时剩余。优先级与调度状态尚未上报。</p>
      </details>
    </section>
    <section><h3>运行诊断</h3><dl><template v-for="field in fields" :key="field[1]"><dt>{{ field[0] }}</dt><dd>{{ value(field[1]) }}</dd></template></dl></section>
  </section>
</template>
<script setup lang="ts">
import { computed, onMounted, onBeforeUnmount, ref, watch } from 'vue'
import { apiGet } from './api'
import { stackUsage, type DiagnosticsSnapshot as Snapshot } from './systemDiagnostics'
const props = defineProps<{ deviceId: string; online: boolean; cpu: number | null; update: Snapshot | null }>()
defineEmits<{ close: [] }>()
const snapshot = ref<Snapshot | null>(null), error = ref(''), now = ref(Date.now())
const fresh = computed(() => props.online && !!snapshot.value && now.value - Date.parse(snapshot.value.received_at) < 30000)
const names = ['Audio', 'Supervisor', 'Sensor', 'EventRecorder', 'Process', 'Network', 'Storage', 'UiMonitor']
const fields = [['运行时间（ms）', 'uptime_ms'], ['复位原因', 'reset_labels'], ['任务失联掩码', 'stale_mask'], ['音频池峰值块数', 'audio_pool_peak'], ['音频池分配失败', 'audio_pool_failures'], ['音频队列丢块', 'audio_queue_drops'], ['离线剩余字节', 'offline_free_bytes'], ['未确认记录', 'offline_records'], ['ESP 硬复位次数', 'esp_reset_count'], ['Heap 当前剩余', 'heap_free'], ['Heap 历史最低剩余', 'heap_min'], ['DMA 中断次数', 'dma_interrupts'], ['SRAM 占用', 'sram_usage'], ['IWDG 启动状态', 'watchdog_enabled']]
fields.splice(11, 1, ['DMA 半传输中断', 'dma_half_interrupts'], ['DMA 全传输中断', 'dma_full_interrupts'])
fields.push(['Heap 总容量（B）', 'heap_total'], ['RTOS 总任务数', 'task_count'], ['音频池使用块数', 'audio_pool_used'], ['音频池总块数', 'audio_pool_count'], ['音频池单块字节数', 'audio_pool_block_bytes'], ['看门狗超时（ms）', 'watchdog_timeout_ms'], ['看门狗喂狗次数', 'watchdog_kicks'])
function value(key: string) { const v = snapshot.value?.[key]; return v == null ? '暂无数据' : Array.isArray(v) ? v.join('、') : String(v) }
function usage(index: number) { return snapshot.value ? stackUsage(snapshot.value, index) : null }
function accept(next: Snapshot | null) {
  if (next?.device_id && next.device_id !== props.deviceId) return
  if (next && (!snapshot.value || Date.parse(next.received_at) >= Date.parse(snapshot.value.received_at))) snapshot.value = next
}
watch(() => props.update, next => { accept(next); now.value = Date.now() }, { immediate: true })
let timer: number | undefined, disposed = false, loading = false
async function load() {
  if (loading) return
  loading = true
  try { const result = await apiGet<{ diagnostics: Snapshot | null }>(`/api/devices/${encodeURIComponent(props.deviceId)}/diagnostics`); if (!disposed) { accept(result.diagnostics); error.value = '' } }
  catch (e) { if (!disposed) error.value = e instanceof Error ? e.message : '诊断读取失败' }
  finally { loading = false }
}
let fallbackAt = 0
onMounted(() => { void load(); timer = window.setInterval(() => { now.value = Date.now(); if (!fresh.value && now.value - fallbackAt >= 15000) { fallbackAt = now.value; void load() } }, 1000) })
onBeforeUnmount(() => { disposed = true; window.clearInterval(timer) })
</script>
<style scoped>
.diagnostics-page { overflow-y: auto; background: #03121b; color: #e5f6fc; padding: 24px; }
header, summary { display: flex; justify-content: space-between; align-items: center; gap: 16px; }
h2 { font-size: 22px; } h3 { font-size: 16px; } p, dt { color: #8ebdcd; font-size: 13px; }
section section { padding: 16px 0; border-block: 1px solid #184453; }
details { padding: 12px; border-bottom: 1px solid #173744; } summary { cursor: pointer; }
dl { display: grid; grid-template-columns: 1fr 1fr; gap: 14px; } dd { margin: 0; overflow-wrap: anywhere; }
.warning { color: #ffb665; }
.metrics { display: grid; grid-template-columns: repeat(6, minmax(0, 1fr)); gap: 14px; padding: 18px 0; }
.metrics strong { display: block; font-size: 20px; margin-top: 8px; overflow-wrap: anywhere; }
.metrics small { color: #8ebdcd; }
.stack-bar { flex: 1; max-width: 65%; min-width: 80px; }
summary > span { width: 120px; } summary > strong { width: 85px; text-align: right; }
@media (max-width: 800px) { .metrics { grid-template-columns: repeat(2, minmax(0, 1fr)); } }
</style>
