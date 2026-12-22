import assert from 'node:assert/strict'
import { readFileSync } from 'node:fs'
import { test } from 'node:test'
import vm from 'node:vm'
import ts from 'typescript'
import { parse, compileScript } from 'vue/compiler-sfc'

function harness(confirm = async () => {}, post = async () => ({ published: true })) {
  const source = readFileSync(new URL('../src/DeviceManagementPage.vue', import.meta.url), 'utf8')
  const script = compileScript(parse(source).descriptor, { id: 'devices-test' }).content
  const compiled = ts.transpileModule(script, { compilerOptions: { module: ts.ModuleKind.CommonJS } }).outputText
  const exports = {}, calls = [], messages = []
  const props = { devices: [{ id: 'F407_1', online: 1, last_seen: new Date().toISOString(), mock: 0 }], onlineTimeoutMs: 60000, mqttConnected: true, alarmRevision: 0 }
  const modules = {
    vue: { defineComponent: o => o, ref: value => ({ value }), computed: get => ({ get value() { return get() } }), watch() {}, onMounted() {}, onBeforeUnmount() {} },
    '@element-plus/icons-vue': {}, 'lucide-vue-next': {},
    'element-plus': { ElMessageBox: { confirm }, ElMessage: { success: m => messages.push(['success', m]), error: m => messages.push(['error', m]) } },
    './recentThresholdAlarm': { recentThresholdAlarm: () => null },
    './api': { apiGet: async () => [], apiPost: async (...args) => { calls.push(args); return post() } }
  }
  vm.runInNewContext(compiled, { exports, require: name => modules[name], Date, Error })
  const state = exports.default.setup(props, { expose() {}, emit() {} })
  return { state, calls, messages, props }
}

test('cancel does not publish reset', async () => {
  const h = harness(async () => { throw 'cancel' })
  await h.state.restartDevice('F407_1')
  assert.equal(h.calls.length, 0)
  assert.equal(h.state.restarting.value.F407_1, false)
})
test('confirmed reset uses deployed device ID and existing V3 API', async () => {
  const h = harness()
  await h.state.restartDevice('F407_1')
  assert.equal(h.calls[0][0], '/api/devices/F407_1/control')
  assert.equal(JSON.stringify(h.calls[0][1]), '{"action":"reset","target":"all"}')
  assert.match(h.messages[0][1], /尚未确认/)
})
test('offline, demo and duplicate submissions do not publish', async () => {
  let resolve
  const h = harness(() => new Promise(r => { resolve = r }))
  const first = h.state.restartDevice('F407_1')
  await h.state.restartDevice('F407_1')
  await h.state.restartDevice('F407_2')
  h.props.mqttConnected = false
  resolve()
  await first
  assert.equal(h.calls.length, 0)
})
test('publish failure reports error instead of success', async () => {
  const h = harness(undefined, async () => ({ published: false }))
  await h.state.restartDevice('F407_1')
  assert.equal(h.messages[0][0], 'error')
  assert.equal(h.state.restarting.value.F407_1, false)
})
