"""Display stage, segment 2: hci-worker thread -> GUI-thread bridge.

The listener contract says every callback runs on the hci worker thread; Qt
widgets live on the GUI thread. The bridge is the one piece that makes both
true:

* ``on_snapshot`` / ``on_progress`` only enqueue into a bounded, locked
  :class:`collections.deque` and return at once.
* A :class:`QTimer` (default 40 ms) drains the queue on the GUI thread and
  emits ``snapshot_changed`` / ``progress_updated``.

On overflow the oldest *progress* event goes first (the next one carries a
newer count anyway); a snapshot is only dropped when nothing else is queued,
and the ``overflow_notice`` signal then says how many events were lost.
"""

from __future__ import annotations

import threading
from collections import deque
from typing import Any

from PyQt6.QtCore import QObject, QTimer, pyqtSignal

_FLUSH_INTERVAL_MS = 40
_QUEUE_SIZE = 256


class HciBridge(QObject):
    """HciListener -> Qt signals, with a bounded queue in between."""

    #: One ``HciSnapshot``: state, counters, filter result or error changed.
    snapshot_changed = pyqtSignal(object)
    #: One ``HciSnapshot`` during a load (throttled by the worker).
    progress_updated = pyqtSignal(object)
    #: Emitted after a drain that had to drop events; the count is per drain.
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

    # ---- HciListener (called on the hci worker thread; enqueue only) --------------

    def on_snapshot(self, snapshot) -> None:  # noqa: ANN001 - HciSnapshot
        self._enqueue(("snapshot", snapshot))

    def on_progress(self, snapshot) -> None:  # noqa: ANN001 - HciSnapshot
        self._enqueue(("progress", snapshot))

    # ---- queue -------------------------------------------------------------------

    def _enqueue(self, event: tuple[str, Any]) -> None:
        with self._lock:
            if len(self._events) == self._events.maxlen:
                self._evict_one()
            self._events.append(event)

    def _evict_one(self) -> None:
        """Make room: the oldest progress update goes first, state only if it must."""
        for index, (kind, _payload) in enumerate(self._events):
            if kind == "progress":
                del self._events[index]
                self._dropped += 1
                return
        self._events.popleft()  # nothing but state queued: oldest goes
        self._dropped += 1

    @property
    def pending(self) -> int:
        with self._lock:
            return len(self._events)

    @property
    def dropped(self) -> int:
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

    # ---- flush (GUI thread only) -------------------------------------------------

    def _flush(self) -> None:
        with self._lock:
            events = list(self._events)
            self._events.clear()
            dropped = self._dropped
            self._dropped = 0
        if not events and not dropped:
            return
        for kind, payload in events:
            if kind == "snapshot":
                self.snapshot_changed.emit(payload)
            else:
                self.progress_updated.emit(payload)
        if dropped > 0:
            self.overflow_notice.emit(dropped)
