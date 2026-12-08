"""RateMeter tests: sliding window, expiry, determinism, validation."""

from __future__ import annotations

import pytest

from egt.tools.serial.domain.rates import RateMeter

NS = 1_000_000_000


class TestRateMeter:
    def test_empty_meter_reads_zero(self) -> None:
        assert RateMeter().rate_bps(1000) == 0.0

    def test_single_sample_divided_by_window(self) -> None:
        meter = RateMeter(window_s=1.0)
        meter.add(100, 0)
        assert meter.rate_bps(int(0.5 * NS)) == pytest.approx(100.0)

    def test_samples_within_window_accumulate(self) -> None:
        meter = RateMeter(window_s=1.0)
        meter.add(100, 0)
        meter.add(50, int(0.9 * NS))
        assert meter.rate_bps(int(0.95 * NS)) == pytest.approx(150.0)

    def test_idle_past_window_reads_zero(self) -> None:
        meter = RateMeter(window_s=1.0)
        meter.add(500, 0)
        assert meter.rate_bps(int(1.5 * NS)) == 0.0  # expired, not stale-hanging

    def test_samples_expire_exactly_at_window_boundary(self) -> None:
        meter = RateMeter(window_s=1.0)
        meter.add(100, 0)
        meter.add(100, NS)  # exactly one window later
        assert meter.rate_bps(NS) == pytest.approx(100.0)  # first sample (<= cutoff) expired

    def test_custom_window_scales_the_rate(self) -> None:
        meter = RateMeter(window_s=0.5)
        meter.add(200, 0)
        assert meter.rate_bps(int(0.1 * NS)) == pytest.approx(400.0)

    def test_deterministic_under_repeated_queries(self) -> None:
        meter = RateMeter(window_s=1.0)
        meter.add(10, 0)
        first = meter.rate_bps(int(0.2 * NS))
        assert meter.rate_bps(int(0.2 * NS)) == first

    def test_non_positive_adds_are_ignored(self) -> None:
        meter = RateMeter(window_s=1.0)
        meter.add(0, 0)
        meter.add(-5, 0)
        assert meter.rate_bps(1) == 0.0

    def test_reset_clears_samples(self) -> None:
        meter = RateMeter(window_s=1.0)
        meter.add(100, 0)
        meter.reset()
        assert meter.rate_bps(int(0.1 * NS)) == 0.0

    def test_window_property_round_trips(self) -> None:
        assert RateMeter(window_s=2.5).window_s == 2.5

    @pytest.mark.parametrize("bad", [0, -1.0, "x", None, True])
    def test_invalid_window_rejected(self, bad: object) -> None:
        with pytest.raises(ValueError, match="window_s"):
            RateMeter(window_s=bad)  # type: ignore[arg-type]
