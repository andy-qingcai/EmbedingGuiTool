"""Display stage, segment 3: worker-thread -> GUI-thread bridge.

The one piece that makes "callbacks arrive on session worker threads" and
"widgets live on the GUI thread" compatible:

* :meth:`SessionBridge.on_records` / ``on_session_changed`` / ``on_stats`` only
  enqueue into a bounded, locked :class:`collections.deque` and return at once.
  They are safe to call from any thread, including the GUI thread itself.
* A :class:`QtCore.QTimer` (default 40 ms, the human "instant" threshold) drains
  the queue on the GUI thread in one batch and emits the Qt signals
  ``records_ready`` / ``session_changed`` / ``stats_updated``.

When the queue overflows, events are dropped and counted, oldest first *within
their kind*: record batches go first (the display is allowed to be lossy as
long as it says so), then stale stats; a state change gives way only when
nothing else is queued. After the next drain a synthetic NOTICE record
("显示跟不上，已丢弃 N 条记录…") is emitted so the user always sees that the
display lagged, and ``overflowed`` tells the owner to re-read the sessions: a
snapshot is one small event among thousands of record batches, and the ERROR
that ends a session is the last one it ever gets. Load and capture are
unaffected - they never pass through this queue.
"""

from __future__ import annotations

import threading
import time
from collections import deque
from collections.abc import Sequence
from typing import Any

from PyQt6.QtCore import QObject, QTimer, pyqtSignal

from egt.tools.serial.domain.stream import Direction, RecordKind, StreamRecord

_FLUSH_INTERVAL_MS = 40
_QUEUE_SIZE = 20_000


class SessionBridge(QObject):
    """SessionListener -> Qt signals, with a bounded queue in between."""

    #: (session_id, records in stream order); may be followed by an overflow notice.
    records_ready = pyqtSignal(str, list)
    #: A snapshot changed (state, error, framing, encoding, capture) or was removed (CLOSED).
    session_changed = pyqtSignal(object)
    #: Periodic rate/counter refresh while data flows.
    stats_updated = pyqtSignal(object)
    #: A drain had to drop events: state the queue carried may be gone, so the
    #: owner re-reads the sessions from the facade. Emitted after that drain's
    #: own signals, on the GUI thread.
    overflowed = pyqtSignal()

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
        # Each event is (kind, payload, weight); weight counts how many "records"
        # the event stands for, so the overflow notice can quote a meaningful N.
        self._events: deque[tuple[str, Any, int]] = deque(maxlen=queue_size)
        self._lock = threading.Lock()
        self._dropped = 0  # record batches, by their record count
        self._dropped_state = 0  # stats and state-change events, one each
        self._last_records_session: str | None = None
        self._timer = QTimer(self)
        self._timer.setInterval(flush_interval_ms)
        self._timer.timeout.connect(self._flush)

    # ---- SessionListener (called on any thread; enqueue only) ----------------

    def on_records(self, session_id: str, records: Sequence[StreamRecord]) -> None:
        items = list(records)
        self._enqueue(("records", (session_id, items), len(items)))

    def on_session_changed(self, snapshot: object) -> None:
        self._enqueue(("session", snapshot, 1))

    def on_stats(self, snapshot: object) -> None:
        self._enqueue(("stats", snapshot, 1))

    # ---- queue ---------------------------------------------------------------

    def _enqueue(self, event: tuple[str, Any, int]) -> None:
        with self._lock:
            if len(self._events) == self._events.maxlen:
                self._evict_one()
            self._events.append(event)
            if event[0] == "records":
                self._last_records_session = event[1][0]

    def _evict_one(self) -> None:
        """Make room for one event: the display's own data goes before its state.

        Record batches first - losing some is the documented deal (ADR-0004), and
        the notice says how many; then stale stats, which a later snapshot
        supersedes anyway. A state change is evicted only when nothing else is
        queued, and then it is the resync that puts the pane right.
        """
        for kind_to_drop in ("records", "stats"):
            for index, (kind, _payload, weight) in enumerate(self._events):
                if kind == kind_to_drop:
                    del self._events[index]
                    if kind == "records":
                        self._dropped += weight
                    else:
                        self._dropped_state += weight
                    return
        _kind, _payload, weight = self._events.popleft()  # nothing but state changes left
        self._dropped_state += weight

    @property
    def pending(self) -> int:
        """Number of events waiting for the next flush."""
        with self._lock:
            return len(self._events)

    @property
    def dropped(self) -> int:
        """Records lost to queue overflow since the last flush."""
        with self._lock:
            return self._dropped

    @property
    def dropped_state(self) -> int:
        """Stats and state-change events lost to queue overflow since the last flush."""
        with self._lock:
            return self._dropped_state

    # ---- lifecycle -----------------------------------------------------------

    def start(self) -> None:
        """Begin flushing on the GUI thread. Idempotent."""
        if not self._timer.isActive():
            self._timer.start()

    def stop(self) -> None:
        """Stop flushing: queued events stay put and no more signals are emitted. Idempotent."""
        self._timer.stop()

    # ---- flush (GUI thread only) ----------------------------------------------

    def _flush(self) -> None:
        with self._lock:
            events = list(self._events)
            self._events.clear()
            dropped = self._dropped
            dropped_state = self._dropped_state
            self._dropped = 0
            self._dropped_state = 0
        if not events and not dropped and not dropped_state:
            return

        batches: dict[str, list[StreamRecord]] = {}
        for kind, payload, _weight in events:
            if kind == "records":
                session_id, records = payload
                batches.setdefault(session_id, []).extend(records)
            elif kind == "session":
                self.session_changed.emit(payload)
            else:
                self.stats_updated.emit(payload)

        for session_id, records in batches.items():
            self.records_ready.emit(session_id, records)

        if dropped or dropped_state:
            self._emit_overflow_notice(dropped, dropped_state)
            # After this drain's own signals: whatever they carried is applied
            # first, then the facade's table has the last word.
            self.overflowed.emit()

    def _emit_overflow_notice(self, dropped: int, dropped_state: int) -> None:
        session_id = self._last_records_session
        if session_id is None:
            return  # no record stream to attach the notice to
        if dropped and dropped_state:
            loss = (
                f"已丢弃 {dropped} 条记录和 {dropped_state} 条状态更新；"
                "载入与落盘不受影响，界面状态已重新同步"
            )
        elif dropped:
            loss = f"已丢弃 {dropped} 条记录；载入与落盘不受影响"
        else:
            loss = f"已丢弃 {dropped_state} 条状态更新；载入与落盘不受影响，界面状态已重新同步"
        notice = StreamRecord(
            seq=-1,  # synthetic: not a processed record, no per-session seq
            session_id=session_id,
            direction=Direction.SYS,
            timestamp_ns=time.time_ns(),
            kind=RecordKind.NOTICE,
            data=b"",
            text=f"⚠ 显示跟不上，{loss}",
        )
        self.records_ready.emit(session_id, [notice])
