export const DEFAULT_AUDIO_THRESHOLD_DBFS = -40

export function audioThresholdPcm(dbfs: number): number {
  if (!Number.isInteger(dbfs) || dbfs < -80 || dbfs > -1) {
    throw new RangeError('水音阈值须为 -80 至 -1 dBFS 的整数')
  }
  return Math.round(32768 * 10 ** (dbfs / 20))
}

export function audioThresholdPoints(values: (number | null | undefined)[], thresholdDbfs: number): (number | null)[] {
  return values.map((value) =>
    value != null && Number.isFinite(value) && value >= thresholdDbfs ? value : null
  )
}
