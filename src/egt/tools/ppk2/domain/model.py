"""Value objects of the PPK2 domain.

Ported from the verified ``ppk2_mcp`` implementation (protocol facts in
``docs/NOTES.md`` were reverse-engineered against Nordic's pc-nrfconnect-ppk and
checked on real hardware). Pure Python: no I/O, no third-party libraries.
"""

from __future__ import annotations

import math
from dataclasses import dataclass
from enum import Enum

from egt.shared.errors import EgtError

VDD_MIN_MV = 800
VDD_MAX_MV = 5000
RANGE_COUNT = 5
LOGIC_CHANNELS = 8
COUNTER_MOD = 64  # MEAS_COUNTER = mask(6, 18)

#: Official ``adcSamplingTimeUs = 10``: the time axis of a capture is built from it.
SAMPLE_RATE_HZ = 100_000.0
SAMPLE_PERIOD_S = 1.0 / SAMPLE_RATE_HZ


class Ppk2Error(EgtError):
    """Base class for every error raised on purpose in the PPK2 context."""


class InvalidSessionState(Ppk2Error):
    """The operation is not allowed in the probe's current state (e.g. set mode before connect)."""


class DeviceNotFound(Ppk2Error):
    """No PPK2 answered on any candidate port."""


class ConfirmationRequired(Ppk2Error):
    """A hardware power operation was requested without the mandatory confirmation."""


class MeasurementMode(Enum):
    """0x11 SET_POWER_MODE parameter (1 = ampere meter, 2 = source meter)."""

    AMPERE = 1
    SOURCE = 2

    @property
    def opcode_param(self) -> int:
        return self.value

    @property
    def label(self) -> str:
        return "电流表 (AMPERE)" if self is MeasurementMode.AMPERE else "源表 (SOURCE)"


@dataclass(frozen=True)
class DeviceIdentity:
    """Device identification and calibration state from the metadata reply."""

    hw_code: int | None
    ia: float | None
    calibrated: bool
    vdd_mv: int
    firmware_mode: int | None
    raw: str


@dataclass(frozen=True)
class CalibrationTable:
    """Conversion coefficients of the 5 current ranges (metadata R/GS/GI/O/S/I/UG).

    ``default()`` holds the values built into the official app, used for missing
    metadata entries (an uncalibrated device converts with them too; the
    ``Calibrated`` flag is reported separately).
    """

    r: tuple[float, ...] = (1031.64, 101.65, 10.15, 0.94, 0.043)
    gs: tuple[float, ...] = (1.0, 1.0, 1.0, 1.0, 1.0)
    gi: tuple[float, ...] = (1.0, 1.0, 1.0, 1.0, 1.0)
    o: tuple[float, ...] = (0.0, 0.0, 0.0, 0.0, 0.0)
    s: tuple[float, ...] = (0.0, 0.0, 0.0, 0.0, 0.0)
    i: tuple[float, ...] = (0.0, 0.0, 0.0, 0.0, 0.0)
    ug: tuple[float, ...] = (1.0, 1.0, 1.0, 1.0, 1.0)

    _FIELDS = ("r", "gs", "gi", "o", "s", "i", "ug")

    def __post_init__(self) -> None:
        for name in CalibrationTable._FIELDS:
            values = getattr(self, name)
            if len(values) != RANGE_COUNT:
                raise ValueError(
                    f"CalibrationTable.{name} needs {RANGE_COUNT} entries, got {len(values)}"
                )

    def overridden(self, name: str, index: int, value: float) -> CalibrationTable:
        """A copy with one coefficient replaced (R = 0 counts as bad calibration, ignored)."""
        if name not in CalibrationTable._FIELDS:
            raise ValueError(f"unknown calibration field {name!r}")
        if name == "r" and float(value) == 0.0:
            return self
        updated = {field: getattr(self, field) for field in CalibrationTable._FIELDS}
        sequence = list(updated[name])
        sequence[index] = float(value)
        updated[name] = tuple(sequence)
        return CalibrationTable(**updated)


@dataclass(frozen=True)
class SourceVoltage:
    """Regulator output voltage, clamped to 800-5000 mV like the official app."""

    millivolts: int

    def __post_init__(self) -> None:
        object.__setattr__(
            self, "millivolts", max(VDD_MIN_MV, min(VDD_MAX_MV, int(self.millivolts)))
        )

    def encoded(self) -> tuple[int, int]:
        """0x0D REGULATOR_SET payload (b1, b2) per the official formula."""
        diff = self.millivolts - VDD_MIN_MV + 32
        return 3 + diff // 256, diff % 256


@dataclass(frozen=True)
class SampleWord:
    """One 4-byte little-endian sample word of the measurement stream."""

    adc14: int
    range: int
    counter: int
    logic: int

    @classmethod
    def from_uint32(cls, word: int) -> SampleWord:
        return cls(
            adc14=(word & 0x3FFF) * 4,  # official convention: the ADC value is used x4
            range=(word >> 14) & 0x7,
            counter=(word >> 18) & 0x3F,
            logic=(word >> 24) & 0xFF,
        )


def counter_gap(previous: int | None, current: int) -> int:
    """Samples missing between two consecutive words (0 = continuous), from the mod-64 counter."""
    if previous is None:
        return 0
    return (current - previous - 1) % COUNTER_MOD


@dataclass(frozen=True)
class CaptureMeta:
    """Metadata of one capture - byte-compatible with ``ppk2_mcp``'s npz ``meta``.

    Keeping the field names identical lets the MCP's offline analysis
    (``analyze_capture``, ``detect_activity_segments``, ...) read captures made
    here, and the other way round.
    """

    capture_id: str  # ASCII: ^[A-Za-z0-9_][A-Za-z0-9._-]*$ (the MCP validates it)
    mode: str
    vdd_mv: int
    sample_rate: float
    n_samples: int
    started_at: float  # wall clock, seconds since the epoch
    duration_s: float
    missed_samples: int
    calibrated: bool
    hw_code: int | None
    path: str = ""

    def to_dict(self) -> dict:
        return dict(self.__dict__)


@dataclass(frozen=True)
class PowerStats:
    """Running power statistics of a measurement (currents in uA, charge in uC, energy in uJ)."""

    n_samples: int = 0  # every sample on the axis, NaN placeholders included
    duration_s: float = 0.0
    #: NaN once samples have arrived of which not one was finite (nothing was
    #: summed); 0.0 only before any sample (the "not started" value).
    mean_ua: float = 0.0
    min_ua: float | None = None
    max_ua: float | None = None
    charge_uc: float = 0.0
    energy_uj: float = 0.0
    missed_samples: int = 0
    measured_rate_hz: float = 0.0

    @property
    def missed_ratio(self) -> float:
        """Fraction of the sample axis that the device's counter reported as lost.

        ``n_samples`` counts every sample *including* the NaN placeholders that
        stand for lost ones, so the fraction is ``missed / n_samples`` - the
        definition of the verified ``ppk2_mcp`` (whose offline analysis reads
        the same captures).
        """
        return self.missed_samples / self.n_samples if self.n_samples else 0.0


def finite_or_none(value: float | None) -> float | None:
    """NaN/Inf become ``None`` (for display and JSON-safe summaries)."""
    if value is None:
        return None
    return float(value) if math.isfinite(value) else None
