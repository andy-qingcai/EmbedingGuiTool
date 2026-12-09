"""Errors of the firmware analysis domain.

They are ``ValueError`` subclasses so the application layer can let them out
unchanged and the display layer can show their Chinese message verbatim. A
``MapError`` carries the line it was found on; the message already names it.
"""

from __future__ import annotations


class FirmwareError(ValueError):
    """Base class of the user-facing firmware analysis failures."""


class ElfError(FirmwareError):
    """The bytes are not a readable ELF file (bad magic, truncated, bad fields)."""


class MapError(FirmwareError):
    """The text is not a readable GNU ld map file.

    ``line`` is the 1-based source line the parser stopped at; it is also part
    of the message, so a message can be shown without further formatting.
    """

    def __init__(self, message: str, *, line: int | None = None) -> None:
        self.line = line
        text = message if line is None else f"{message}（第 {line} 行）"
        super().__init__(text)


class DiffError(FirmwareError):
    """Two reports cannot be compared (different kinds, or a broken delta)."""
