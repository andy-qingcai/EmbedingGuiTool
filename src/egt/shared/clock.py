"""Time source port (shared kernel).

Anything whose behaviour depends on the time takes a ``Clock`` instead of
calling ``time`` directly, so tests can drive it deterministically.
"""

from __future__ import annotations

import time
from typing import Protocol, runtime_checkable


@runtime_checkable
class Clock(Protocol):
    """Read-only time source."""

    def now_ns(self) -> int:
        """Wall-clock time in nanoseconds since the epoch (``time.time_ns`` semantics)."""

    def monotonic_ns(self) -> int:
        """Monotonic time in nanoseconds; only differences between reads are meaningful."""


class SystemClock:
    """The real clock, backed by ``time``."""

    def now_ns(self) -> int:
        return time.time_ns()

    def monotonic_ns(self) -> int:
        return time.monotonic_ns()


class ManualClock:
    """Deterministic clock for tests: time only moves when ``advance`` is called."""

    __slots__ = ("_mono_ns", "_wall_ns")

    def __init__(
        self,
        wall_ns: int = 1_700_000_000_000_000_000,
        mono_ns: int = 0,
    ) -> None:
        self._wall_ns = wall_ns
        self._mono_ns = mono_ns

    def now_ns(self) -> int:
        return self._wall_ns

    def monotonic_ns(self) -> int:
        return self._mono_ns

    def advance(self, delta_ns: int) -> None:
        """Move both clocks forward by ``delta_ns`` (must be >= 0)."""
        if delta_ns < 0:
            raise ValueError("delta_ns must be >= 0")
        self._wall_ns += delta_ns
        self._mono_ns += delta_ns

    def set_wall(self, wall_ns: int) -> None:
        """Jump wall-clock time only (simulates NTP adjustments)."""
        self._wall_ns = wall_ns
