"""Data transfer objects of the PPK2 application layer (immutable read models).

``SampleBatch`` is the PROCESSING output of the ingest -> process -> display
pipeline: decoded currents and logic bits, ready for statistics, capture and
the chart. Everything here is stdlib-only (``array`` / ``bytes``).
"""

from __future__ import annotations

from array import array
from dataclasses import dataclass, field
from enum import Enum
from pathlib import Path

from egt.tools.ppk2.domain.model import (
    SAMPLE_RATE_HZ,
    DeviceIdentity,
    MeasurementMode,
    PowerStats,
)


@dataclass(frozen=True, slots=True)
class SampleBatch:
    """A contiguous run of samples produced by one read.

    ``current_ua`` is ``array('f')`` with one entry per sample (NaN marks a
    sample the device's counter reported as lost); ``logic`` holds the 8 logic
    inputs of each sample (one byte, bit 0 = channel 0). Both are treated as
    read-only after construction. ``start_index`` is the sample's position in
    the measurement, so ``start_index / SAMPLE_RATE_HZ`` is its time in seconds.
    """

    start_index: int
    current_ua: array
    logic: bytes
    missed: int
    timestamp_ns: int

    def __post_init__(self) -> None:
        if len(self.current_ua) != len(self.logic):
            raise ValueError(
                f"SampleBatch needs one logic byte per sample: "
                f"{len(self.logic)} logic bytes vs {len(self.current_ua)} currents"
            )

    def __len__(self) -> int:
        return len(self.current_ua)

    @property
    def duration_s(self) -> float:
        return len(self) / SAMPLE_RATE_HZ


class ProbeState(str, Enum):
    """Lifecycle of the probe connection.

    DISCONNECTED -> CONNECTING -> CONNECTED -> STREAMING -> CONNECTED -> ... -> DISCONNECTED
    any failure while connected/streaming -> ERROR (device closed) -> DISCONNECTED
    """

    DISCONNECTED = "disconnected"
    CONNECTING = "connecting"
    CONNECTED = "connected"
    STREAMING = "streaming"
    ERROR = "error"

    @property
    def is_connected(self) -> bool:
        return self in (ProbeState.CONNECTED, ProbeState.STREAMING)


@dataclass(frozen=True, slots=True)
class ProbeInfo:
    """One PPK2 port the discovery found."""

    device: str
    description: str = ""

    @property
    def display_name(self) -> str:
        return f"{self.device} - {self.description}" if self.description else self.device


@dataclass(frozen=True, slots=True)
class ProbeErrorInfo:
    """Why the probe is in (or went through) the ERROR state."""

    kind: str
    message: str
    at_ns: int


@dataclass(frozen=True, slots=True)
class ProbeSnapshot:
    """Immutable view of the probe session at a moment in time."""

    revision: int
    state: ProbeState
    port: str | None = None
    identity: DeviceIdentity | None = None
    mode: MeasurementMode | None = None
    source_mv: int | None = None  # regulator set-point (SOURCE mode)
    dut_power: bool = False
    resistor_range: int | None = None
    spike_filtering: bool = True
    vdd_mv: int = 5000  # VDD used by the conversion (user estimate or metadata)
    stats: PowerStats = field(default_factory=PowerStats)
    capture_path: Path | None = None  # final .npz path (set when a capture is finalised)
    capture_active: bool = False
    capture_id: str | None = None
    error: ProbeErrorInfo | None = None  # last error, kept until the next connect
    #: True when nothing confirms the DUT is unpowered although no connection is
    #: live: the connection ended (or a requested power-off failed) while DUT
    #: power was on, and closing the port does not cut the PPK2's output.
    #: Cleared only by a power command the probe is known to have taken.
    dut_power_may_persist: bool = False

    @property
    def is_calibrated(self) -> bool | None:
        return self.identity.calibrated if self.identity else None
