"""RunningStats tests: accumulation rules, NaN handling, charge/energy, rates.

Pure unit tests: no threads, a ManualClock drives the measured sample rate.
"""

from __future__ import annotations

import math
from array import array
from collections.abc import Iterable

import pytest

from egt.shared.clock import ManualClock
from egt.tools.ppk2.application.dtos import SampleBatch
from egt.tools.ppk2.application.stats import DEFAULT_VDD_MV, RunningStats
from egt.tools.ppk2.domain.model import SAMPLE_RATE_HZ, PowerStats

_NAN = float("nan")


def make_batch(values: Iterable[float], *, missed: int = 0, start_index: int = 0) -> SampleBatch:
    currents = array("f", values)
    return SampleBatch(start_index, currents, bytes(len(currents)), missed, 0)


class TestEmptyAndDefaults:
    def test_initial_snapshot_is_all_zero(self) -> None:
        stats = RunningStats(ManualClock())
        snapshot = stats.snapshot()
        assert snapshot == PowerStats()
        assert snapshot.missed_ratio == 0.0
        assert snapshot.min_ua is None
        assert snapshot.max_ua is None

    def test_default_vdd_is_official_5000(self) -> None:
        assert DEFAULT_VDD_MV == 5000


class TestAccumulation:
    def test_counts_nans_in_n_and_duration(self) -> None:
        stats = RunningStats(ManualClock())
        stats.add(make_batch([1.0, _NAN, 3.0]))
        snapshot = stats.snapshot()
        assert snapshot.n_samples == 3
        assert snapshot.duration_s == pytest.approx(3 / SAMPLE_RATE_HZ)
        assert snapshot.missed_samples == 0

    def test_mean_min_max_ignore_nan(self) -> None:
        stats = RunningStats(ManualClock())
        stats.add(make_batch([10.0, _NAN, 30.0]))
        stats.add(make_batch([_NAN, 20.0]))
        snapshot = stats.snapshot()
        assert snapshot.mean_ua == pytest.approx(20.0)
        assert snapshot.min_ua == pytest.approx(10.0)
        assert snapshot.max_ua == pytest.approx(30.0)

    def test_nan_only_batch_is_a_total_loss_and_has_no_mean(self) -> None:
        """Everything lost is 100 % lost, and the mean of no valid sample is not a
        number - both exactly as the verified ppk2_mcp reports them. (The ratio
        used to divide by ``n + missed``, counting the lost samples twice: a
        total loss read as 50 %. The mean used to be 0.0: a measured zero.)"""
        stats = RunningStats(ManualClock())
        stats.add(make_batch([_NAN, _NAN], missed=2))
        snapshot = stats.snapshot()
        assert snapshot.n_samples == 2
        assert math.isnan(snapshot.mean_ua)
        assert snapshot.min_ua is None
        assert snapshot.max_ua is None
        assert snapshot.missed_samples == 2
        assert snapshot.missed_ratio == pytest.approx(1.0)

    def test_lost_fraction_is_missed_over_n_including_the_placeholders(self) -> None:
        # 98 valid samples + 2 lost ones standing as NaN placeholders on the axis.
        stats = RunningStats(ManualClock())
        stats.add(make_batch([1.0] * 98 + [_NAN, _NAN], missed=2))
        assert stats.snapshot().missed_ratio == pytest.approx(0.02)
        # Half of the axis lost reads as half - not as a third.
        stats = RunningStats(ManualClock())
        stats.add(make_batch([1.0, _NAN] * 50, missed=50))
        assert stats.snapshot().missed_ratio == pytest.approx(0.5)

    def test_charge_and_energy_formulas(self) -> None:
        # charge_uc = sum(I_ua) * 1e-5 ; energy_uj = sum(I_ua) * vdd_v * 1e-5
        clock = ManualClock()
        stats = RunningStats(clock, vdd_mv=3300)
        stats.add(make_batch([1000.0, 2000.0]))
        snapshot = stats.snapshot()
        assert snapshot.charge_uc == pytest.approx(3000.0 * 1e-5)
        assert snapshot.energy_uj == pytest.approx(3000.0 * 3.3 * 1e-5)

    def test_non_finite_infinity_is_ignored_like_nan(self) -> None:
        stats = RunningStats(ManualClock())
        stats.add(make_batch([float("inf"), 5.0]))
        snapshot = stats.snapshot()
        assert snapshot.mean_ua == pytest.approx(5.0)
        assert snapshot.charge_uc == pytest.approx(5.0 * 1e-5)
        assert snapshot.energy_uj == pytest.approx(5.0 * 5.0 * 1e-5)
        assert snapshot.max_ua == pytest.approx(5.0)


class TestVddAndReset:
    def test_set_vdd_changes_energy_for_subsequent_batches(self) -> None:
        stats = RunningStats(ManualClock(), vdd_mv=1000)
        stats.add(make_batch([1000.0]))
        stats.set_vdd_mv(2000)
        stats.add(make_batch([1000.0]))
        snapshot = stats.snapshot()
        assert snapshot.energy_uj == pytest.approx((1000.0 * 1.0 + 1000.0 * 2.0) * 1e-5)
        assert snapshot.charge_uc == pytest.approx(2000.0 * 1e-5)

    def test_reset_clears_everything_but_keeps_configuration(self) -> None:
        clock = ManualClock()
        stats = RunningStats(clock, vdd_mv=3300)
        stats.add(make_batch([5.0]))
        stats.reset()
        snapshot = stats.snapshot()
        assert snapshot == PowerStats()
        # The VDD estimate survives (configuration, not a measurement result).
        stats.add(make_batch([1000.0]))
        assert stats.snapshot().energy_uj == pytest.approx(1000.0 * 3.3 * 1e-5)


class TestMeasuredRate:
    def test_rate_uses_monotonic_time_from_first_batch(self) -> None:
        clock = ManualClock()
        stats = RunningStats(clock)
        stats.add(make_batch(list(range(100))))
        clock.advance(1_000_000_000)  # one real second between the batches
        stats.add(make_batch(list(range(100))))
        snapshot = stats.snapshot()
        assert snapshot.measured_rate_hz == pytest.approx(200.0)

    def test_rate_is_zero_before_any_advance(self) -> None:
        clock = ManualClock()
        stats = RunningStats(clock)
        stats.add(make_batch([1.0]))
        assert stats.snapshot().measured_rate_hz == 0.0

    def test_rate_is_zero_without_samples(self) -> None:
        clock = ManualClock()
        stats = RunningStats(clock)
        clock.advance(1_000_000_000)
        assert stats.snapshot().measured_rate_hz == 0.0

    def test_rate_matches_n_over_elapsed(self) -> None:
        clock = ManualClock()
        stats = RunningStats(clock)
        stats.add(make_batch([1.0] * 50000))
        clock.advance(500_000_000)  # 0.5 s
        assert stats.snapshot().measured_rate_hz == pytest.approx(100000.0)


def test_stats_module_never_holds_nan_in_charge() -> None:
    """One NaN must not poison charge/energy (a whole-capture NaN summary)."""
    stats = RunningStats(ManualClock())
    stats.add(make_batch([_NAN, 1.0, _NAN]))
    snapshot = stats.snapshot()
    assert math.isfinite(snapshot.charge_uc)
    assert math.isfinite(snapshot.energy_uj)
