import assert from 'node:assert/strict'
import { readFileSync } from 'node:fs'
import { test } from 'node:test'
import ts from 'typescript'

const source = readFileSync(new URL('../src/recentThresholdAlarm.ts', import.meta.url), 'utf8')
const { outputText } = ts.transpileModule(source, { compilerOptions: { module: ts.ModuleKind.ESNext } })
const { recentThresholdAlarm } = await import(`data:text/javascript;base64,${Buffer.from(outputText).toString('base64')}`)
const now = Date.parse('2026-10-22T12:00:00Z')
const event = (age, overrides = {}) => ({ alarm_id: 1, alarm_type: 2, state: 1, received_at: new Date(now - age).toISOString(), ...overrides })

test('device management uses five minutes without changing homepage default', () => {
  assert.ok(recentThresholdAlarm([event(299999)], now, 300000))
  assert.equal(recentThresholdAlarm([event(300000)], now, 300000), null)
  assert.ok(recentThresholdAlarm([event(300000)], now))
})

test('accepts water sound and vibration threshold triggers, not other events', () => {
  assert.ok(recentThresholdAlarm([event(1000)], now))
  assert.ok(recentThresholdAlarm([event(1000, { alarm_type: 1 })], now))
  assert.equal(recentThresholdAlarm([event(1000, { alarm_type: 3 }), event(1000, { state: 0 })], now), null)
})
test('expires at ten minutes and rejects invalid or future timestamps', () => {
  assert.ok(recentThresholdAlarm([event(599999)], now))
  assert.equal(recentThresholdAlarm([event(600000), event(-1), event(0, { received_at: 'invalid' })], now), null)
})
test('keeps a recent trigger after recovery and chooses the newest trigger', () => {
  const latest = event(1000, { alarm_id: 2 })
  assert.equal(recentThresholdAlarm([event(0, { state: 0 }), event(2000), latest], now), latest)
  assert.equal(recentThresholdAlarm([], now), null)
})
