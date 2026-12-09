"""rtt-worker thread -> GUI-thread bridge.

The facade calls every listener on the worker thread; Qt widgets live on the
GUI thread. :class:`RttBridge` is the one piece in between:

* ``on_data`` / ``on_snapshot`` / ``on_stats`` / ``on_log`` only enqueue into a
  bounded, locked deque and return at once. They are safe from any thread.
* A ``QTimer`` (40 ms) drains the queue on the GUI thread and emits
  ``data_arrived`` / ``snapshot_changed`` / ``stats_updated`` / ``log_arrived``.

On overflow the oldest *data* event is dropped first (a terminal may lose a
line; the counters in the next snapshot still tell the truth), then a log line;
state snapshots go last so the controls never go stale. Drops are counted and
reported once per drain with ``overflow_notice``.
"""

from __future__ import annotations

import threading
from collections import deque
from typing import Any

from PyQt6.QtCore import QObject, QTimer, pyqtSignal

_FLUSH_INTERVAL_MS = 40
_QUEUE_SIZE = 1024


class RttBridge(QObject):
    """``RttListener`` -> Qt signals, with a bounded queue in between."""

    #: One RttDataEvent, in stream order; emitted on the GUI thread.
    data_arrived = pyqtSignal(object)
    #: State, channels, control block or last error changed.
    snapshot_changed = pyqtSignal(object)
    #: Periodic counters refresh (a few hertz).
    stats_updated = pyqtSignal(object)
    #: One RttLogEvent.
    log_arrived = pyqtSignal(object)
    #: Display events lost to queue overflow since the last drain.
    overflow_notice = pyqtSignal(int)

    def __init__(
        self,
        *,
        queue_size: int = _QUEUE_SIZE,
        flush_interval_ms: int = _FLUSH_INTERVAL_MS,
        parent: QObject | None = None,
    ) -> None:
        super().__init__(parent)
        if queue_size < 1:
            raise ValueError(f"queue_size must be >= 1, got {queue_size!r}")
        if flush_interval_ms < 1:
            raise ValueError(f"flush_interval_ms must be >= 1, got {flush_interval_ms!r}")
        self._events: deque[tuple[str, Any]] = deque(maxlen=queue_size)
        self._lock = threading.Lock()
        self._dropped = 0
        self._timer = QTimer(self)
        self._timer.setInterval(flush_interval_ms)
        self._timer.timeout.connect(self._flush)

    # ---- listener (worker thread; enqueue only) -----------------------------------

    def on_data(self, event) -> None:
        self._enqueue(("data", event))

    def on_snapshot(self, snapshot) -> None:
        self._enqueue(("snapshot", snapshot))

    def on_stats(self, snapshot) -> None:
        self._enqueue(("stats", snapshot))

    def on_log(self, event) -> None:
        self._enqueue(("log", event))

    # ---- queue --------------------------------------------------------------------

    def _enqueue(self, event: tuple[str, Any]) -> None:
        with self._lock:
            if len(self._events) == self._events.maxlen:
                self._evict_one()
            self._events.append(event)

    def _evict_one(self) -> None:
        """Make room: data first, then a log line, state only when nothing else is left."""
        for index, (kind, _payload) in enumerate(self._events):
            if kind == "data":
                del self._events[index]
                self._dropped += 1
                return
        for index, (kind, _payload) in enumerate(self._events):
            if kind == "log":
                del self._events[index]
                self._dropped += 1
                return
        self._events.popleft()
        self._dropped += 1

    @property
    def pending(self) -> int:
        with self._lock:
            return len(self._events)

    @property
    def dropped(self) -> int:
        with self._lock:
            return self._dropped

    # ---- lifecycle ----------------------------------------------------------------

    def start(self) -> None:
        if not self._timer.isActive():
            self._timer.start()

    def stop(self) -> None:
        self._timer.stop()

    # ---- flush (GUI thread only) --------------------------------------------------

    def _flush(self) -> None:
        with self._lock:
            events = list(self._events)
            self._events.clear()
            dropped = self._dropped
            self._dropped = 0
        if not events and not dropped:
            return
        for kind, payload in events:
            if kind == "data":
                self.data_arrived.emit(payload)
            elif kind == "snapshot":
                self.snapshot_changed.emit(payload)
            elif kind == "stats":
                self.stats_updated.emit(payload)
            else:
                self.log_arrived.emit(payload)
        if dropped > 0:
            self.overflow_notice.emit(dropped)
