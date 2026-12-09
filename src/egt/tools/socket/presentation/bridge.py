"""Display stage, segment 2: socket-worker thread -> GUI-thread bridge.

The runtime calls listeners on its own thread; widgets live on the GUI thread.
The bridge only enqueues into a bounded, locked deque in ``on_message`` /
``on_snapshot`` and a :class:`QtCore.QTimer` drains it in order on the GUI
thread, emitting ``message_ready`` / ``snapshot_changed``.

On overflow the oldest *message* is sacrificed first; a snapshot carries the
state and error the controls need, so it is evicted only when nothing else is
queued. The loss is counted and reported through ``overflow_notice``.
"""

from __future__ import annotations

import threading
from collections import deque
from typing import Any

from PyQt6.QtCore import QObject, QTimer, pyqtSignal

_FLUSH_INTERVAL_MS = 40
_QUEUE_SIZE = 256


class SocketBridge(QObject):
    """NetListener -> Qt signals, with a bounded queue in between."""

    #: One NetMessage, in stream order; emitted on the GUI thread.
    message_ready = pyqtSignal(object)
    #: State, endpoint, counters or last error changed.
    snapshot_changed = pyqtSignal(object)
    #: Emitted after a drain that had to drop events; the count is per drain cycle.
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

    # ---- NetListener (worker thread; enqueue only) -------------------------------

    def on_message(self, message) -> None:  # noqa: ANN001 - NetListener
        self._enqueue(("message", message))

    def on_snapshot(self, snapshot) -> None:  # noqa: ANN001 - NetListener
        self._enqueue(("snapshot", snapshot))

    # ---- queue -------------------------------------------------------------------

    def _enqueue(self, event: tuple[str, Any]) -> None:
        with self._lock:
            if len(self._events) == self._events.maxlen:
                self._evict_one()
            self._events.append(event)

    def _evict_one(self) -> None:
        for index, (kind, _payload) in enumerate(self._events):
            if kind == "message":
                del self._events[index]
                self._dropped += 1
                return
        self._events.popleft()  # only state queued: the oldest goes
        self._dropped += 1

    @property
    def pending(self) -> int:
        with self._lock:
            return len(self._events)

    @property
    def dropped(self) -> int:
        """Display events lost since the last flush."""
        with self._lock:
            return self._dropped

    # ---- lifecycle ---------------------------------------------------------------

    def start(self) -> None:
        """Begin flushing on the GUI thread. Idempotent."""
        if not self._timer.isActive():
            self._timer.start()

    def stop(self) -> None:
        """Stop flushing; queued events stay put and no more signals are emitted."""
        self._timer.stop()

    # ---- flush (GUI thread only) -----------------------------------------------

    def _flush(self) -> None:
        with self._lock:
            events = list(self._events)
            self._events.clear()
            dropped = self._dropped
            self._dropped = 0
        if not events and not dropped:
            return
        for kind, payload in events:
            if kind == "message":
                self.message_ready.emit(payload)
            else:
                self.snapshot_changed.emit(payload)
        if dropped > 0:
            self.overflow_notice.emit(dropped)
