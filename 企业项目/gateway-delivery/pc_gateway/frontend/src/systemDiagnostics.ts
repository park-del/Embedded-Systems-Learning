export interface DiagnosticsSnapshot {
  received_at: string
  device_id?: string
  diagnostics_schema?: number
  stack_min_words?: number[]
  stack_capacity_bytes?: number[]
  stack_warning_words?: number
  stack_critical_words?: number
  [key: string]: unknown
}

// Schema 1 task order and stack depths match gw_gateway_app.c and FaultLogPage.
export const diagnosticTasks = [
  ['Audio', 1024], ['Supervisor', 512], ['Sensor', 1024], ['EventRecorder', 768],
  ['Process', 1024], ['Network', 1024], ['Storage', 768], ['UiMonitor', 1024]
] as const

export function stackUsage(snapshot: DiagnosticsSnapshot, index: number) {
  const words = snapshot.stack_min_words?.[index]
  const task = diagnosticTasks[index]
  const total = snapshot.stack_capacity_bytes?.[index] ?? (task ? task[1] * 4 : 0)
  if (snapshot.diagnostics_schema !== 1 || !task || words == null || !Number.isFinite(words) || words < 0 || !Number.isFinite(total) || total <= 0 || words * 4 > total) return null
  const percent = (1 - words * 4 / total) * 100
  const severity = words <= (snapshot.stack_critical_words ?? 64) || percent >= 95 ? 3
    : percent >= 85 ? 2 : words <= (snapshot.stack_warning_words ?? 128) || percent >= 70 ? 1 : 0
  return { bytes: words * 4, total, percent, severity,
    color: ['#24c6e5', '#f0cf5a', '#f0a05a', '#f16a6a'][severity] }
}
