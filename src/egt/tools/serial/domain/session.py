"""Session lifecycle state, statistics and the session aggregate (serial-tool domain)."""

from __future__ import annotations

from dataclasses import dataclass, replace
from enum import Enum

from egt.tools.serial.domain.config import SerialConfig
from egt.tools.serial.domain.errors import InvalidTransitionError

# Lifecycle (edges are the only legal transitions; anything else is a bug):
#
#     CLOSED ──open──▶ OPENING ──ok───▶ OPEN
#                       │               │
#                    failed         error / device lost
#                       ▼               ▼
#                     ERROR ◀─────────ERROR
#
#     OPENING | OPEN | ERROR ──close──▶ CLOSING ──▶ CLOSED
#
# In ERROR the transport is already closed; the session stays listed so the
# user can read what happened, until it is closed like any other session.


class SessionState(str, Enum):
    CLOSED = "closed"
    OPENING = "opening"
    OPEN = "open"
    CLOSING = "closing"
    ERROR = "error"

    @property
    def is_active(self) -> bool:
        """Whether the session is known to the session service (anything but CLOSED)."""
        return self is not SessionState.CLOSED

    @property
    def can_send(self) -> bool:
        return self is SessionState.OPEN


@dataclass(frozen=True, slots=True)
class SessionStatsSnapshot:
    """Immutable copy of a session's counters, safe to read from any thread."""

    rx_bytes: int = 0
    tx_bytes: int = 0
    rx_chunks: int = 0
    tx_chunks: int = 0
    rx_records: int = 0
    tx_records: int = 0
    errors: int = 0
    rx_rate_bps: float = 0.0
    tx_rate_bps: float = 0.0
    opened_at_ns: int | None = None
    last_rx_ns: int | None = None
    last_tx_ns: int | None = None

    def with_rates(self, *, rx_rate_bps: float, tx_rate_bps: float) -> SessionStatsSnapshot:
        return replace(self, rx_rate_bps=rx_rate_bps, tx_rate_bps=tx_rate_bps)


@dataclass(frozen=True, slots=True)
class SessionFailure:
    """What put a session into ERROR (domain-level, so the aggregate stays self-contained)."""

    kind: str  # maps 1:1 onto application.dtos.SessionErrorKind values
    message: str  # user-visible (Chinese), shown as-is in the UI
    at_ns: int


@dataclass
class SessionStats:
    """Mutable counters of one session. Only the owner (worker) thread writes them."""

    rx_bytes: int = 0
    tx_bytes: int = 0
    rx_chunks: int = 0
    tx_chunks: int = 0
    rx_records: int = 0
    tx_records: int = 0
    errors: int = 0
    opened_at_ns: int | None = None
    last_rx_ns: int | None = None
    last_tx_ns: int | None = None

    def snapshot(self, rx_rate_bps: float = 0.0, tx_rate_bps: float = 0.0) -> SessionStatsSnapshot:
        """Immutable copy with the current rates filled in (safe to cross threads)."""
        return SessionStatsSnapshot(
            rx_bytes=self.rx_bytes,
            tx_bytes=self.tx_bytes,
            rx_chunks=self.rx_chunks,
            tx_chunks=self.tx_chunks,
            rx_records=self.rx_records,
            tx_records=self.tx_records,
            errors=self.errors,
            rx_rate_bps=rx_rate_bps,
            tx_rate_bps=tx_rate_bps,
            opened_at_ns=self.opened_at_ns,
            last_rx_ns=self.last_rx_ns,
            last_tx_ns=self.last_tx_ns,
        )

    def record_rx(self, n_bytes: int, n_records: int, now_ns: int) -> None:
        self.rx_bytes += n_bytes
        self.rx_records += n_records
        self.last_rx_ns = now_ns

    def record_tx(self, n_bytes: int, n_records: int, now_ns: int) -> None:
        self.tx_bytes += n_bytes
        self.tx_records += n_records
        self.last_tx_ns = now_ns

    def record_rx_chunk(self) -> None:
        self.rx_chunks += 1

    def record_tx_chunk(self) -> None:
        self.tx_chunks += 1

    def record_error(self) -> None:
        self.errors += 1


class SerialSession:
    """Aggregate root of one serial session: identity, config, lifecycle, counters.

    State machine (the edges below are the only legal transitions; anything
    else raises :class:`InvalidTransitionError` - a programming error)::

        CLOSED --mark_opening--> OPENING --mark_opened--> OPEN
                                  |                          |
                                  | mark_failure         mark_failure
                                  v                          v
                                 ERROR <---------------------
        OPENING | OPEN | ERROR --mark_closing--> CLOSING --mark_closed--> CLOSED

    ``mark_failure`` also bumps ``stats.errors``; in ERROR the transport is
    already closed and the session stays listed until it is closed like any
    other. Counting methods (``record_rx``/``record_tx``/...) are unconditional.
    """

    def __init__(self, session_id: str, config: SerialConfig) -> None:
        self.session_id = session_id
        self.config = config
        self.state = SessionState.CLOSED
        self.stats = SessionStats()
        self.failure: SessionFailure | None = None

    # -- lifecycle transitions ---------------------------------------------

    def mark_opening(self) -> None:
        self._require({SessionState.CLOSED}, "mark_opening")
        self.state = SessionState.OPENING

    def mark_opened(self, now_ns: int) -> None:
        self._require({SessionState.OPENING}, "mark_opened")
        self.state = SessionState.OPEN
        self.stats.opened_at_ns = now_ns

    def mark_closing(self) -> None:
        self._require({SessionState.OPENING, SessionState.OPEN, SessionState.ERROR}, "mark_closing")
        self.state = SessionState.CLOSING

    def mark_closed(self) -> None:
        self._require({SessionState.CLOSING}, "mark_closed")
        self.state = SessionState.CLOSED

    def mark_failure(self, kind: str, message: str, now_ns: int) -> None:
        """Enter ERROR from OPENING or OPEN; records the failure and bumps ``errors``."""
        self._require({SessionState.OPENING, SessionState.OPEN}, "mark_failure")
        self.state = SessionState.ERROR
        self.failure = SessionFailure(kind=str(kind), message=message, at_ns=now_ns)
        self.stats.record_error()

    # -- counting ----------------------------------------------------------

    def record_rx(self, n_bytes: int, n_records: int, now_ns: int) -> None:
        self.stats.record_rx(n_bytes, n_records, now_ns)

    def record_tx(self, n_bytes: int, n_records: int, now_ns: int) -> None:
        self.stats.record_tx(n_bytes, n_records, now_ns)

    def record_rx_chunk(self) -> None:
        self.stats.record_rx_chunk()

    def record_tx_chunk(self) -> None:
        self.stats.record_tx_chunk()

    # -- internals ---------------------------------------------------------

    def _require(self, allowed: set[SessionState], action: str) -> None:
        if self.state not in allowed:
            legal = "/".join(sorted(s.value for s in allowed))
            raise InvalidTransitionError(
                f"非法状态迁移：当前状态 {self.state.value!r} 不允许执行 {action}（仅限 {legal}）"
            )
