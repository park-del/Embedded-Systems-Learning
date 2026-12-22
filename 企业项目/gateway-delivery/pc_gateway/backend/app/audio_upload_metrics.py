"""Per-capture packet timings; no database writes or per-packet log output."""
from collections import defaultdict
import math
import time


class AudioUploadMetrics:
    def __init__(self, logger):
        self.log = logger
        self.samples = {}
        self.timestamps = {}

    def packet(self, key, received, persisted, acknowledged, packet_seq=None):
        self.timestamps.setdefault(key, []).append((packet_seq, received, persisted, acknowledged))
        stages = self.samples.setdefault(key, defaultdict(list))
        for name, duration in (("persist", persisted - received),
                               ("ack_publish", acknowledged - persisted),
                               ("receive_ack", acknowledged - received)):
            stages[name].append(max(0.0, duration * 1000))

    def finish(self, key, status):
        self.timestamps.pop(key, None)
        stages = self.samples.pop(key, {})
        if not stages:
            self.log.info("AUDIO UP device=%s capture=%s status=%s n=0", *key, status)
        for stage, values in stages.items():
            ordered = sorted(values)
            n = len(ordered)
            self.log.info("AUDIO UP device=%s capture=%s status=%s stage=%s min=%.3f avg=%.3f p95=%.3f max=%.3f n=%d ms",
                          *key, status, stage, ordered[0], sum(ordered) / n,
                          ordered[math.ceil(n * .95) - 1], ordered[-1], n)

    def end(self, key, received, started, checked, assembled, committed, acknowledged):
        self.log.info("AUDIO END device=%s capture=%s queue_validate=%.3f check_prepare=%.3f wav=%.3f commit=%.3f ack_publish=%.3f total=%.3f ms",
                      *key, (started-received)*1000, (checked-started)*1000,
                      (assembled-checked)*1000, (committed-assembled)*1000,
                      (acknowledged-committed)*1000, (acknowledged-received)*1000)


def clock():
    return time.perf_counter()
