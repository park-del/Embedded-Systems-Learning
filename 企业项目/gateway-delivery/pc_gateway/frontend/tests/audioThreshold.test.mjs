import assert from 'node:assert/strict'
import { readFileSync } from 'node:fs'
import { test } from 'node:test'
import ts from 'typescript'

const source = readFileSync(new URL('../src/audioThreshold.ts', import.meta.url), 'utf8')
const { outputText } = ts.transpileModule(source, { compilerOptions: { module: ts.ModuleKind.ESNext } })
const { DEFAULT_AUDIO_THRESHOLD_DBFS, audioThresholdPcm, audioThresholdPoints } = await import(
  `data:text/javascript;base64,${Buffer.from(outputText).toString('base64')}`
)

test('default -40 dBFS matches the MCU PCM threshold', () => {
  assert.equal(DEFAULT_AUDIO_THRESHOLD_DBFS, -40)
  assert.equal(audioThresholdPcm(-40), 328)
})

test('custom thresholds increase monotonically in PCM units', () => {
  assert.equal(audioThresholdPcm(-60), 33)
  assert.equal(audioThresholdPcm(-20), 3277)
})

test('rejects invalid or out-of-range thresholds', () => {
  for (const value of [-81, 0, -40.5, Number.NaN, Number.POSITIVE_INFINITY]) {
    assert.throws(() => audioThresholdPcm(value), RangeError)
  }
})

test('marks only real RMS values at or above the published threshold', () => {
  assert.deepEqual(audioThresholdPoints([-41, -40, -39.9, null, undefined, Number.NaN], -40),
    [null, -40, -39.9, null, null, null])
  assert.deepEqual(audioThresholdPoints([-41, -40, -39.9], -42), [-41, -40, -39.9])
})
