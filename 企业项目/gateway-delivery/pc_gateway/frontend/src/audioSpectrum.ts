/** One-sided, RMS-referenced FFT bins supplied by the acquisition source. */
export interface AudioSpectrum {
  captured_at: string
  sample_rate_hz: number
  fft_size: number
  magnitudes_dbfs: number[]
  band_energy_pct: number[]
  frequencies_hz?: number[]
  peak_frequency_hz?: number
}

export type SignalState = 'UNCALIBRATED' | 'NORMAL' | 'SUSPECT' | 'ALARM' | 'SENSOR_INVALID'

export interface SignalWindow {
  window_id: number
  start_ms: number
  end_ms: number
  audio_samples: number
  vibration_samples: number
  fft_windows: number
  audio_valid: boolean
  vibration_valid: boolean
  vibration_rms_g: number[]
  enabled?: boolean
  calibrating?: boolean
  calibrated: boolean
  state: SignalState
  audio_score: number
  vibration_score: number
  fusion_score: number
  algorithm?: 'two_stage_v1'
  baseline_count?: number
  band_energy?: number[] | null
  band_delta_db?: number[] | null
  rms_score?: number | null
  fft_score?: number | null
  audio_score_valid?: boolean
  vibration_score_valid?: boolean
  audio_hit?: boolean | null
  vibration_hit?: boolean | null
  red_alarm?: boolean
  hit_windows?: number
  valid_windows?: number
  history_windows?: number
  confirm_windows?: number
}

export interface SpectrumRow {
  signal_features?: { fusion?: SignalWindow }
  leak_trial?: LeakTrialResult
  device_id: string
  server_ts?: string
  audio_spectrum?: AudioSpectrum | null
  audio_spectrum_valid?: boolean
}

export type LeakTrialState = 'INCOMPLETE' | 'CALIBRATING' | 'WAITING_BASELINE' | 'DUAL_MATCH'
  | 'DUAL_PENDING' | 'AUDIO_ONLY' | 'VIBRATION_ONLY' | 'NO_MATCH'

export interface LeakTrialResult {
  window_id: number
  state: LeakTrialState
  band_pct: number | null
  band_estimate_dbfs: number | null
  band_pct_limit: number
  band_dbfs_limit: number
  vibration_rms_mg: number | null
  vibration_p2p_mg: number | null
  vibration_rms_limit_mg: number | null
  vibration_p2p_limit_mg: number | null
  audio_hit: boolean | null
  vibration_hit: boolean | null
  baseline_windows: number
  baseline_target: number
  calibrating: boolean
  calibration_expired: boolean
  consecutive_windows: number
  confirm_windows: number
}

export const SPECTRUM_REFRESH_MS = 1500
export const SPECTRUM_MAX_AGE_MS = 15000
export const SPECTRUM_BANDS = [
  { label: '低频', range: '0–500 Hz' },
  { label: '中低频', range: '500–1500 Hz' },
  { label: '中频', range: '1500–3000 Hz' },
  { label: '中高频', range: '3000–5000 Hz' },
  { label: '高频', range: '5000–8000 Hz' }
]

const BAND_ENERGY_COLORS = ['#24c6e5', '#42cc96', '#e7ce60', '#f3a352', '#f07178']

export function bandEnergyColor(percent: number): string {
  return BAND_ENERGY_COLORS[Math.min(4, Math.max(0, Math.floor(percent / 20)))]
}

export function readSpectrum(value: unknown): AudioSpectrum | undefined {
  if (!value || typeof value !== 'object') return
  const s = value as AudioSpectrum
  if (typeof s.captured_at !== 'string' || !/(?:Z|[+-]\d{2}:\d{2})$/.test(s.captured_at) || !Number.isFinite(Date.parse(s.captured_at))) return
  if (s.sample_rate_hz !== 16000 || !Number.isInteger(s.fft_size) || s.fft_size < 32 || s.fft_size > 8192 || (s.fft_size & (s.fft_size - 1)) !== 0) return
  if (!Array.isArray(s.magnitudes_dbfs) || !s.magnitudes_dbfs.every(v => typeof v === 'number' && Number.isFinite(v))) return
  if (s.frequencies_hz !== undefined) {
    if (!Array.isArray(s.frequencies_hz) || !s.frequencies_hz.length || s.frequencies_hz.length > s.fft_size / 2 + 1 || s.frequencies_hz.length !== s.magnitudes_dbfs.length) return
    if (!s.frequencies_hz.every((f, i, a) => typeof f === 'number' && Number.isFinite(f) && f >= 0 && f <= 8000 && (i === 0 || f > a[i - 1]))) return
  } else if (s.magnitudes_dbfs.length !== s.fft_size / 2 + 1) return
  if (s.peak_frequency_hz !== undefined && (typeof s.peak_frequency_hz !== 'number' || !Number.isFinite(s.peak_frequency_hz) || s.peak_frequency_hz < 0 || s.peak_frequency_hz > 8000)) return
  if (!Array.isArray(s.band_energy_pct) || s.band_energy_pct.length !== 5 || !s.band_energy_pct.every(v => typeof v === 'number' && Number.isFinite(v) && v >= 0 && v <= 100)) return
  const total = s.band_energy_pct.reduce((sum, v) => sum + v, 0)
  if (total !== 0 && Math.abs(total - 100) > 0.5) return
  return s
}

export function latestSpectrum(groups: readonly (readonly SpectrumRow[])[], deviceId: string, online: boolean, now: number): AudioSpectrum | undefined {
  if (!online) return
  let newest: AudioSpectrum | undefined, latest = -Infinity, invalidAfter = -Infinity
  for (const rows of groups) for (const row of rows) {
    if (row.device_id !== deviceId) continue
    if (row.audio_spectrum_valid === false && row.server_ts) {
      const time = Date.parse(row.server_ts)
      if (Number.isFinite(time) && time <= now + 2000) invalidAfter = Math.max(invalidAfter, time)
    }
    if (!row.audio_spectrum) continue
    const spectrum = readSpectrum(row.audio_spectrum)
    if (!spectrum) continue
    const time = Date.parse(spectrum.captured_at)
    if (time <= now + 2000 && now - time <= SPECTRUM_MAX_AGE_MS && time > latest) {
      newest = spectrum
      latest = time
    }
  }
  return latest >= invalidAfter ? newest : undefined
}

export function spectrumPoints(spectrum: AudioSpectrum): [number, number][] {
  return spectrum.magnitudes_dbfs.map((dbfs, bin) => [spectrum.frequencies_hz?.[bin] ?? bin * spectrum.sample_rate_hz / spectrum.fft_size, dbfs])
}
