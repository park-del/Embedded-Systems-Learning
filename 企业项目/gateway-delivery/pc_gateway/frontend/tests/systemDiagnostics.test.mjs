import assert from 'node:assert/strict'
import { readFileSync } from 'node:fs'
import { test } from 'node:test'
import ts from 'typescript'
const source = readFileSync(new URL('../src/systemDiagnostics.ts', import.meta.url), 'utf8')
const code = ts.transpileModule(source, { compilerOptions: { module: ts.ModuleKind.ESNext } }).outputText
const { stackUsage } = await import(`data:text/javascript;base64,${Buffer.from(code).toString('base64')}`)
const snapshot = words => ({ diagnostics_schema: 1, stack_min_words: [words] })
test('stack high water mark converts words to bytes and historical peak usage', () => {
  const usage = stackUsage(snapshot(512), 0)
  assert.equal(usage.bytes, 2048)
  assert.equal(usage.total, 4096)
  assert.equal(usage.percent, 50)
  assert.equal(usage.severity, 0)
})
test('remaining capacity and utilization select the more severe level', () => {
  assert.equal(stackUsage(snapshot(64), 0).severity, 3)
  assert.equal(stackUsage(snapshot(128), 0).severity, 2)
  assert.equal(stackUsage(snapshot(300), 0).severity, 1)
})
test('unknown schema, missing and impossible values never generate percentages', () => {
  assert.equal(stackUsage({ stack_min_words: [512] }, 0), null)
  for (const value of [-1, 1025, NaN]) assert.equal(stackUsage(snapshot(value), 0), null)
  assert.equal(stackUsage(snapshot(512), 8), null)
})
