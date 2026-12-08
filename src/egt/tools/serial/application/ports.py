"""Outbound ports of the serial-tool context: interfaces the inner layers own.

This is the INGESTION boundary of the ingest -> process -> display split. The
application layer talks to the outside world only through these protocols;
infrastructure adapters implement them (pyserial, virtual transports, files).
"""

from __future__ import annotations

from enum import Enum
from typing import Protocol

from egt.shared.errors import EgtError
from egt.tools.serial.application.dtos import CaptureInfo, PortInfo
from egt.tools.serial.domain.config import SerialConfig
from egt.tools.serial.domain.stream import DataChunk, StreamRecord


class PortError(EgtError):
    """An adapter behind one of the serial-tool ports failed."""


class TransportErrorKind(str, Enum):
    """Why a transport call failed. The kind is what the session reports; text is detail."""

    OPEN_FAILED = "open_failed"  # endpoint missing, busy, permission denied, bad parameters
    READ_FAILED = "read_failed"
    WRITE_FAILED = "write_failed"
    DEVICE_LOST = "device_lost"  # unplugged / connection gone: not recoverable
    TIMEOUT = "timeout"  # a bounded call gave up (e.g. write blocked by flow control)
    UNSUPPORTED = "unsupported"  # the backend cannot serve this endpoint or config


class TransportError(PortError):
    """A transport operation failed. Always carries an explicit ``kind``."""

    def __init__(
        self,
        kind: TransportErrorKind | str,
        message: str,
        cause: BaseException | None = None,
    ) -> None:
        super().__init__(message)
        self.kind = TransportErrorKind(kind)
        self.message = message
        self.cause = cause


class PortScanError(PortError):
    """Port enumeration failed."""


class CaptureError(PortError):
    """A capture (on-disk log) could not be created, written or closed."""


class Transport(Protocol):
    """Ingestion port: moves raw bytes between a session and an endpoint.

    A transport never interprets bytes. Contract:

    * Ownership - ``open`` may be called on any thread; afterwards every method is
      called from the session's worker thread only, never concurrently.
    * ``read`` blocks for at most ``timeout`` seconds and returns whatever arrived,
      up to ``max_bytes``. ``b""`` means "nothing arrived": a timeout, which is
      neither an error nor end of stream.
    * ``write`` returns only after ``data`` is fully handed to the endpoint, or
      raises. Partial writes are the transport's problem, not the caller's.
    * ``close`` is idempotent and safe on a transport that was never opened or
      failed to open.
    * Every failure raises :class:`TransportError` with an explicit ``kind``.
    """

    @property
    def endpoint(self) -> str:
        """Identifier shown to the user (device path or URL)."""

    @property
    def is_open(self) -> bool: ...

    def open(self) -> None: ...

    def read(self, timeout: float, max_bytes: int = 65536) -> bytes: ...

    def write(self, data: bytes) -> int: ...

    def close(self) -> None: ...


class TransportFactory(Protocol):
    """Creates the transport backend suitable for a config. Does not open anything."""

    def supports(self, endpoint: str) -> bool:
        """Whether this factory can serve ``endpoint``."""

    def create(self, config: SerialConfig) -> Transport:
        """Build a closed transport. Raises ``TransportError(UNSUPPORTED)`` or ``ConfigError``."""


class PortScanner(Protocol):
    """Enumerates the endpoints a user may open."""

    def list_ports(self) -> list[PortInfo]:
        """Hardware and well-known virtual ports. Raises :class:`PortScanError`."""


class CaptureSink(Protocol):
    """One session's on-disk capture: lossless raw bytes plus a human-readable text log.

    All methods are called from the session's worker thread, in stream order.
    """

    @property
    def info(self) -> CaptureInfo:
        """Paths and the byte counter, refreshed on every call."""

    def write_chunk(self, chunk: DataChunk) -> None:
        """Append raw bytes to the lossless log."""

    def write_record(self, record: StreamRecord) -> None:
        """Append one record as a text line (notices included)."""

    def flush(self) -> None: ...

    def close(self) -> None: ...


class CaptureStore(Protocol):
    """Creates capture sinks under ``<workspace>/sessions/serial_<timestamp>/``.

    Adapters are constructed with a base directory and a :class:`Clock` so that
    file names are deterministic in tests.
    """

    def create(self, session_id: str, label: str) -> CaptureSink:
        """Create the files for one session's capture. Raises :class:`CaptureError`."""
