import type { AudioCapture, Telemetry } from './api'

export type RmsPoint = [number, number]
export function rmsPoints(rows: Telemetry[], start: number, end: number): RmsPoint[] {
  return rows.map(row => [Date.parse(row.server_ts), row.audio_rms_dbfs] as [number, number | null])
    .filter((point): point is RmsPoint => Number.isFinite(point[0]) && point[1] !== null && Number.isFinite(point[1]) && point[0] >= start && point[0] <= end)
    .sort((a, b) => a[0] - b[0])
}

// LTTB keeps the main line lightweight; exact bucket extrema remain visible as markers.
export function peakPoints(points: RmsPoint[], buckets = 240): RmsPoint[] {
  if (points.length <= 1200) return []
  const result: RmsPoint[] = []
  const size = Math.ceil(points.length / buckets)
  for (let i = 0; i < points.length; i += size) {
    const chunk = points.slice(i, i + size)
    let low = chunk[0], high = chunk[0]
    for (const point of chunk) {
      if (point[1] < low[1]) low = point
      if (point[1] > high[1]) high = point
    }
    result.push(low)
    if (low !== high) result.push(high)
  }
  return result.sort((a, b) => a[0] - b[0])
}

export function nearestPoint(points: RmsPoint[], time: number): RmsPoint | undefined {
  if (!points.length) return undefined
  let left = 0, right = points.length
  while (left < right) {
    const mid = (left + right) >>> 1
    if (points[mid][0] < time) left = mid + 1
    else right = mid
  }
  const before = points[Math.max(0, left - 1)], after = points[Math.min(left, points.length - 1)]
  return Math.abs(before[0] - time) <= Math.abs(after[0] - time) ? before : after
}

export function captureStatus(capture?: AudioCapture): string {
  if (!capture) return '暂无录音'
  const statuses: Record<string, string> = {
    REQUESTED: capture.mqtt_published ? '命令已下发，等待设备响应' : '命令未下发',
    ACCEPTED: '设备已接受', CAPTURING: '采集中', RECORDING: '采集中',
    RECORDED: '设备已保存，待上传', UPLOADING: '正在上传 PCM',
    READY: '上传完成', FAILED: '采集失败', CANCELLED: '已取消'
  }
  return statuses[capture.status] ?? capture.status
}

export function hasWav(capture: AudioCapture): boolean {
  return capture.status === 'READY' && Boolean(capture.wav_path) && capture.pcm_bytes > 0
}

// 有效 PCM 首包至全部唯一数据包收齐；不计 WAV 生成或结束 ACK。
export function uploadDuration(capture: AudioCapture): string {
  const ms = capture.packet_elapsed_ms
  if (typeof ms === 'number' && Number.isFinite(ms) && ms >= 0) {
    return `${(ms / 1000).toFixed(1)} 秒`
  }
  if (capture.packet_started_at && ['UPLOADING', 'RECORDING'].includes(capture.status)) return '计时中'
  return '--'
}

// Counts are unique durable packets; bytes exclude V3 framing and WAV headers.
export function pcmProgress(capture: AudioCapture): string {
  const count = capture.received_pcm_packets
  const total = capture.packet_total
  const bytes = capture.received_pcm_bytes ?? (capture.status === 'READY' ? capture.pcm_bytes : undefined)
  const integer = (value: unknown): value is number => typeof value === 'number' && Number.isSafeInteger(value) && value >= 0
  const packets = integer(count) ? count.toLocaleString('zh-CN') : '--'
  const all = integer(total) && total > 0 ? total.toLocaleString('zh-CN') : '--'
  const size = integer(bytes) ? bytes.toLocaleString('zh-CN') : '--'
  return `已接收 PCM ${packets}/${all} 包 · ${size} B`
}
