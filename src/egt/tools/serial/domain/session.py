"""Session lifecycle state and the statistics read model (serial-tool domain)."""

from __future__ import annotations

from dataclasses import dataclass, replace
from enum import Enum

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
