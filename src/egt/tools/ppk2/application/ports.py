"""Outbound ports of the PPK2 context: the INGESTION boundary and the capture boundary.

The application layer talks to the device and to disk only through these
protocols. Infrastructure provides the pyserial byte channel, a byte-level mock
device and the npz capture; the real gateway logic runs unchanged on top of
either byte channel (same design as the verified ``ppk2_mcp``).
"""

from __future__ import annotations

from collections.abc import Callable
from enum import Enum
from pathlib import Path
from typing import Protocol

from egt.shared.errors import EgtError
from egt.tools.ppk2.application.dtos import SampleBatch
from egt.tools.ppk2.domain.model import (
    CalibrationTable,
    CaptureMeta,
    DeviceIdentity,
    MeasurementMode,
    SourceVoltage,
)


class PortError(EgtError):
    """An adapter behind one of the PPK2 ports failed."""


class GatewayErrorKind(str, Enum):
    """Why a gateway call failed."""

    OPEN_FAILED = "open_failed"  # port missing, busy, no metadata reply
    IO = "io"  # read/write failed
    TIMEOUT = "timeout"  # a bounded call gave up (e.g. metadata never ended)
    DEVICE_LOST = "device_lost"  # port vanished / stream died: not recoverable


class GatewayError(PortError):
    """A gateway operation failed. Always carries an explicit ``kind``."""

    def __init__(
        self,
        kind: GatewayErrorKind | str,
        message: str,
        cause: BaseException | None = None,
    ) -> None:
        super().__init__(message)
        self.kind = GatewayErrorKind(kind)
        self.message = message
        self.cause = cause


class CaptureError(PortError):
    """A capture could not be created, appended to or finalised."""


class SerialBytePort(Protocol):
    """Raw byte channel to one PPK2 serial port (USB CDC). No PPK2 semantics here."""

    def write(self, data: bytes) -> int: ...

    def read(self, size: int = 1) -> bytes:
        """Blocking read bounded by the port-level timeout; returns what arrived."""

    @property
    def in_waiting(self) -> int: ...

    def reset_input_buffer(self) -> None: ...

    def close(self) -> None: ...


#: Opens the byte channel of ``port`` with the given read timeout in seconds.
SerialPortFactory = Callable[[str, float], SerialBytePort]


class ProbeGateway(Protocol):
    """One PPK2: discovery, connection, commands and the raw measurement stream.

    Ownership: after ``open`` every method is called from the probe worker thread
    only. An adapter failure raises :class:`GatewayError` with an explicit
    ``kind``; calling a method in the wrong session state (nothing open, a
    mode change while streaming) raises ``InvalidSessionState`` instead - that
    is a caller bug, not a device failure. The gateway never converts samples
    - it moves bytes and command frames.
    """

    def discover(self) -> list[str]:
        """Serial ports that answer 0x19 with metadata (probing, may take a moment)."""

    def open(self, port: str) -> None:
        """Open the port and read the metadata. Raises ``GatewayError(OPEN_FAILED)``."""

    def close(self) -> None: ...

    @property
    def is_connected(self) -> bool: ...

    @property
    def identity(self) -> DeviceIdentity | None: ...

    @property
    def calibration(self) -> CalibrationTable: ...

    def set_mode(self, mode: MeasurementMode) -> None: ...

    def set_source_voltage(self, voltage: SourceVoltage) -> None: ...

    def set_dut_power(self, on: bool) -> None: ...

    def set_resistor_range(self, rng: int | None) -> None:
        """Lock range 0-4; ``None`` returns to auto ranging (re-issues the mode)."""

    def set_spike_filtering(self, on: bool) -> None: ...

    def start_stream(self) -> None: ...

    def stop_stream(self) -> None: ...

    def read_stream(self, max_bytes: int, timeout: float) -> bytes:
        """Read up to ``max_bytes`` of stream, waiting at most ``timeout`` seconds."""


class CaptureWriter(Protocol):
    """One measurement's on-disk capture being written.

    All methods are called from the probe worker thread, in stream order.
    """

    @property
    def meta(self) -> CaptureMeta:
        """Metadata known so far (counts refreshed on every access)."""

    def append(self, batch: SampleBatch) -> None:
        """Persist one batch immediately: a crash loses at most the last batch."""

    def update_meta(self, **fields) -> None:
        """Adopt caller-authoritative metadata fields (incremental extension).

        The application owns facts the writer cannot derive from batches: the
        measured sample rate (monotonic time from the first byte), the missed
        sample total, mode / VDD / calibration flags. Called at least once
        before :meth:`finalize`; every keyword must be a :class:`CaptureMeta`
        field name (the writer owns ``n_samples`` / ``duration_s`` and may
        recompute them from what is actually on disk). Unknown fields raise
        ``ValueError``.
        """

    def finalize(self) -> Path:
        """Complete the capture and return the ``.npz`` path. Raises ``CaptureError``."""

    def abort(self) -> None:
        """Give up on this capture; partial data stays recoverable if possible."""


class CaptureRepository(Protocol):
    """Creates captures under ``<workspace>/sessions/ppk2_<timestamp>/``."""

    def start(self, meta: CaptureMeta) -> CaptureWriter:
        """Start a new capture. Raises :class:`CaptureError` when nothing can be written."""
