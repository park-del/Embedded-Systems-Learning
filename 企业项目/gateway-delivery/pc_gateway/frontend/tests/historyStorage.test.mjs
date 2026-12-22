import assert from 'node:assert/strict'
import { readFileSync } from 'node:fs'
import { test } from 'node:test'
import vm from 'node:vm'
import ts from 'typescript'
import { parse, compileScript } from 'vue/compiler-sfc'

const helperSource = readFileSync(new URL('../src/historyStorage.ts', import.meta.url), 'utf8')
const { outputText } = ts.transpileModule(helperSource, { compilerOptions: { module: ts.ModuleKind.ESNext } })
const helpers = await import(`data:text/javascript;base64,${Buffer.from(outputText).toString('base64')}`)

test('storage thresholds, clamped bar and real over-capacity percent', () => {
  const capacity = 5 * 1024 ** 3
  assert.equal(helpers.storageLevel(0, capacity).color, '#24C6E5')
  assert.equal(helpers.storageLevel(capacity * .7, capacity).color, '#F0B35A')
  assert.equal(helpers.storageLevel(capacity * .9, capacity).color, '#F16A6A')
  const exceeded = helpers.storageLevel(capacity * 1.2, capacity)
  assert.equal(exceeded.width, 100)
  assert.equal(exceeded.percent, 120)
  assert.equal(exceeded.label, '已超过建议存储容量')
  assert.equal(helpers.storageBytes(1024 ** 2), '1.0 MB')
  assert.equal(helpers.storageBytes(1024 ** 3), '1.00 GB')
})

function componentHarness() {
  const source = readFileSync(new URL('../src/HistoryStoragePanel.vue', import.meta.url), 'utf8')
  const script = compileScript(parse(source).descriptor, { id: 'isolated-storage-test' }).content
  const compiled = ts.transpileModule(script, { compilerOptions: { module: ts.ModuleKind.CommonJS, target: ts.ScriptTarget.ES2022 } }).outputText
  const calls = [], messages = [], events = []
  let resolvePrompt, rejectPrompt, resolveFetch
  const exports = {}
  const reference = { used_bytes: 1000, reference_bytes: 5 * 1024 ** 3, audio_files: 2, audio_bytes: 500, records: { telemetry: 5 }, admin_enabled: true }
  const modules = {
    vue: { defineComponent: options => options, ref: value => ({ value }), computed: getter => ({ get value() { return getter() } }), h: (...args) => args, onMounted() {}, onBeforeUnmount() {} },
    'element-plus': { ElMessage: { success: text => messages.push(['success', text]), error: text => messages.push(['error', text]) }, ElMessageBox: { prompt: (...args) => { calls.push(['prompt', args]); return new Promise((resolve, reject) => { resolvePrompt = resolve; rejectPrompt = reject }) } } },
    'lucide-vue-next': { Trash2: {} },
    './api': { apiGet: async () => reference },
    './historyStorage': helpers
  }
  vm.runInNewContext(compiled, {
    exports, require: name => { assert.ok(modules[name], `Unexpected dependency ${name}`); return modules[name] },
    fetch: (...args) => { calls.push(['fetch', args]); return new Promise(resolve => { resolveFetch = resolve }) },
    Error, Object, String, console
  })
  const state = exports.default.setup({}, { expose() {}, emit: (...args) => events.push(args) })
  state.stats.value = reference
  return { state, calls, messages, events, confirm: () => resolvePrompt({ value: '123456' }), cancel: reason => rejectPrompt(reason), respond: result => resolveFetch({ ok: result.status === 'success', json: async () => result }) }
}

test('first click, cancel, close and Escape never submit a deletion', async () => {
  for (const reason of ['cancel', 'close', 'escape']) {
    const h = componentHarness()
    const request = h.state.confirmClear()
    assert.equal(h.calls.length, 1)
    assert.equal(h.calls[0][0], 'prompt')
    assert.equal(h.calls[0][1][1], '确认清空服务器历史数据？')
    h.cancel(reason)
    await request
    assert.equal(h.calls.filter(call => call[0] === 'fetch').length, 0)
  }
})

test('explicit permanent confirmation submits once and refreshes on success', async () => {
  const h = componentHarness()
  const request = h.state.confirmClear()
  await h.state.confirmClear()
  assert.equal(h.calls.length, 1)
  h.confirm()
  await new Promise(resolve => setImmediate(resolve))
  assert.equal(h.state.clearing.value, true)
  await h.state.confirmClear()
  const requests = h.calls.filter(call => call[0] === 'fetch')
  assert.equal(requests.length, 1)
  assert.equal(requests[0][1][1].method, 'POST')
  assert.equal(requests[0][1][1].headers.Authorization, 'Bearer 123456')
  assert.equal(requests[0][1][1].body, '{"confirm":"CLEAR_SERVER_HISTORY"}')
  h.respond({ status: 'success', committed: true })
  await request
  assert.equal(h.state.clearing.value, false)
  assert.equal(h.messages[0][0], 'success')
  assert.equal(h.events[0][0], 'cleared')
})

test('partial failure reports real error and does not pretend success', async () => {
  const h = componentHarness()
  const previous = h.state.stats.value
  const request = h.state.confirmClear()
  h.confirm()
  await new Promise(resolve => setImmediate(resolve))
  h.respond({ status: 'partial', committed: true, errors: ['test sharing violation'] })
  await request
  assert.equal(h.messages[0][0], 'error')
  assert.match(h.messages[0][1], /sharing violation/)
  assert.equal(h.state.stats.value, previous)
  assert.equal(h.events[0][0], 'cleared')
})
