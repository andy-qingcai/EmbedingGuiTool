"""Display stage, segment 2: worker-thread -> GUI-thread bridge.

The one piece that makes "every listener callback runs on the probe worker
thread" (facade contract) and "widgets live on the GUI thread" compatible:

* :meth:`ProbeBridge.on_samples` / ``on_snapshot`` / ``on_stats`` only enqueue
  into a bounded, locked :class:`collections.deque` and return at once. They
  are safe to call from any thread, including the GUI thread itself.
* A :class:`QtCore.QTimer` (default 40 ms, the human "instant" threshold)
  drains the queue on the GUI thread in order and emits the Qt signals
  ``samples_ready`` / ``snapshot_changed`` / ``stats_updated``.

When the queue overflows, events are dropped and counted; after the next
drain the ``overflow_notice`` signal reports how many display events were
lost. The oldest *sample batch* is sacrificed first - a dropped snapshot
(state, error, capture) would leave the controls stale, so state and stats
events are only evicted when the queue holds nothing else. The measurement
itself and the on-disk capture never pass through this queue - only the
display does - so dropping costs pixels, never data.
"""

from __future__ import annotations

import threading
from collections import deque
from typing import Any

from PyQt6.QtCore import QObject, QTimer, pyqtSignal

from egt.tools.ppk2.application.dtos import ProbeSnapshot, SampleBatch

_FLUSH_INTERVAL_MS = 40
_QUEUE_SIZE = 20_000


class ProbeBridge(QObject):
    """ProbeListener -> Qt signals, with a bounded queue in between."""

    #: One SampleBatch, in stream order; emitted on the GUI thread.
    samples_ready = pyqtSignal(object)
    #: A snapshot changed (state, config, identity, capture or error).
    snapshot_changed = pyqtSignal(object)
    #: Periodic statistics refresh while measuring (about 4 Hz).
    stats_updated = pyqtSignal(object)
    #: Emitted after a drain that had to drop events; the count is cumulative
    #: for that drain cycle only (reset once reported).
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

    # ---- ProbeListener (called on the probe worker thread; enqueue only) -------

    def on_samples(self, batch: SampleBatch) -> None:
        self._enqueue(("samples", batch))

    def on_snapshot(self, snapshot: ProbeSnapshot) -> None:
        self._enqueue(("snapshot", snapshot))

    def on_stats(self, snapshot: ProbeSnapshot) -> None:
        self._enqueue(("stats", snapshot))

    # ---- queue -----------------------------------------------------------------

    def _enqueue(self, event: tuple[str, Any]) -> None:
        with self._lock:
            if len(self._events) == self._events.maxlen:
                self._evict_one()
            self._events.append(event)

    def _evict_one(self) -> None:
        """Make room: the oldest sample batch goes first, state only if it must."""
        for index, (kind, _payload) in enumerate(self._events):
            if kind == "samples":
                del self._events[index]
                self._dropped += 1
                return
        self._events.popleft()  # nothing but state/stats queued: oldest goes
        self._dropped += 1

    @property
    def pending(self) -> int:
        """Number of events waiting for the next flush."""
        with self._lock:
            return len(self._events)

    @property
    def dropped(self) -> int:
        """Display events lost to queue overflow since the last flush."""
        with self._lock:
            return self._dropped

    # ---- lifecycle ---------------------------------------------------------------

    def start(self) -> None:
        """Begin flushing on the GUI thread. Idempotent."""
        if not self._timer.isActive():
            self._timer.start()

    def stop(self) -> None:
        """Stop flushing: queued events stay put and no more signals are emitted. Idempotent."""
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
            if kind == "samples":
                self.samples_ready.emit(payload)
            elif kind == "snapshot":
                self.snapshot_changed.emit(payload)
            else:
                self.stats_updated.emit(payload)
        if dropped > 0:
            self.overflow_notice.emit(dropped)
