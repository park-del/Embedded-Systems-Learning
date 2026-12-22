import type { AlarmEvent } from './api'

export function recentThresholdAlarm(events: AlarmEvent[], now: number, windowMs = 10 * 60 * 1000): AlarmEvent | null {
  let latest: AlarmEvent | null = null
  let latestTime = -Infinity
  for (const event of events) {
    const time = Date.parse(event.received_at)
    if (event.state !== 1 || ![1, 2].includes(event.alarm_type)) continue
    if (!Number.isFinite(time) || time > now || now - time >= windowMs) continue
    if (time > latestTime) {
      latest = event
      latestTime = time
    }
  }
  return latest
}
