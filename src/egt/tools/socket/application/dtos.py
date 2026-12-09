"""Data transfer objects of the socket context, as the display sees them.

The display imports this module (and the facade), never the domain or the
runtime directly. These names are re-exported on purpose so the pane keeps one
import surface.
"""

from __future__ import annotations

from dataclasses import dataclass

from egt.tools.socket.domain.endpoint import Endpoint
from egt.tools.socket.domain.message import Direction, NetMessage
from egt.tools.socket.domain.mode import NetMode
from egt.tools.socket.domain.state import NetState


@dataclass(frozen=True, slots=True)
class NetSnapshot:
    """Published state of the tool: lifecycle, endpoint, counters, last error."""

    revision: int = 0
    state: NetState = NetState.IDLE
    mode: NetMode | None = None
    endpoint: Endpoint | None = None
    peer: str | None = None
    error: str | None = None
    rx_bytes: int = 0
    tx_bytes: int = 0

    @property
    def is_active(self) -> bool:
        """Whether a socket is owned right now (connecting counts)."""
        return self.state.is_active

    @property
    def can_send(self) -> bool:
        """Whether the send controls may be enabled."""
        return self.state.can_send


__all__ = [
    "Direction",
    "Endpoint",
    "NetMessage",
    "NetMode",
    "NetSnapshot",
    "NetState",
]
