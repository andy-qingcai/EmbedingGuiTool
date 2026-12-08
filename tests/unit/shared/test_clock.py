"""Clock tests: the SystemClock ticks and the ManualClock only moves on demand."""

from __future__ import annotations

import time

import pytest

from egt.shared.clock import Clock, ManualClock, SystemClock


class TestSystemClock:
    def test_is_a_clock(self) -> None:
        assert isinstance(SystemClock(), Clock)

    def test_time_moves_forward(self) -> None:
        clock = SystemClock()
        wall, mono = clock.now_ns(), clock.monotonic_ns()
        time.sleep(0.002)
        assert clock.now_ns() > wall
        assert clock.monotonic_ns() > mono


class TestManualClock:
    def test_starts_where_told(self) -> None:
        clock = ManualClock(wall_ns=1_000, mono_ns=7)
        assert clock.now_ns() == 1_000
        assert clock.monotonic_ns() == 7

    def test_time_does_not_move_by_itself(self) -> None:
        clock = ManualClock()
        assert clock.now_ns() == clock.now_ns()

    def test_advance_moves_both_clocks(self) -> None:
        clock = ManualClock(wall_ns=100, mono_ns=10)
        clock.advance(5)
        assert (clock.now_ns(), clock.monotonic_ns()) == (105, 15)

    def test_negative_advance_is_rejected(self) -> None:
        with pytest.raises(ValueError, match=">= 0"):
            ManualClock().advance(-1)

    def test_wall_clock_can_jump_without_touching_monotonic_time(self) -> None:
        clock = ManualClock(wall_ns=100, mono_ns=10)
        clock.set_wall(1_000_000)
        assert (clock.now_ns(), clock.monotonic_ns()) == (1_000_000, 10)
