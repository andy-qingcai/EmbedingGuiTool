"""Domain errors of the HCI-log context (pure Python, no dependencies)."""

from __future__ import annotations

from egt.shared.errors import EgtError


class HciToolError(EgtError):
    """Base class for every error raised on purpose in the HCI-log context."""


class BtsnoopFormatError(HciToolError, ValueError):
    """The file is not a btsnoop log, or uses a version this reader does not know.

    A defect of the file *header*: there is nothing to show. A damaged record
    further in is not an exception - the reader keeps what it could read and
    reports where it stopped (``BtsnoopLog.error``).
    """
