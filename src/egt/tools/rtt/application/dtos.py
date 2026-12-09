"""Data transfer objects of the RTT application layer (immutable read models).

``RttDataEvent`` crosses the bridge as raw bytes: decoding for the terminal is
a display concern. ``RttSnapshot`` is what the pane draws (state, channels,
counters, last error); it is replaced, never mutated.
"""

from __future__ import annotations

from dataclasses import dataclass
from enum import Enum

from egt.tools.rtt.domain.layout import DIRECTION_DOWN, DIRECTION_UP


class RttState(str, Enum):
    """Where the session is; the pane maps each value to a badge."""

    DISCONNECTED = "disconnected"
    CONNECTING = "connecting"
    CONNECTED = "connected"
    SCANNING = "scanning"
    STREAMING = "streaming"
    ERROR = "error"


@dataclass(frozen=True, slots=True)
class RttChannelInfo:
    """One channel as the display lists it."""

    index: int
    direction: str
    name: str
    size: int

    @property
    def is_up(self) -> bool:
        return self.direction == DIRECTION_UP

    @property
    def is_down(self) -> bool:
        return self.direction == DIRECTION_DOWN


@dataclass(frozen=True, slots=True)
class RttDataEvent:
    """Bytes read from one up channel in one poll (raw, not decoded)."""

    channel: int
    timestamp_ns: int
    data: bytes


@dataclass(frozen=True, slots=True)
class RttLogEvent:
    """A line for the pane's status area; ``level`` is ``info``/``warning``/``error``."""

    timestamp_ns: int
    level: str
    message: str


@dataclass(frozen=True, slots=True)
class RttSnapshot:
    """Immutable view of the RTT session at a moment in time."""

    revision: int = 0
    state: RttState = RttState.DISCONNECTED
    host: str = "127.0.0.1"
    port: int = 2331
    connected: bool = False
    #: Address of the control block and the pointer width the parser chose.
    control_block: int | None = None
    pointer_size: int | None = None
    up_channels: tuple[RttChannelInfo, ...] = ()
    down_channels: tuple[RttChannelInfo, ...] = ()
    streaming: bool = False
    rx_bytes: int = 0
    tx_bytes: int = 0
    polls: int = 0
    #: Last failure; cleared by the next request that succeeds.
    error: str | None = None

    @property
    def channels(self) -> tuple[RttChannelInfo, ...]:
        return self.up_channels + self.down_channels
