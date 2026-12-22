import { SPECTRUM_MAX_AGE_MS, type SignalState, type SignalWindow, type SpectrumRow } from './audioSpectrum'

export const VIBRATION_TREND_MS = 120000

export const FUSION_LABELS = {
  UNCALIBRATED: '待标定',
  NORMAL: '正常',
  SUSPECT: '疑似异常',
  ALARM: '声振异常',
  SENSOR_INVALID: '数据不完整',
  DISABLED: '融合未启用',
  WAITING: '等待融合数据',
} as const

type DisplayState = keyof typeof FUSION_LABELS
type Values = [number, number, number]
export type VibrationPoint = [number, number | null]

const uint32 = (value: number) => Number.isInteger(value) && value >= 0 && value <= 0xffffffff
const positiveCount = (value: number) => Number.isInteger(value) && value > 0
const finiteValue = (value: unknown): value is number => typeof value === 'number' && Number.isFinite(value) && value >= 0

function completeBounds(window: SignalWindow) {
  return uint32(window.window_id) && uint32(window.start_ms) && uint32(window.end_ms)
    && (Math.imul(window.window_id, 1000) >>> 0) === window.start_ms
    && ((window.end_ms - window.start_ms) >>> 0) === 1000
}

function vibrationMg(window: SignalWindow): Values | undefined {
  const axes = window.vibration_rms_g
  if (window.vibration_valid !== true || !positiveCount(window.vibration_samples)
    || !Array.isArray(axes) || axes.length !== 3 || !axes.every(finiteValue)) return
  return [axes[0] * 1000, axes[1] * 1000, axes[2] * 1000]
}

export function signalAnalysis(rows: readonly SpectrumRow[], deviceId: string, online: boolean, now: number) {
  const samples = rows.flatMap(row => {
    const received = Date.parse(row.server_ts ?? '')
    return row.device_id === deviceId && received <= now + 2000 && now - received <= VIBRATION_TREND_MS
      ? [{ received, window: row.signal_features?.fusion, trial: row.leak_trial }] : []
  }).sort((a, b) => a.received - b.received)
  const windows = new Map<number, VibrationPoint>()
  for (const { received, window } of samples) {
    if (!window || !completeBounds(window)) continue
    const axes = vibrationMg(window)
    windows.set(window.window_id, [received, axes ? Math.hypot(...axes) : null])
  }
  const trend = [...windows.values()].sort((a, b) => a[0] - b[0])
  const latest = samples[samples.length - 1]
  const fresh = online && latest && now - latest.received <= SPECTRUM_MAX_AGE_MS
  const window = fresh && latest.window && completeBounds(latest.window) ? latest.window : undefined
  const audioValid = window?.audio_valid === true && positiveCount(window.audio_samples) && positiveCount(window.fft_windows)
  const axes = window ? vibrationMg(window) : undefined
  const vibrationValid = axes !== undefined
  let state: DisplayState = 'WAITING'
  let scores: Values | undefined
  if (window) {
    const measured = [window.audio_score, window.vibration_score, window.fusion_score]
    if (!audioValid || !vibrationValid || window.state === 'SENSOR_INVALID') state = 'SENSOR_INVALID'
    else if (window.enabled === false) state = 'DISABLED'
    else if (window.calibrated !== true || window.calibrating === true || window.state === 'UNCALIBRATED') state = 'UNCALIBRATED'
    else if (window.enabled !== true || !isScoredState(window.state) || !measured.every(finiteValue)) state = 'SENSOR_INVALID'
    else {
      state = window.state
      scores = [measured[0], measured[1], measured[2]]
    }
  } else if (latest?.window) {
    state = 'SENSOR_INVALID'
  }
  const trial = window && latest?.trial?.window_id === window.window_id ? latest.trial : undefined
  const model = window?.algorithm === 'two_stage_v1' && window.enabled === true ? window : undefined
  const trialAudioHit = audioValid && (model ? model.audio_hit : trial?.audio_hit) === true
  const trialVibrationHit = vibrationValid && (model ? model.vibration_hit : trial?.vibration_hit) === true
  const modelTone = model?.red_alarm === true && trialAudioHit && trialVibrationHit ? 'alarm'
    : model && trialAudioHit !== trialVibrationHit ? 'suspect' : undefined
  let previousTrialVibration: { received: number; rms: number; p2p: number } | undefined
  if (window && trial?.vibration_rms_mg === null && trial.vibration_p2p_mg === null) {
    for (let index = samples.length - 2; index >= 0; index--) {
      const { received, window: earlier, trial: earlierTrial } = samples[index]
      if (now - received > SPECTRUM_MAX_AGE_MS) break
      if (!earlier || earlier.window_id >= window.window_id || !completeBounds(earlier) || !vibrationMg(earlier)) continue
      if (earlierTrial?.window_id === earlier.window_id && finiteValue(earlierTrial.vibration_rms_mg)
        && finiteValue(earlierTrial.vibration_p2p_mg)) {
        previousTrialVibration = { received, rms: earlierTrial.vibration_rms_mg, p2p: earlierTrial.vibration_p2p_mg }
        break
      }
    }
  }
  return { trend, window, axes, audioValid, vibrationValid, scores, state, trial, model, modelTone, trialAudioHit, trialVibrationHit, previousTrialVibration }
}

export type SignalAnalysis = ReturnType<typeof signalAnalysis>

export function fusionScoreValues(analysis: SignalAnalysis) {
  const { model, scores } = analysis
  if (!model) return scores ?? []
  return [
    model.audio_score_valid ? model.audio_score : undefined,
    model.vibration_score_valid ? model.vibration_score : undefined,
    model.audio_score_valid && model.vibration_score_valid ? model.fusion_score : undefined,
  ]
}

export function formatFusionScore(analysis: SignalAnalysis, index: 0 | 1 | 2) {
  return fusionScoreValues(analysis)[index]?.toFixed(analysis.model ? 1 : 2) ?? '—'
}

export function deviceFusionStatus(analysis: SignalAnalysis, online: boolean) {
  const { model, modelTone, state, trial, trialAudioHit, trialVibrationHit } = analysis
  if (!online) return { tone: 'unavailable', text: '设备离线' } as const
  const alarm = model ? modelTone === 'alarm'
    : state === 'ALARM' || (trial?.state === 'DUAL_MATCH' && trialAudioHit && trialVibrationHit)
  if (alarm) return { tone: 'alarm', text: '漏损预警，请立即查看设备' } as const
  if (trialAudioHit || trialVibrationHit || state === 'SUSPECT') {
    const channels = [trialAudioHit ? '水音' : '', trialVibrationHit ? '振动' : ''].filter(Boolean).join('/')
    return { tone: 'suspect', text: channels ? '异常预警  ' + channels + '异常' : '异常预警' } as const
  }
  if (state === 'NORMAL' && fusionScoreValues(analysis)[2] != null) {
    return { tone: 'normal', text: '运行正常' } as const
  }
  return { tone: 'unavailable', text: state === 'NORMAL' ? FUSION_LABELS.WAITING : FUSION_LABELS[state] } as const
}

export function leakNotice({ state, trial, model, modelTone, audioValid, vibrationValid, trialAudioHit, trialVibrationHit }: SignalAnalysis) {
  if (model) {
    if (modelTone === 'alarm') {
      const title = state === 'ALARM' ? '声振联合试判已确认' : '疑似漏损 · 综合分超过 80'
      const confirmation = state === 'ALARM' ? '已联合确认' : '待联合确认'
      return { tone: 'alarm', title, detail: `综合分 ${model.fusion_score.toFixed(2)}/100 · 最近 ${model.history_windows} 窗有 ${model.hit_windows} 窗达到联合门限 · ${confirmation}` } as const
    }
    if (modelTone !== 'suspect') return
    if (trialAudioHit) {
      return { tone: 'suspect', title: '疑似漏损 · 水音命中', detail: vibrationValid ? '振动未达命中门限' : '当前振动无效，待振动确认' } as const
    }
    if (trialVibrationHit) {
      return { tone: 'suspect', title: '振动特征异常', detail: audioValid ? '水音未达命中门限' : '当前水音无效，待水音确认' } as const
    }
    return
  }
  if (state === 'ALARM') {
    return { tone: 'alarm', title: '设备声振异常告警', detail: '设备已上报声振告警，请查看当前窗口的异常评分。' } as const
  }
  if (!trial || (!trialAudioHit && !trialVibrationHit)) return

  if (!trialAudioHit) {
    const vibration = `合成 RMS ${trial.vibration_rms_mg?.toFixed(1)} mg · 最大轴峰峰值 ${trial.vibration_p2p_mg?.toFixed(1)} mg`
    const reason = audioValid ? '水音未命中' : '水音数据无效，待水音确认'
    return { tone: 'suspect', title: '振动命中 · 检测到晃动', detail: `${vibration} · ${reason}` } as const
  }

  const metrics = `500–1500 Hz 占比 ${trial.band_pct?.toFixed(1)}% · 频带能量估算 ${trial.band_estimate_dbfs?.toFixed(1)} dBFS`
  if (trialVibrationHit) {
    const progress = `${trial.consecutive_windows}/${trial.confirm_windows}`
    const confirmation = trial.state === 'DUAL_MATCH' ? '联合试判已确认' : '待联合确认'
    return { tone: 'alarm', title: '疑似漏损 · 声振双路命中', detail: `${metrics} · 连续双路命中 ${progress}，${confirmation}` } as const
  }
  const reason = !vibrationValid ? '当前振动数据无效，待振动确认'
    : trial.state === 'INCOMPLETE' ? '声振窗口不完整，待联合确认'
    : trial.calibrating ? '正常工况基线标定中'
    : trial.vibration_hit === null ? '振动待标定'
    : '当前振动未超过门限'
  return { tone: 'suspect', title: '疑似漏损 · 水音命中', detail: `${metrics} · ${reason}` } as const
}

function isScoredState(state: SignalState) {
  return state === 'NORMAL' || state === 'SUSPECT' || state === 'ALARM'
}

export function formatSignalWindow(window: SignalWindow) {
  const start = window.window_id
  const clock = (seconds: number) => [
    Math.floor(seconds / 3600), Math.floor(seconds / 60) % 60, seconds % 60
  ].map(value => String(value).padStart(2, '0')).join(':')
  return '设备 ' + clock(start) + '–' + clock(start + 1)
}
