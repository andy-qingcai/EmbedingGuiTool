"""ADC word -> current conversion with the official spike-filter state machine.

Matches Nordic's pc-nrfconnect-ppk ``getAdcResult`` term by term (docs/NOTES.md):
per-range O/S/I/GS/GI/R/UG coefficients, S/I correction terms using VDD, an
exponential rolling average (alpha = 0.18, alpha5 = 0.06 on range 4), a spike
window of 3 samples after a range switch, and the first 2 samples on range 4
inheriting the previous rolling value. State carries across samples; create a
new instance when a measurement starts (= the official AVERAGE_START reset).
Ported unchanged from the verified ``ppk2_mcp`` implementation.
"""

from __future__ import annotations

from dataclasses import dataclass

from egt.tools.ppk2.domain.model import RANGE_COUNT, CalibrationTable, SampleWord

ADC_MULTIPLIER = 1.8 / 163840.0


@dataclass(frozen=True)
class SpikeFilterParams:
    """Rolling-average coefficients of the official spike filter."""

    alpha: float = 0.18
    alpha5: float = 0.06
    samples: int = 3


class SampleConverter:
    """Stateful converter, one instance per measurement. Output unit: uA."""

    def __init__(
        self,
        calibration: CalibrationTable,
        vdd_mv: int,
        spike_filter: SpikeFilterParams | None = None,
    ) -> None:
        self._cal = calibration
        self._vdd_v = vdd_mv / 1000.0
        self._sf = spike_filter or SpikeFilterParams()
        self._reset()

    def _reset(self) -> None:
        self._rolling_avg: float | None = None
        self._rolling_avg4: float | None = None
        self._prev_range: int | None = None
        self._after_spike = 0
        self._consecutive_range_samples = 0

    def update_vdd(self, vdd_mv: int) -> None:
        """A new VDD estimate for the S/I correction terms (filter state kept).

        Incremental contract extension: lets the application apply a user's
        ``set_vdd`` mid-measurement without discarding the rolling averages,
        which would show up as a fake spike.
        """
        self._vdd_v = int(vdd_mv) / 1000.0

    def convert(self, word: SampleWord) -> float:
        """Convert one sample word to a current in uA."""
        rng = min(word.range, RANGE_COUNT - 1)
        cal = self._cal
        result_wo_gain = (word.adc14 - cal.o[rng]) * (ADC_MULTIPLIER / cal.r[rng])
        amps = cal.ug[rng] * (
            result_wo_gain * (cal.gs[rng] * result_wo_gain + cal.gi[rng])
            + (cal.s[rng] * self._vdd_v + cal.i[rng])
        )
        return self._spike_filter(amps, rng) * 1e6

    def _spike_filter(self, amps: float, rng: int) -> float:
        prev_rolling4 = self._rolling_avg4
        prev_rolling = self._rolling_avg

        self._rolling_avg = (
            amps
            if self._rolling_avg is None
            else self._sf.alpha * amps + (1.0 - self._sf.alpha) * self._rolling_avg
        )
        self._rolling_avg4 = (
            amps
            if self._rolling_avg4 is None
            else self._sf.alpha5 * amps + (1.0 - self._sf.alpha5) * self._rolling_avg4
        )

        if self._prev_range is None:
            self._prev_range = rng

        if self._prev_range != rng or self._after_spike > 0:
            if self._prev_range != rng:
                self._consecutive_range_samples = 0
                self._after_spike = self._sf.samples
            else:
                self._consecutive_range_samples += 1

            if rng == 4:
                if self._consecutive_range_samples < 2:
                    self._rolling_avg4 = prev_rolling4  # type: ignore[assignment]
                    self._rolling_avg = prev_rolling  # type: ignore[assignment]
                amps = self._rolling_avg4  # type: ignore[assignment]
            else:
                amps = self._rolling_avg  # type: ignore[assignment]
            self._after_spike -= 1

        self._prev_range = rng
        return amps
