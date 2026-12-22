import type { AudioSpectrum } from './audioSpectrum'

export interface Device {
  id: string
  firmware_version: string
  running_version?: string
  online: number
  last_seen: string
  rssi: number | null
  uptime_ms: number
  mock: number
  wifi_online: number | null
  wifi_ssid: string
}

export interface Telemetry {
  id: number
  device_id: string
  server_ts: string
  device_uptime_ms: number
  temperature_c: number | null
  humidity_pct: number | null
  noise_raw: number | null
  vibration_x_mg: number | null
  vibration_y_mg: number | null
  vibration_z_mg: number | null
  audio_rms_dbfs: number | null
  audio_spectrum?: AudioSpectrum | null
  audio_spectrum_valid?: boolean
  audio_rms_pcm: number | null
  audio_peak_pcm: number | null
  audio_samples: number | null
  audio_raw_nonzero: number | null
  audio_left_nonzero: number | null
  audio_right_nonzero: number | null
  audio_slot: string | null
  audio_decode_variant: number | null
  audio_i2s_error: number | null
  cpu_load_pct: number | null
  fw_version: string
  seq: number | null
  mock: number
}

export interface Firmware {
  id: number
  version: string
  target: string
  size: number
  sha256: string
  uploaded_at: string
}

export interface AudioCapture {
  capture_id: string
  device_id: string
  duration_sec: number
  sample_rate_hz: number
  sample_format: string
  channels: number
  status: string
  mqtt_published: number
  wav_path: string
  pcm_bytes: number
  error_message: string
  created_at: string
  updated_at: string
  upload_started_at?: string | null
  upload_completed_at?: string | null
  upload_elapsed_ms?: number | null
  packet_started_at?: string | null
  packet_last_received_at?: string | null
  received_pcm_packets?: number | null
  received_pcm_bytes?: number | null
  packet_total?: number | null
  packet_seen_hex?: string | null
  packet_elapsed_ms?: number | null
}

export interface AlarmEvent {
  alarm_id: number
  timestamp_ms: number
  alarm_type: number
  level: number
  state: number
  value: number
  threshold: number
  received_at: string
  capture: AudioCapture | null
}

export interface AudioWaveform {
  capture_id: string
  sample_rate_hz: number
  frame_count: number
  duration_sec: number
  times_ms: number[]
  minimum: number[]
  maximum: number[]
}

export async function apiGet<T>(url: string): Promise<T> {
  const resp = await fetch(url)
  if (!resp.ok) throw new Error(await resp.text())
  return resp.json() as Promise<T>
}

export async function apiPost<T>(url: string, body: unknown): Promise<T> {
  const resp = await fetch(url, {
    method: 'POST',
    headers: { 'Content-Type': 'application/json' },
    body: JSON.stringify(body)
  })
  if (!resp.ok) throw new Error(await resp.text())
  return resp.json() as Promise<T>
}
