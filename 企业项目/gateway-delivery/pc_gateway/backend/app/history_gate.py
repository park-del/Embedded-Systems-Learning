"""Coordinate brief SQLite/file maintenance without blocking Paho's network loop."""
from __future__ import annotations

import logging
import threading
from concurrent.futures import ThreadPoolExecutor


class HistoryGate:
    def __init__(self):
        self.lock = threading.RLock()
        self.maintenance = threading.Event()
        self._queue_lock = threading.Lock()
        self._executor = ThreadPoolExecutor(max_workers=1, thread_name_prefix="history-ingress")
        self.pending = 0

    def dispatch(self, callback, *args):
        # Once queued, later frames must not overtake earlier frames (e.g. AUDIO_END).
        with self._queue_lock:
            immediate = self.pending == 0 and self.lock.acquire(blocking=False)
            if not immediate:
                self.pending += 1
                self._executor.submit(self._run, callback, args)
        if immediate:
            try:
                callback(*args)
            finally:
                self.lock.release()

    def _run(self, callback, args):
        try:
            with self.lock:
                callback(*args)
        except Exception:
            logging.getLogger("gateway.storage").exception("Deferred ingress failed")
        finally:
            with self._queue_lock:
                self.pending -= 1
