import assert from 'node:assert/strict'
import { readFileSync } from 'node:fs'
import { test } from 'node:test'
import vm from 'node:vm'
import ts from 'typescript'

function load(name, modules = {}) {
  const source = readFileSync(new URL('../src/' + name + '.ts', import.meta.url), 'utf8')
  const { outputText } = ts.transpileModule(source, { compilerOptions: { module: ts.ModuleKind.CommonJS, target: ts.ScriptTarget.ES2020 } })
  const exports = {}
  vm.runInNewContext(outputText, { exports, require: path => modules[path] })
  return exports
}
const spectrum = load('audioSpectrum')
const { signalAnalysis, leakNotice, deviceFusionStatus, formatFusionScore } = load('audioFusion', { './audioSpectrum': spectrum })
const device = 'F407_1'
const now = Date.parse('2026-11-09T10:00:00Z')
const row = (id, received, extra = {}) => ({
  device_id: device,
  server_ts: new Date(now + received).toISOString(),
  signal_features: { fusion: {
    window_id: id, start_ms: id * 1000 >>> 0, end_ms: (id + 1) * 1000 >>> 0,
    audio_valid: true, vibration_valid: true, audio_samples: 16000, vibration_samples: 96, fft_windows: 7,
    vibration_rms_g: [0.003, 0.004, 0], enabled: true, calibrated: true, calibrating: false,
    state: 'NORMAL', audio_score: 0, vibration_score: 0.25, fusion_score: 0.5, ...extra
  } }
})
const analyze = (rows, online = true) => signalAnalysis(rows, device, online, now)
const plain = value => JSON.parse(JSON.stringify(value))

test('renders same-window vibration RMS in mg and preserves genuine zero scores', () => {
  const result = analyze([row(20, -6000), row(25, -1000)])
  assert.equal(result.state, 'NORMAL')
  assert.equal(result.window.window_id, 25)
  assert.deepEqual(plain(result.axes), [3, 4, 0])
  assert.deepEqual(plain(result.scores), [0, 0.25, 0.5])
  assert.deepEqual(plain(result.trend), [[now - 6000, 5], [now - 1000, 5]])
})

test('never joins data across windows or restores a normal score after malformed or missing samples', () => {
  const old = row(22, -4000, { audio_valid: false })
  const current = row(25, -1000, { vibration_valid: false })
  const result = analyze([current, old])
  assert.equal(result.state, 'SENSOR_INVALID')
  assert.equal(result.scores, undefined)
  assert.equal(result.axes, undefined)
  assert.deepEqual(plain(result.trend), [[now - 4000, 5], [now - 1000, null]])
  for (const extra of [{ end_ms: 27000 }, { vibration_samples: 0 }, { vibration_rms_g: [NaN, 1, 1] }, { audio_samples: 0 }, { audio_score: null }]) {
    assert.equal(analyze([row(22, -4000), row(25, -1000, extra)]).state, 'SENSOR_INVALID')
    assert.equal(analyze([row(22, -4000), row(25, -1000, extra)]).scores, undefined)
  }
})

test('uses firmware state only when enabled, calibrated, and fresh', () => {
  for (const state of ['NORMAL', 'SUSPECT', 'ALARM']) {
    assert.equal(analyze([row(25, -1000, { state })]).state, state)
  }
  for (const [extra, state] of [
    [{ enabled: false }, 'DISABLED'], [{ calibrated: false }, 'UNCALIBRATED'],
    [{ calibrating: true }, 'UNCALIBRATED'], [{ state: 'SENSOR_INVALID' }, 'SENSOR_INVALID'],
  ]) {
    const result = analyze([row(25, -1000, extra)])
    assert.equal(result.state, state)
    assert.equal(result.scores, undefined)
  }
  assert.equal(analyze([row(25, -15001)]).state, 'SENSOR_INVALID')
  assert.equal(analyze([row(25, -1000)], false).scores, undefined)
  assert.equal(analyze([{ ...row(25, -1000), device_id: 'F407_2' }]).state, 'WAITING')
  assert.equal(analyze([{ device_id: device, server_ts: new Date(now).toISOString(), vibration_x_mg: 30 }]).trend.length, 0)
})

test('deduplicates repeated windows, caps trend history, and handles the device tick wrapping', () => {
  const result = analyze([row(1, -121000), row(25, -2000), row(25, -1000, { vibration_rms_g: [0, 0, 0.006] })])
  assert.deepEqual(plain(result.trend), [[now - 1000, 6]])
  const wrap = analyze([row(4294967, -1000)])
  assert.equal(wrap.state, 'NORMAL')
  assert.equal(wrap.window.end_ms, 704)
})

test('offers a recent vibration reading for display while keeping the current invalid trial', () => {
  const previous = { ...row(23, -5000), leak_trial: { window_id: 23, vibration_hit: true,
    vibration_rms_mg: 22.1, vibration_p2p_mg: 63.5 } }
  const current = { ...row(25, -1000, { vibration_valid: false, vibration_samples: 90 }),
    leak_trial: { window_id: 25, state: 'INCOMPLETE', vibration_hit: null,
      vibration_rms_mg: null, vibration_p2p_mg: null } }
  const result = analyze([previous, current])
  assert.deepEqual(plain(result.previousTrialVibration), { received: now - 5000, rms: 22.1, p2p: 63.5 })
  assert.equal(result.trial.state, 'INCOMPLETE')
  assert.equal(result.trialVibrationHit, false)
  assert.equal(leakNotice(result), undefined)
  assert.equal(analyze([previous, current], false).previousTrialVibration, undefined)
  assert.equal(analyze([{ ...previous, server_ts: new Date(now - 16000).toISOString() }, current]).previousTrialVibration, undefined)
  assert.equal(analyze([{ ...previous, device_id: 'F407_2' }, current]).previousTrialVibration, undefined)
})

test('surfaces a water-sound hit when vibration is invalid, without claiming joint confirmation', () => {
  const hit = {
    ...row(25, -1000, { vibration_valid: false }),
    leak_trial: { window_id: 25, state: 'INCOMPLETE', audio_hit: true, band_pct: 96.8, band_estimate_dbfs: -38.1 }
  }
  const notice = leakNotice(analyze([hit]))
  assert.equal(notice.tone, 'suspect')
  assert.match(notice.detail, /96\.8%.*-38\.1 dBFS.*振动数据无效/)
  assert.equal(leakNotice(analyze([hit], false)), undefined)
  assert.equal(leakNotice(analyze([{ ...hit, server_ts: new Date(now - 16000).toISOString() }])), undefined)
  assert.equal(leakNotice(analyze([hit, row(26, 0)])), undefined)
  assert.equal(leakNotice(analyze([{ ...hit, leak_trial: { ...hit.leak_trial, window_id: 24 } }])), undefined)
})

test('uses red from the first same-window dual hit and retains confirmation progress', () => {
  const hit = {
    ...row(25, -1000),
    leak_trial: { window_id: 25, state: 'DUAL_PENDING', audio_hit: true, vibration_hit: true,
      band_pct: 99, band_estimate_dbfs: -38.2, consecutive_windows: 1, confirm_windows: 3 }
  }
  const pending = leakNotice(analyze([hit]))
  assert.equal(pending.tone, 'alarm')
  assert.match(pending.title, /疑似漏损.*双路命中/)
  assert.match(pending.detail, /1\/3，待联合确认/)
  const confirmed = { ...hit, leak_trial: { ...hit.leak_trial, state: 'DUAL_MATCH', consecutive_windows: 3 } }
  assert.match(leakNotice(analyze([confirmed])).detail, /3\/3，联合试判已确认/)
  const invalidVibration = { ...row(25, -1000, { vibration_valid: false }), leak_trial: hit.leak_trial }
  assert.equal(leakNotice(analyze([invalidVibration])).tone, 'suspect')
  assert.match(leakNotice(analyze([row(25, -1000, { state: 'ALARM' })])).title, /设备.*告警/)
  assert.equal(leakNotice(analyze([row(25, -1000)])), undefined)
})

test('shows a yellow warning for vibration-only hits even if water sound is unavailable', () => {
  const leak_trial = { window_id: 25, state: 'VIBRATION_ONLY', audio_hit: false, vibration_hit: true,
    vibration_rms_mg: 430.1, vibration_p2p_mg: 1341.6 }
  const notice = leakNotice(analyze([{ ...row(25, -1000), leak_trial }]))
  assert.equal(notice.tone, 'suspect')
  assert.match(notice.title, /振动命中.*晃动/)
  assert.match(notice.detail, /430\.1 mg.*水音未命中/)
  const invalidAudio = { ...row(25, -1000, { audio_valid: false }), leak_trial: { ...leak_trial, state: 'INCOMPLETE', audio_hit: null } }
  assert.match(leakNotice(analyze([invalidAudio])).detail, /水音数据无效/)
})

test('uses the v1.6.1 device result even when no server-side trial is attached', () => {
  const model = { algorithm: 'two_stage_v1', audio_hit: true, vibration_hit: true, history_windows: 5,
    hit_windows: 2, valid_windows: 4, state: 'SUSPECT', fusion_score: 81, red_alarm: true }
  const pending = analyze([row(25, -1000, model)])
  assert.equal(pending.trial, undefined)
  assert.equal(leakNotice(pending).tone, 'alarm')
  assert.match(leakNotice(pending).detail, /81.00.*最近 5 窗.*2 窗/)
  const boundary = analyze([row(25, -1000, { ...model, fusion_score: 80, red_alarm: false })])
  assert.equal(leakNotice(boundary), undefined)
  const latched = analyze([row(25, -1000, { ...model, audio_hit: false, red_alarm: false, state: 'ALARM' })])
  assert.equal(leakNotice(latched).tone, 'suspect')
  const invalid = analyze([row(25, -1000, { ...model, vibration_valid: false, state: 'SENSOR_INVALID' })])
  assert.equal(leakNotice(invalid).tone, 'suspect')
  assert.match(leakNotice(invalid).detail, /当前振动无效/)
})

test('keeps calibrated zero scores and suppresses the alarm', () => {
  const window = { algorithm: 'two_stage_v1', audio_hit: false, vibration_hit: false,
    audio_score: 0, vibration_score: 0, fusion_score: 0, red_alarm: false, state: 'NORMAL' }
  const analysis = analyze([row(25, -1000, window)])
  assert.deepEqual(Array.from(analysis.scores ?? []), [0, 0, 0])
  assert.equal(leakNotice(analysis), undefined)
})

test('bands use five share colors and the panel sits before recording', () => {
  assert.equal(new Set([0, 20, 40, 60, 80, 100].map(spectrum.bandEnergyColor)).size, 5)
  assert.equal(spectrum.bandEnergyColor(80), spectrum.bandEnergyColor(100))
  const page = readFileSync(new URL('../src/AudioDetailPage.vue', import.meta.url), 'utf8')
  const panel = readFileSync(new URL('../src/AudioFusionPanel.vue', import.meta.url), 'utf8')
  assert.ok(page.indexOf('<AudioSpectrumPanel') < page.indexOf('<AudioFusionPanel'))
  assert.ok(page.indexOf('<AudioFusionPanel') < page.indexOf('手动录音采集'))
  assert.doesNotMatch(panel, /new WebSocket|fetch\(|apiGet\(|setInterval/)
})


test('device card displays the shared combined score and colors each reported hit', () => {
  const model = { algorithm: 'two_stage_v1', audio_score_valid: true, vibration_score_valid: true,
    audio_hit: false, vibration_hit: false, fusion_score: 9.26, red_alarm: false }
  const current = extra => analyze([row(25, -1000, { ...model, ...extra })])
  const normal = current({})
  assert.equal(formatFusionScore(normal, 2), '9.3')
  assert.deepEqual(plain(deviceFusionStatus(normal, true)), { tone: 'normal', text: '运行正常' })
  assert.match(deviceFusionStatus(current({ audio_hit: true }), true).text, /水音异常/)
  assert.match(deviceFusionStatus(current({ vibration_hit: true }), true).text, /振动异常/)
  const pending = current({ audio_hit: true, vibration_hit: true, fusion_score: 80, state: 'SUSPECT' })
  assert.equal(deviceFusionStatus(pending, true).tone, 'suspect')
  const alarm = current({ audio_hit: true, vibration_hit: true, fusion_score: 92.6, red_alarm: true, state: 'ALARM' })
  assert.equal(formatFusionScore(alarm, 2), '92.6')
  assert.deepEqual(plain(deviceFusionStatus(alarm, true)), { tone: 'alarm', text: '漏损预警，请立即查看设备' })
})

test('device card suppresses stale and invalid scores without hiding a valid single hit', () => {
  const model = { algorithm: 'two_stage_v1', audio_score_valid: true, vibration_score_valid: false,
    vibration_valid: false, audio_hit: true, fusion_score: 0, state: 'SENSOR_INVALID' }
  const single = analyze([row(25, -1000, model)])
  assert.equal(formatFusionScore(single, 2), '—')
  assert.equal(deviceFusionStatus(single, true).tone, 'suspect')
  assert.equal(deviceFusionStatus(analyze([row(25, -16000, model)]), true).tone, 'unavailable')
  assert.equal(deviceFusionStatus(analyze([row(25, -1000, model)], false), false).text, '设备离线')
  assert.equal(deviceFusionStatus(analyze([row(25, -1000, { calibrated: false })]), true).text, '待标定')
})
