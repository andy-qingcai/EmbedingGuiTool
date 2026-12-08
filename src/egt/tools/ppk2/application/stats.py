"""Running power statistics of one measurement (pure Python, no I/O).

The stats accumulator lives in the PROCESSING stage: the probe runner feeds it
one :class:`SampleBatch` at a time and the display reads
:meth:`RunningStats.snapshot` values (``PowerStats``). It never sees bytes or
widgets.

Semantics follow the verified ``ppk2_mcp`` implementation:

* ``n_samples`` counts every sample *including* NaN placeholders (a NaN marks a
  sample the device's mod-64 counter reported as lost), so the lost fraction is
  ``missed_samples / n_samples``.
* Mean / min / max ignore NaN placeholders. Non-finite values (NaN and Inf)
  are skipped everywhere - one poisoned sample must never turn a whole
  capture's summary into NaN. With no finite sample at all, min / max are
  ``None`` and the mean is NaN (0.0 only before any sample has arrived).
* Charge and energy accumulate per finite sample:
  ``charge_uc += current_ua * 1e-5``, ``energy_uj += current_ua * vdd_v * 1e-5``.
* ``duration_s = n_samples / SAMPLE_RATE_HZ`` (the official 10 us sample
  period), independent of wall-clock time.
* ``measured_rate_hz = n_samples / monotonic elapsed since the first batch`` -
  the honest measured rate, unlike the nominal ``duration_s``.
"""

from __future__ import annotations

import math

from egt.shared.clock import Clock, SystemClock
from egt.tools.ppk2.application.dtos import SampleBatch
from egt.tools.ppk2.domain.model import SAMPLE_RATE_HZ, PowerStats

#: Charge unit factor: 1 uA over one 10 us sample period is 1e-5 uC.
_CHARGE_PER_SAMPLE_UA = 1e-5

#: Default conversion voltage until ``set_vdd_mv`` says otherwise (matches the
#: ``ProbeSnapshot`` default and the official app's initial VDD estimate).
DEFAULT_VDD_MV = 5000


class RunningStats:
    """Accumulates :class:`SampleBatch` statistics for one measurement.

    Single-owned: only the probe worker thread calls :meth:`add`; other threads
    read :meth:`snapshot` results that the runner publishes as an immutable
    ``PowerStats`` value.

    :param clock: monotonic time source for the measured sample rate.
    :param vdd_mv: DUT supply voltage used by the energy accumulation; update
        with :meth:`set_vdd_mv` when the user changes the estimate mid-run.
    """

    def __init__(self, clock: Clock | None = None, vdd_mv: int = DEFAULT_VDD_MV) -> None:
        self._clock = clock if clock is not None else SystemClock()
        self._vdd_v = vdd_mv / 1000.0
        self._n_samples = 0
        self._finite_count = 0
        self._total_ua = 0.0
        self._min_ua: float | None = None
        self._max_ua: float | None = None
        self._charge_uc = 0.0
        self._energy_uj = 0.0
        self._missed_samples = 0
        self._first_mono_ns: int | None = None

    # -- feeding (probe worker thread) ---------------------------------------

    def add(self, batch: SampleBatch) -> None:
        """Accumulate one processed batch (NaN placeholders included in ``n``)."""
        if self._first_mono_ns is None:
            self._first_mono_ns = self._clock.monotonic_ns()
        self._n_samples += len(batch)
        self._missed_samples += batch.missed
        total = self._total_ua
        finite = self._finite_count
        charge = self._charge_uc
        energy = self._energy_uj
        low = self._min_ua
        high = self._max_ua
        for current in batch.current_ua:  # array('f') iteration yields floats
            if not math.isfinite(current):  # NaN placeholder (or a blown-up value)
                continue
            finite += 1
            total += current
            charge += current * _CHARGE_PER_SAMPLE_UA
            energy += current * self._vdd_v * _CHARGE_PER_SAMPLE_UA
            if low is None or current < low:
                low = current
            if high is None or current > high:
                high = current
        self._total_ua = total
        self._finite_count = finite
        self._charge_uc = charge
        self._energy_uj = energy
        self._min_ua = low
        self._max_ua = high

    def set_vdd_mv(self, vdd_mv: int) -> None:
        """A new DUT supply estimate; affects energy from the next batch on."""
        self._vdd_v = int(vdd_mv) / 1000.0

    def reset(self) -> None:
        """Forget everything (a fresh measurement starts from zero).

        The clock and the VDD estimate survive: they are configuration, not
        measurement results.
        """
        self._n_samples = 0
        self._finite_count = 0
        self._total_ua = 0.0
        self._min_ua = None
        self._max_ua = None
        self._charge_uc = 0.0
        self._energy_uj = 0.0
        self._missed_samples = 0
        self._first_mono_ns = None

    # -- reading -------------------------------------------------------------

    def snapshot(self) -> PowerStats:
        """The current statistics as an immutable value object."""
        n = self._n_samples
        if self._finite_count:
            mean = self._total_ua / self._finite_count
        elif n:
            # Samples arrived and not one was valid: nothing was summed, so there
            # is no mean. As in ppk2_mcp it is NaN - 0.0 would read as a measured
            # zero current, next to min/max that already say "unknown" (None).
            mean = math.nan
        else:
            mean = 0.0  # nothing has arrived yet: the all-zero "not started" value
        return PowerStats(
            n_samples=n,
            duration_s=n / SAMPLE_RATE_HZ,
            mean_ua=mean,
            min_ua=self._min_ua,
            max_ua=self._max_ua,
            charge_uc=self._charge_uc,
            energy_uj=self._energy_uj,
            missed_samples=self._missed_samples,
            measured_rate_hz=self._measured_rate_hz(),
        )

    def _measured_rate_hz(self) -> float:
        """Samples per second of real (monotonic) time since the first batch."""
        if self._first_mono_ns is None or self._n_samples == 0:
            return 0.0
        elapsed_s = (self._clock.monotonic_ns() - self._first_mono_ns) / 1e9
        if elapsed_s <= 0.0:
            return 0.0  # fake-time tests: no advance between add and snapshot
        return self._n_samples / elapsed_s
