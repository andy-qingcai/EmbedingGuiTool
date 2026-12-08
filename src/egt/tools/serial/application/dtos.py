"""Data transfer objects of the serial-tool application layer.

These are the read models the presentation layer (and other tools) consume.
They are immutable snapshots: reading them from any thread is safe.
"""

from __future__ import annotations

from dataclasses import dataclass
from enum import Enum
from pathlib import Path

from egt.tools.serial.domain.config import SerialConfig
from egt.tools.serial.domain.session import SessionState, SessionStatsSnapshot
from egt.tools.serial.domain.stream import FramingMode


class PortKind(str, Enum):
    HARDWARE = "hardware"
    VIRTUAL = "virtual"


@dataclass(frozen=True, slots=True)
class PortInfo:
    """One openable endpoint as listed by a port scanner."""

    device: str  # what goes into SerialConfig.endpoint
    description: str = ""
    hwid: str = ""
    vid: int | None = None
    pid: int | None = None
    serial_number: str | None = None
    manufacturer: str | None = None
    location: str | None = None
    kind: PortKind = PortKind.HARDWARE

    @property
    def display_name(self) -> str:
        """``device - description``; placeholders such as ``n/a`` are dropped."""
        detail = self.description.strip()
        if not detail or detail.lower() in {"n/a", "none", "unknown"}:
            return self.device
        return f"{self.device} - {detail}"


class SessionErrorKind(str, Enum):
    OPEN_FAILED = "open_failed"
    READ_FAILED = "read_failed"
    WRITE_FAILED = "write_failed"
    DEVICE_LOST = "device_lost"
    CAPTURE_FAILED = "capture_failed"
    INTERNAL = "internal"


@dataclass(frozen=True, slots=True)
class SessionErrorInfo:
    """Why a session is in (or went through) the ERROR state."""

    kind: SessionErrorKind
    message: str
    at_ns: int


@dataclass(frozen=True, slots=True)
class CaptureInfo:
    """Where a session's capture lives and how much raw data it holds."""

    raw_path: Path  # lossless framed byte log (.bin)
    text_path: Path  # human-readable lines (.log)
    started_at_ns: int
    bytes_written: int = 0  # payload bytes in the raw log; file/entry framing excluded


@dataclass(frozen=True, slots=True)
class SessionSnapshot:
    """Immutable view of one session at a moment in time."""

    session_id: str
    revision: int  # bumped on every published change; never decreases
    config: SerialConfig
    state: SessionState
    framing: FramingMode
    encoding: str
    stats: SessionStatsSnapshot
    error: SessionErrorInfo | None = None  # last error, kept until the session is removed
    capture: CaptureInfo | None = None  # set while a capture is active (or closing)

    @property
    def display_name(self) -> str:
        return self.config.display_name

    @property
    def is_active(self) -> bool:
        """Whether the service still tracks the session."""
        return self.state.is_active
