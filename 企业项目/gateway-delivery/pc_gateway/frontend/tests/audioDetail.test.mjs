import assert from 'node:assert/strict'
import { readFileSync } from 'node:fs'
import { test } from 'node:test'
import vm from 'node:vm'
import ts from 'typescript'
import { parse, compileScript } from 'vue/compiler-sfc'

const source = readFileSync(new URL('../src/audioDetail.ts', import.meta.url), 'utf8')
const { outputText } = ts.transpileModule(source, { compilerOptions: { module: ts.ModuleKind.ESNext } })
const helpers = await import(`data:text/javascript;base64,${Buffer.from(outputText).toString('base64')}`)
const record = id => ({ capture_id: String(id), device_id: 'F407_1', status: 'READY', wav_path: `${id}.wav`, pcm_bytes: 320000, created_at: '2026-10-22T00:00:00Z', updated_at: '2026-10-22T00:00:00Z', duration_sec: 10, sample_rate_hz: 16000, channels: 1, sample_format: 'PCM16', mqtt_published: 1 })

test('range filtering preserves raw data and excludes invalid values', () => {
  const rows = [1000, 2000, 3000].map((time, index) => ({ server_ts: new Date(time).toISOString(), audio_rms_dbfs: index === 1 ? null : -40 }))
  const original = JSON.stringify(rows)
  assert.deepEqual(helpers.rmsPoints(rows, 2000, 4000), [[3000, -40]])
  assert.equal(JSON.stringify(rows), original)
})
test('large series extrema retain narrow peaks and nearest raw values', () => {
  const points = Array.from({ length: 22000 }, (_, i) => [i * 10, i === 12121 ? -2 : i === 12122 ? -79 : -55])
  const extrema = helpers.peakPoints(points)
  assert.ok(extrema.some(point => point[1] === -2))
  assert.ok(extrema.some(point => point[1] === -79))
  assert.ok(extrema.length <= 480)
  assert.deepEqual(helpers.nearestPoint(points, 121211), [121210, -2])
  assert.equal(helpers.nearestPoint([], 0), undefined)
})
test('published command is not playable until upload and file data exist', () => {
  assert.equal(helpers.hasWav({ ...record(1), status: 'UPLOADING' }), false)
  assert.equal(helpers.hasWav({ ...record(1), pcm_bytes: 0 }), false)
  assert.equal(helpers.hasWav({ ...record(1), wav_path: '' }), false)
  assert.equal(helpers.captureStatus({ ...record(1), status: 'REQUESTED', mqtt_published: 0 }), '命令未下发')
})

function harness() {
  const source = readFileSync(new URL('../src/AudioDetailPage.vue', import.meta.url), 'utf8')
  const script = compileScript(parse(source).descriptor, { id: 'audio-test' }).content
  const compiled = ts.transpileModule(script, { compilerOptions: { module: ts.ModuleKind.CommonJS, target: ts.ScriptTarget.ES2020 } }).outputText
  const exports = {}, events = [], calls = [], messages = []
  let getResult = [], postResult, fileResponse = { ok: true, status: 200, json: async () => ({ frame_count: 160000 }) }
  const modules = {
    vue: { defineComponent: o => o, ref: value => ({ value }), computed: get => ({ get value() { return get() } }), watch() {}, onMounted() {}, onBeforeUnmount() {}, nextTick: callback => Promise.resolve().then(callback) },
    'element-plus': { ElMessage: Object.fromEntries(['success', 'error', 'warning'].map(level => [level, message => messages.push([level, message])])) },
    'lucide-vue-next': {}, echarts: {}, './audioDetail': helpers, './AudioFusionPanel.vue': { default: {} }, './AudioSpectrumPanel.vue': { default: {} },
    './api': { apiGet: async url => { calls.push(['get', url]); return getResult }, apiPost: async (url, body) => { calls.push(['post', url, body]); return postResult } }
  }
  vm.runInNewContext(compiled, { exports, require: name => modules[name], Date, Map, String, Number, Math, Promise, AbortController, console, fetch: async (...args) => { calls.push(['fetch', ...args]); return fileResponse } })
  const state = exports.default.setup({ deviceId: 'F407_1', online: true, mqttConnected: true, updates: [] }, { expose() {}, emit: (...args) => events.push(args) })
  return { state, calls, events, messages, setGet: value => { getResult = value }, setPost: value => { postResult = value }, setFile: value => { fileResponse = value } }
}
test('history pages contain ten rows; missing WAV remains disabled', async () => {
  const h = harness()
  h.state.captures.value = Array.from({ length: 25 }, (_, i) => record(i))
  assert.equal(h.state.pagedCaptures.value.length, 10)
  h.state.page.value = 3
  assert.equal(h.state.pagedCaptures.value.length, 5)
  h.setFile({ ok: false, status: 404 })
  await h.state.validateFiles()
  assert.equal(h.state.playable(record(20)), false)
  assert.match(h.state.fileLabel(record(20)), /不存在|清理/)
})
test('switching recordings stops previous player and clear stops playback', async () => {
  const h = harness(), playerCalls = []
  h.state.captures.value = [record(1), record(2)]
  await h.state.validateFiles()
  h.state.player.value = { pause: () => playerCalls.push('pause'), removeAttribute: () => playerCalls.push('remove'), load: () => playerCalls.push('load'), play: async () => playerCalls.push('play') }
  await h.state.play(record(1)); await h.state.play(record(2))
  assert.equal(h.state.selected.value.capture_id, '2')
  assert.equal(playerCalls.join(','), 'pause,remove,load,play,pause,remove,load,play')
  h.setGet([]); await h.state.refreshHistory()
  assert.equal(h.state.selected.value, undefined)
})
test('capture failure never reports success and duration remains ten seconds', async () => {
  const h = harness()
  h.setPost({ capture: { ...record(3), status: 'FAILED', error_message: '设备离线' }, mqtt_published: false })
  await h.state.startCapture()
  assert.equal(h.calls[0][2].duration_sec, 10)
  assert.equal(h.messages[0][0], 'error')
  assert.equal(h.state.starting.value, false)
})

test('row slider seeks loaded audio and preserves pending seek until metadata arrives', async () => {
  const h = harness()
  h.state.captures.value = [record(1), record(2)]
  await h.state.validateFiles()
  const player = { currentTime: 0, duration: 10, readyState: 1, pause() {}, removeAttribute() {}, load() {}, async play() {} }
  h.state.player.value = player
  await h.state.play(record(1))
  h.state.applyPendingSeek()
  h.state.seekRecording(record(1), 6.5)
  assert.equal(player.currentTime, 6.5)
  assert.equal(h.state.playbackTime.value, 6.5)
  player.readyState = 0
  h.state.seekRecording(record(2), 4)
  assert.equal(h.state.selected.value.capture_id, '2')
  player.duration = 3
  player.readyState = 1
  h.state.applyPendingSeek()
  assert.equal(player.currentTime, 3)
  assert.equal(h.state.recordDuration(record(2)), 3)
  assert.equal(h.state.formatPlaybackTime(65.2), '1:05')
})

test('row volume updates shared player, mute restores volume, native controls synchronize', async () => {
  const h = harness()
  const player = { volume: 1, muted: false, pause() {}, removeAttribute() {}, load() {} }
  h.state.player.value = player
  h.state.setVolume(35)
  assert.equal(player.volume, 0.35)
  h.state.toggleMute()
  assert.equal(player.muted, true)
  h.state.toggleMute()
  assert.equal(player.volume, 0.35)
  assert.equal(player.muted, false)
  h.state.stopPlayback()
  assert.equal(h.state.volume.value, 35)
  player.volume = 0.7
  player.muted = true
  h.state.syncVolume()
  assert.equal(h.state.volume.value, 70)
  assert.equal(h.state.muted.value, true)
  h.state.setVolume(200)
  assert.equal(player.volume, 1)
  assert.equal(player.muted, false)
})

test('PCM progress uses unique received counts and real byte length, never final pcm_bytes while uploading', () => {
  assert.equal(helpers.pcmProgress({ ...record(1), status: 'UPLOADING', received_pcm_packets: 137, packet_total: 400, received_pcm_bytes: 109600 }), '已接收 PCM 137/400 包 · 109,600 B')
  assert.equal(helpers.pcmProgress({ ...record(1), status: 'UPLOADING' }), '已接收 PCM --/-- 包 · -- B')
  assert.equal(helpers.pcmProgress({ ...record(1), received_pcm_packets: 400, packet_total: 400, received_pcm_bytes: 320000 }), '已接收 PCM 400/400 包 · 320,000 B')
  assert.equal(helpers.pcmProgress({ ...record(1), status: 'UPLOADING', received_pcm_packets: 0, received_pcm_bytes: 0 }), '已接收 PCM 0/-- 包 · 0 B')
})
test('manual capture status displays PCM packet and byte progress', () => {
  const h = harness()
  h.state.captures.value = [{ ...record(1), status: 'UPLOADING', packet_total: 400, received_pcm_packets: 20, received_pcm_bytes: 16000 }]
  assert.equal(h.state.captureHint.value, '已接收 PCM 20/400 包 · 16,000 B')
})
