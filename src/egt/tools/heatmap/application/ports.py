"""Outbound ports of the heatmap context: where the bytes come from.

The application layer reads serial sessions and files only through these
protocols. Infrastructure provides the adapters: ``SerialFacadeSource`` wraps
the facade the serial tool publishes (``egt.serial.api``), the file source
reads from disk. Neither is ever imported by the application layer, and
neither knows anything about frames.
"""

from __future__ import annotations

from collections.abc import Callable, Iterator, Sequence
from pathlib import Path
from typing import Protocol

from egt.shared.errors import EgtError
from egt.tools.heatmap.application.dtos import RawChunk, SourceInfo, SourcePort


class SourceError(EgtError):
    """An adapter behind one of the heatmap ports failed (a missing file, a busy port...)."""


Unsubscribe = Callable[[], None]


class RawSourceListener(Protocol):
    """Receives the raw bytes of the sources, in arrival order.

    For a serial session the calls come from *that session's worker thread*,
    synchronously with its own pipeline: a listener must return at once (enqueue
    and go) and must never touch widgets.
    """

    def on_chunks(self, chunks: Sequence[RawChunk]) -> None:
        """One or more chunks of one source, oldest first."""

    def on_source_changed(self, info: SourceInfo) -> None:
        """A source appeared, changed state or went away (``is_open=False``)."""


class SerialSourcePort(Protocol):
    """The serial sessions the heatmap tool may read, as the serial tool publishes them.

    The heatmap tool never owns a port: ``open`` asks the serial service to open
    one, so every port keeps exactly one owner.
    """

    def sessions(self) -> list[SourceInfo]:
        """The alive sessions (opening or open), in the service's creation order. Blocks briefly."""

    def list_ports(self) -> list[SourcePort]:
        """Serial ports a session could be opened on (an enumeration, nothing is opened)."""

    def is_endpoint_busy(self, endpoint: str) -> bool:
        """Whether a session already holds ``endpoint``."""

    def open(self, endpoint: str, *, baudrate: int = 115200, label: str | None = None) -> str:
        """Ask the serial service to open a session and return its source id.

        The port is opened asynchronously: a failure (busy, missing, permission
        denied) arrives later through :meth:`RawSourceListener.on_source_changed`
        with ``is_open=False`` and the reason in ``error``. Raises
        :class:`SourceError` for what can be seen at once (a malformed endpoint,
        a port another session holds, a session the service could not start
        recording) - then there is no session to close.
        """

    def close(self, source_id: str) -> None:
        """Close a session (one this tool opened). Unknown ids are ignored."""

    def subscribe(self, listener: RawSourceListener) -> Unsubscribe:
        """Listen to every session from now on; nothing already past is replayed."""


class FileSourcePort(Protocol):
    """A file as a byte stream, read in chunks so that the caller stays responsive."""

    def size(self, path: Path) -> int:
        """Byte size of ``path``. Raises :class:`SourceError` when it cannot be read."""

    def chunks(self, path: Path, *, max_bytes: int) -> Iterator[bytes]:
        """Yield the file's bytes in blocks of at most a few tens of KiB.

        Raises :class:`SourceError` before the first block when ``path`` does
        not exist or cannot be read, and stops with :class:`SourceError` once
        more than ``max_bytes`` were read.
        """
