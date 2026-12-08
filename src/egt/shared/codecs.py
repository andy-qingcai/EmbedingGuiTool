"""Byte/text codecs every tool may reuse (shared kernel).

Only transport-neutral, context-free helpers live here: tolerant hex text
parsing/formatting and never-failing text decoding. Anything that encodes a
domain concept (line endings, serial parameters) belongs to a bounded context.
"""

from __future__ import annotations

import re

from egt.shared.errors import EgtError

_HEX_PREFIX = re.compile(r"0[xX]")
_SEPARATORS = re.compile(r"[\s,;:\-]+")
_HEX_DIGITS = re.compile(r"[0-9A-Fa-f]*")


class HexFormatError(EgtError):
    """Hex text cannot be parsed into bytes (invalid character or odd digit count)."""


def parse_hex(text: str) -> bytes:
    """Parse hex text into bytes.

    Tolerant of how people actually type hex: whitespace and ``, ; : -`` separators
    are ignored, and each byte may carry a ``0x`` prefix (``0x01 0xA0``). An empty
    or separator-only string is ``b""``. Anything else - a non-hex character, or an
    odd number of digits - raises :class:`HexFormatError`.
    """
    digits = _SEPARATORS.sub("", _HEX_PREFIX.sub("", text))
    if not digits:
        return b""
    if not _HEX_DIGITS.fullmatch(digits):
        bad = sorted({ch for ch in digits if ch not in "0123456789abcdefABCDEF"})
        raise HexFormatError(f"invalid hex character(s): {', '.join(map(repr, bad))}")
    if len(digits) % 2:
        raise HexFormatError("odd number of hex digits")
    return bytes.fromhex(digits)


def format_hex(data: bytes, *, sep: str = " ", upper: bool = True) -> str:
    """Bytes as separated hex pairs (``01 A0 FF`` by default)."""
    text = data.hex()
    if upper:
        text = text.upper()
    if not sep:
        return text
    return sep.join(text[i : i + 2] for i in range(0, len(text), 2))


def safe_decode(data: bytes, encoding: str) -> str:
    """Decode bytes to text, never raising: undecodable bytes become U+FFFD.

    An unknown ``encoding`` falls back to UTF-8 (configs are validated earlier, so
    this only guards against drift).
    """
    try:
        return data.decode(encoding, errors="replace")
    except LookupError:
        return data.decode("utf-8", errors="replace")
