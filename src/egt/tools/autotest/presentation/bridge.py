"""Display stage: ``autotest-worker`` thread -> GUI-thread bridge.

The runtime calls listeners on its own thread; widgets live on the GUI thread.
The bridge only enqueues into a bounded, locked deque and a QTimer drains it in
order. Snapshots are the last thing sacrificed on overflow (they carry the
state the controls need); the loss is counted and reported.
"""

from __future__ import annotations

import threading
from collections import deque
from typing import Any

from PyQt6.QtCore import QObject, QTimer, pyqtSignal

_FLUSH_INTERVAL_MS = 40
_QUEUE_SIZE = 512


class AutotestBridge(QObject):
    """``AutotestListener`` -> Qt signals, with a bounded queue in between."""

    snapshot_changed = pyqtSignal(object)
    result_ready = pyqtSignal(object)
    transcript_ready = pyqtSignal(object)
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
            raise ValueError("queue_size must be >= 1")
        if flush_interval_ms < 1:
            raise ValueError("flush_interval_ms must be >= 1")
        self._events: deque[tuple[str, Any]] = deque(maxlen=queue_size)
        self._lock = threading.Lock()
        self._dropped = 0
        self._timer = QTimer(self)
        self._timer.setInterval(flush_interval_ms)
        self._timer.timeout.connect(self._flush)

    # ---- AutotestListener (worker thread; enqueue only) --------------------------

    def on_snapshot(self, snapshot) -> None:  # noqa: ANN001
        self._enqueue(("snapshot", snapshot))

    def on_result(self, result) -> None:  # noqa: ANN001
        self._enqueue(("result", result))

    def on_transcript(self, entry) -> None:  # noqa: ANN001
        self._enqueue(("transcript", entry))

    def _enqueue(self, event: tuple[str, Any]) -> None:
        with self._lock:
            if len(self._events) == self._events.maxlen:
                self._evict_one()
            self._events.append(event)

    def _evict_one(self) -> None:
        for index, (kind, _payload) in enumerate(self._events):
            if kind != "snapshot":
                del self._events[index]
                self._dropped += 1
                return
        self._events.popleft()
        self._dropped += 1

    # ---- lifecycle ---------------------------------------------------------------

    def start(self) -> None:
        if not self._timer.isActive():
            self._timer.start()

    def stop(self) -> None:
        self._timer.stop()

    @property
    def pending(self) -> int:
        with self._lock:
            return len(self._events)

    # ---- flush (GUI thread) ------------------------------------------------------

    def _flush(self) -> None:
        with self._lock:
            events = list(self._events)
            self._events.clear()
            dropped = self._dropped
            self._dropped = 0
        for kind, payload in events:
            if kind == "snapshot":
                self.snapshot_changed.emit(payload)
            elif kind == "result":
                self.result_ready.emit(payload)
            else:
                self.transcript_ready.emit(payload)
        if dropped > 0:
            self.overflow_notice.emit(dropped)
