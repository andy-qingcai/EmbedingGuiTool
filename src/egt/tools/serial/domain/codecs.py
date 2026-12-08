"""Text <-> bytes codecs of the serial-tool domain: sending text and line endings.

Hex parsing/formatting and never-failing decoding are context-free and live in
``egt.shared.codecs``; only the serial-specific concept of a line ending is
defined here.
"""

from __future__ import annotations

from codecs import lookup
from enum import Enum

from egt.tools.serial.domain.errors import ConfigError


class LineEnding(str, Enum):
    """What, if anything, follows a sent text line."""

    NONE = "none"
    LF = "lf"
    CRLF = "crlf"
    CR = "cr"

    @property
    def bytes(self) -> bytes:
        """The bytes appended to the payload."""
        return _LINE_ENDING_BYTES[self]

    @property
    def label(self) -> str:
        """Short display label (``""`` for none)."""
        return _LINE_ENDING_LABELS[self]


_LINE_ENDING_BYTES = {
    LineEnding.NONE: b"",
    LineEnding.LF: b"\n",
    LineEnding.CRLF: b"\r\n",
    LineEnding.CR: b"\r",
}
_LINE_ENDING_LABELS = {
    LineEnding.NONE: "",
    LineEnding.LF: "LF",
    LineEnding.CRLF: "CRLF",
    LineEnding.CR: "CR",
}


def encode_text(text: str, encoding: str, line_ending: LineEnding = LineEnding.NONE) -> bytes:
    """Encode text for sending and append its line ending.

    Characters the codec cannot represent become ``?`` (``errors="replace"``), so a
    send never fails on text. An unknown ``encoding`` raises :class:`ConfigError`.
    """
    try:
        codec_name = lookup(encoding).name
    except (LookupError, TypeError) as exc:
        raise ConfigError(f"encoding {encoding!r} is not a known Python codec") from exc
    return text.encode(codec_name, errors="replace") + LineEnding(line_ending).bytes
