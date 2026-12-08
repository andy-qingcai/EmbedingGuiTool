"""Sliding-window byte rate meter (deterministic, clock-injected)."""

from __future__ import annotations

from collections import deque


class RateMeter:
    """Bytes-per-second over a sliding time window.

    Pure arithmetic over ``(monotonic_ns, n_bytes)`` samples supplied by the
    caller, so behaviour is fully deterministic under a manual clock. Samples
    older than the window are dropped lazily on ``rate_bps``; an idle meter
    therefore reads ``0.0`` after the window has passed.
    """

    __slots__ = ("_window_ns", "_window_s", "_samples", "_total")

    def __init__(self, window_s: float = 1.0) -> None:
        if isinstance(window_s, bool) or not isinstance(window_s, (int, float)) or window_s <= 0:
            raise ValueError(f"window_s must be a positive number, got {window_s!r}")
        self._window_s = float(window_s)
        self._window_ns = int(window_s * 1_000_000_000)
        self._samples: deque[tuple[int, int]] = deque()
        self._total = 0

    @property
    def window_s(self) -> float:
        return self._window_s

    def add(self, n_bytes: int, monotonic_ns: int) -> None:
        """Account ``n_bytes`` arriving at ``monotonic_ns`` (non-positive counts ignored)."""
        if n_bytes <= 0:
            return
        self._samples.append((monotonic_ns, n_bytes))
        self._total += n_bytes

    def rate_bps(self, monotonic_ns: int) -> float:
        """Bytes per second over the window ending at ``monotonic_ns`` (``0.0`` when idle)."""
        cutoff = monotonic_ns - self._window_ns
        while self._samples and self._samples[0][0] <= cutoff:
            _, n_bytes = self._samples.popleft()
            self._total -= n_bytes
        if not self._samples:
            return 0.0
        return self._total / self._window_s

    def reset(self) -> None:
        """Drop all samples (e.g. when a session reopens)."""
        self._samples.clear()
        self._total = 0
