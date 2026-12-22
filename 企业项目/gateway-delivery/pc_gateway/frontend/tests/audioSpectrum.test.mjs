import assert from 'node:assert/strict'
import { readFileSync } from 'node:fs'
import { test } from 'node:test'
import vm from 'node:vm'
import ts from 'typescript'
import { parse, compileScript } from 'vue/compiler-sfc'

const source = readFileSync(new URL('../src/audioSpectrum.ts', import.meta.url), 'utf8')
const { outputText } = ts.transpileModule(source, { compilerOptions: { module: ts.ModuleKind.ESNext } })
const helpers = await import(`data:text/javascript;base64,${Buffer.from(outputText).toString('base64')}`)
const now = Date.now()
// Fixtures stay in this test process; no MQTT publishing or production database writes.
const spectrum = (extra = {}) => ({ captured_at: new Date(now).toISOString(), sample_rate_hz: 16000, fft_size: 32,
  magnitudes_dbfs: Array.from({ length: 17 }, (_, i) => i === 7 ? -10 : -80), band_energy_pct: [10, 20, 30, 25, 15], ...extra })
const row = (s = spectrum(), extra = {}) => ({ device_id: 'F407_1', audio_spectrum: s, ...extra })

test('optional spectrum keeps legacy telemetry empty, never derives FFT from RMS', () => {
  assert.equal(helpers.readSpectrum(undefined), undefined)
  assert.equal(helpers.latestSpectrum([[{ device_id: 'F407_1', audio_rms_dbfs: -40 }]], 'F407_1', true, now), undefined)
  assert.deepEqual(helpers.SPECTRUM_BANDS.map(b => b.range), ['0–500 Hz', '500–1500 Hz', '1500–3000 Hz', '3000–5000 Hz', '5000–8000 Hz'])
})

test('FFT validation rejects malformed arrays, units, dates and nonfinite values', () => {
  for (const extra of [{ sample_rate_hz: 8000 }, { fft_size: 33 }, { fft_size: 16384 }, { captured_at: 'bad' },
    { captured_at: '2026-11-08T12:00:00' }, { magnitudes_dbfs: [-40] }, { magnitudes_dbfs: Array(17).fill(NaN) },
    { magnitudes_dbfs: Array(17).fill(true) }, { band_energy_pct: [10, 20] }, { band_energy_pct: [-1, 21, 30, 25, 25] },
    { band_energy_pct: [10, 20, 30, 40, Infinity] }, { band_energy_pct: [10, 20, 30, 10, 10] }]) {
    assert.equal(helpers.readSpectrum(spectrum(extra)), undefined, JSON.stringify(extra))
  }
  assert.ok(helpers.readSpectrum(spectrum({ band_energy_pct: [0, 0, 0, 0, 0] })))
})

test('frequency mapping retains all bins including Nyquist and a single-bin peak', () => {
  const original = spectrum(), before = JSON.stringify(original)
  const points = helpers.spectrumPoints(original)
  assert.deepEqual(points[0], [0, -80])
  assert.deepEqual(points.at(-1), [8000, -80])
  assert.deepEqual(points[7], [3500, -10])
  assert.equal(points.length, 17)
  assert.equal(JSON.stringify(original), before)
})

test('compressed maxima carry real frequencies without treating them as uniform FFT bins', () => {
  const compressed = spectrum({ fft_size: 512,
    frequencies_hz: Array.from({ length: 64 }, (_, i) => (i * 4 + 4) * 31.25),
    magnitudes_dbfs: Array.from({ length: 64 }, (_, i) => i === 7 ? -10 : -80), peak_frequency_hz: 1000 })
  assert.ok(helpers.readSpectrum(compressed))
  assert.deepEqual(helpers.spectrumPoints(compressed)[7], [1000, -10])
  assert.deepEqual(helpers.spectrumPoints(compressed).at(-1), [8000, -80])
  assert.equal(helpers.readSpectrum({ ...compressed, frequencies_hz: Array(64).fill(1000) }), undefined)
  assert.equal(helpers.readSpectrum({ ...compressed, frequencies_hz: [9000] }), undefined)
  assert.equal(helpers.readSpectrum({ ...compressed, peak_frequency_hz: NaN }), undefined)
})

test('explicit source invalidity clears a previous valid spectrum, ordinary RMS does not', () => {
  const valid = row(spectrum({ captured_at: new Date(now - 2000).toISOString() }))
  const invalid = { device_id: 'F407_1', audio_spectrum_valid: false, server_ts: new Date(now - 1000).toISOString() }
  assert.equal(helpers.latestSpectrum([[valid, invalid]], 'F407_1', true, now), undefined)
  assert.equal(helpers.latestSpectrum([[valid, { device_id: 'F407_1', audio_rms_dbfs: -40 }]], 'F407_1', true, now), valid.audio_spectrum)
})

test('only newest valid current-device spectrum is visible; expiry and offline clear it', () => {
  const old = row(spectrum({ captured_at: new Date(now - 1000).toISOString() })), latest = row()
  assert.equal(helpers.latestSpectrum([[old], [latest]], 'F407_1', true, now), latest.audio_spectrum)
  assert.equal(helpers.latestSpectrum([[latest]], 'F407_2', true, now), undefined)
  assert.equal(helpers.latestSpectrum([[latest]], 'F407_1', false, now), undefined)
  assert.equal(helpers.latestSpectrum([[latest]], 'F407_1', true, now + 15001), undefined)
  assert.equal(helpers.latestSpectrum([[row(spectrum({ captured_at: new Date(now + 3000).toISOString() }))]], 'F407_1', true, now), undefined)
  assert.equal(helpers.latestSpectrum([[old, row({ bad: true })]], 'F407_1', true, now), old.audio_spectrum)
})

function harness() {
  const content = readFileSync(new URL('../src/AudioSpectrumPanel.vue', import.meta.url), 'utf8')
  const compiled = ts.transpileModule(compileScript(parse(content).descriptor, { id: 'spectrum-test' }).content,
    { compilerOptions: { module: ts.ModuleKind.CommonJS, target: ts.ScriptTarget.ES2020 } }).outputText
  const exports = {}, mounts = [], unmounts = [], options = [], intervals = [], cleared = []
  const chart = { setOption: option => options.push(option), resize() {}, clear() { cleared.push('chart') }, dispose() { cleared.push('dispose') } }
  const props = { deviceId: 'F407_1', online: true, history: [], liveTelemetry: [] }
  const modules = { vue: { defineComponent: o => o, ref: value => ({ value }), nextTick: () => Promise.resolve(), onMounted: f => mounts.push(f), onBeforeUnmount: f => unmounts.push(f) },
    echarts: { init: () => chart }, './audioSpectrum': helpers }
  vm.runInNewContext(compiled, { exports, require: name => modules[name], Date, Math, String,
    ResizeObserver: class { observe() {} disconnect() { cleared.push('observer') } },
    window: { setInterval: (callback, ms) => { intervals.push({ callback, ms }); return 1 }, clearInterval: id => cleared.push(id) } })
  const state = exports.default.setup(props, { expose() {} })
  state.chartEl.value = {}
  return { state, props, mounts, unmounts, options, intervals, cleared }
}

test('component uses one 1500ms render timer, no duplicate drawing, and disposes resources', async () => {
  const h = harness()
  h.mounts.forEach(f => f())
  assert.equal(h.intervals.length, 1)
  assert.equal(h.intervals[0].ms, 1500)
  assert.equal(h.state.frame.value, undefined)
  assert.equal(h.options.length, 0)
  h.props.liveTelemetry = [row(spectrum({ captured_at: new Date().toISOString() }))]
  await h.state.refresh()
  assert.equal(h.options.length, 1)
  assert.equal(h.options[0].xAxis.max, 8000)
  assert.equal(h.options[0].yAxis.name, 'dBFS')
  assert.equal(h.options[0].series[0].data.length, 17)
  await h.state.refresh()
  assert.equal(h.options.length, 1)
  h.props.online = false
  await h.state.refresh()
  assert.equal(h.state.frame.value, undefined)
  assert.ok(h.cleared.includes('chart'))
  h.unmounts.forEach(f => f())
  assert.ok(h.cleared.includes('dispose'))
  assert.ok(h.cleared.includes('observer'))
  assert.ok(h.cleared.includes(1))
})

test('peak marker and tooltip use the matching real FFT bin only', async () => {
  const h = harness()
  h.props.liveTelemetry = [row(spectrum({ captured_at: new Date().toISOString(), peak_frequency_hz: 3500 }))]
  await h.state.refresh()
  const marker = h.options[0].series[0].markPoint
  assert.deepEqual(Array.from(h.state.peakPoint.value), [3500, -10])
  assert.deepEqual(Array.from(marker.data[0].coord), [3500, -10])
  assert.match(marker.tooltip.formatter(), /3500\.0 Hz.*-10\.00 dBFS/)

  h.props.liveTelemetry = [row(spectrum({ captured_at: new Date(Date.now() - 1000).toISOString(), peak_frequency_hz: 3501 }))]
  await h.state.refresh()
  assert.equal(h.state.peakPoint.value, undefined)
  assert.equal(h.options[1].series[0].markPoint.data.length, 0)
  assert.equal(h.options[1].series[0].data.length, 17)
})

test('spectrum stays between RMS and manual recording; panel adds no network channel', () => {
  const page = readFileSync(new URL('../src/AudioDetailPage.vue', import.meta.url), 'utf8')
  const panel = readFileSync(new URL('../src/AudioSpectrumPanel.vue', import.meta.url), 'utf8')
  assert.ok(page.indexOf('水音 RMS 趋势') < page.indexOf('<AudioSpectrumPanel'))
  assert.ok(page.indexOf('<AudioSpectrumPanel') < page.indexOf('手动录音采集'))
  assert.doesNotMatch(panel, /new WebSocket|fetch\(|apiGet\(/)
  assert.match(panel, /等待频谱数据/)
  assert.match(panel, /@media \(max-width: 1000px\)/)
})
