"""Outbound ports of the HCI-log context: where a log file comes from.

The application layer reads through this protocol only; the only adapter today
reads from disk (:mod:`egt.tools.hci.infrastructure.file_source`). Keeping the
read out of the application layer is what lets the service be tested without a
file system and keeps the layering check green.
"""

from __future__ import annotations

from collections.abc import Callable
from pathlib import Path
from typing import Protocol, runtime_checkable

from egt.shared.errors import EgtError

Unsubscribe = Callable[[], None]


class HciFileError(EgtError):
    """A log file cannot be read (missing, a directory, empty, too large...)."""


@runtime_checkable
class HciFilePort(Protocol):
    """Reads a log file; sizes are checked before anything is read."""

    def size(self, path: Path) -> int:
        """The file's size in bytes. Raises :class:`HciFileError` when unknown."""

    def read(self, path: Path, *, max_bytes: int) -> bytes:
        """The whole file, refusing one larger than ``max_bytes``."""
