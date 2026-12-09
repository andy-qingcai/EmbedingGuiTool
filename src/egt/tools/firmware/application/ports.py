"""Outbound ports and request errors of the firmware application layer.

The application layer never opens a file: it asks a :class:`FileReaderPort`.
The production adapter (``egt.tools.firmware.infrastructure.file_reader``)
enforces the size limit and classifies path errors; tests hand in an in-memory
reader. ``MAX_FILE_BYTES`` is policy, so it lives here next to the port.
"""

from __future__ import annotations

from typing import Protocol, runtime_checkable

#: A compiler image or map larger than this is refused instead of being read.
MAX_FILE_BYTES = 64 << 20


class FirmwareRequestError(ValueError):
    """A request the service refuses before any work is posted."""


class FileReadError(FirmwareRequestError):
    """The file could not be read; the Chinese message names the path and reason."""


@runtime_checkable
class FileReaderPort(Protocol):
    """Reads a whole file, refusing paths that are missing, unreadable or too large."""

    def read(self, path: str) -> bytes: ...
