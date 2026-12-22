export function storageLevel(used: number, reference: number) {
  const percent = used / reference * 100
  const color = percent >= 90 ? '#F16A6A' : percent >= 70 ? '#F0B35A' : '#24C6E5'
  const label = percent > 100 ? '已超过建议存储容量' : percent >= 90 ? '存储接近上限'
    : percent >= 70 ? '存储空间预警' : '存储状态正常'
  return { percent, width: Math.min(100, Math.max(0, percent)), color, label }
}

export function storageBytes(bytes: number) {
  return bytes >= 1024 ** 3 ? `${(bytes / 1024 ** 3).toFixed(2)} GB` : `${(bytes / 1024 ** 2).toFixed(1)} MB`
}
