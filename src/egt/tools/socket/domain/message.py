"""One line of the network log: received, sent, or a tool notice."""

from __future__ import annotations

from dataclasses import dataclass
from enum import Enum

from egt.shared.codecs import format_hex, safe_decode


class Direction(str, Enum):
    """Where a logged message came from."""

    RX = "rx"
    TX = "tx"
    SYS = "sys"

    @property
    def label(self) -> str:
        """Short tag shown in front of the payload."""
        return self.value.upper()


@dataclass(frozen=True, slots=True)
class NetMessage:
    """An immutable event of the tool's log.

    The payload is always bytes; rendering to text/hex is a pure property so
    the display can switch formats without re-reading the stream.
    """

    direction: Direction
    timestamp_ns: int
    data: bytes

    def __post_init__(self) -> None:
        if not isinstance(self.data, (bytes, bytearray, memoryview)):
            raise TypeError(f"data must be bytes-like, got {type(self.data).__name__}")
        object.__setattr__(self, "data", bytes(self.data))
        if not isinstance(self.timestamp_ns, int):
            raise TypeError("timestamp_ns must be an int")
        if self.timestamp_ns < 0:
            raise ValueError("timestamp_ns must not be negative")

    @property
    def size(self) -> int:
        """Payload length in bytes."""
        return len(self.data)

    @property
    def text(self) -> str:
        """Payload as text (undecodable bytes become U+FFFD; never raises)."""
        return safe_decode(self.data, "utf-8")

    @property
    def hex(self) -> str:
        """Payload as separated uppercase hex pairs."""
        return format_hex(self.data)

    @classmethod
    def system(cls, text: str, timestamp_ns: int) -> NetMessage:
        """A tool notice (connection state, failure, ...) as a log line."""
        return cls(Direction.SYS, timestamp_ns, text.encode("utf-8", errors="replace"))
