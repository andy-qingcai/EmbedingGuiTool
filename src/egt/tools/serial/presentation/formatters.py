"""Display stage, segment 1: pure record -> text formatting (no Qt).

Turns a :class:`~egt.tools.serial.domain.stream.StreamRecord` into one or more
display lines according to :class:`FormatOptions`. This module is deliberately
Qt-free and import-safe from any layer or thread; the Qt rendering on top of it
lives in :mod:`egt.tools.serial.presentation.receive_view`.

Non-printable bytes: in TEXT mode the already-decoded ``record.text`` is used
verbatim (control characters included) - ``safe_decode`` guarantees it never
raises and never loses information; HEX/MIXED modes show every byte as-is.

Line terminators: a ``LINE`` record carries its terminator in ``data`` (the
record *is* the bytes it covers on the wire), so HEX/MIXED show it. TEXT is a
line-oriented view and drops that one trailing terminator, because one record
is one screen line there. A record the framer had to cut short (``truncated``)
is marked in every mode - a forced split must never look like a natural one.
"""

from __future__ import annotations

from dataclasses import dataclass
from datetime import datetime
from enum import Enum
from typing import Protocol

from egt.tools.serial.domain.stream import Direction, RecordKind, StreamRecord

_NS_PER_S = 1_000_000_000
_DEFAULT_TIMESTAMP_FORMAT = "%H:%M:%S.%f"  # "%f" is rendered at millisecond precision
#: Appended to a record the framer force-split (over-long line, no separator).
TRUNCATED_MARKER = "（超长行，已强制切分）"


class DisplayMode(str, Enum):
    """How records are rendered on screen."""

    TEXT = "text"
    HEX = "hex"
    MIXED = "mixed"


@dataclass(frozen=True)
class FormatOptions:
    """User-selectable rendering options, shared by every formatter."""

    show_timestamp: bool = True
    show_direction: bool = True
    bytes_per_row: int = 16
    timestamp_format: str = _DEFAULT_TIMESTAMP_FORMAT

    def __post_init__(self) -> None:
        if not 1 <= int(self.bytes_per_row) <= 64:
            raise ValueError(f"bytes_per_row must be 1..64, got {self.bytes_per_row!r}")
        object.__setattr__(self, "bytes_per_row", int(self.bytes_per_row))

    def with_changes(
        self,
        *,
        show_timestamp: bool | None = None,
        show_direction: bool | None = None,
        bytes_per_row: int | None = None,
    ) -> FormatOptions:
        """A copy with the given fields changed (``None`` keeps the value)."""
        return FormatOptions(
            show_timestamp=self.show_timestamp if show_timestamp is None else show_timestamp,
            show_direction=self.show_direction if show_direction is None else show_direction,
            bytes_per_row=self.bytes_per_row if bytes_per_row is None else bytes_per_row,
            timestamp_format=self.timestamp_format,
        )


class RecordFormatter(Protocol):
    """Formats one record into one or more display lines."""

    def format(self, record: StreamRecord) -> list[str]:
        """The display lines for ``record``; never raises on any record."""
        ...


def format_timestamp(ts_ns: int, fmt: str = _DEFAULT_TIMESTAMP_FORMAT) -> str:
    """Wall-clock time of ``ts_ns`` in ``strftime`` form.

    ``%f`` is supported but rendered at millisecond precision (3 digits), which
    is what a serial monitor needs; serial timestamps are not microsecond-true.
    """
    dt = datetime.fromtimestamp(ts_ns / _NS_PER_S)
    if "%f" in fmt:
        fmt = fmt.replace("%f", f"{dt.microsecond // 1000:03d}")
    return dt.strftime(fmt)


def format_direction(direction: Direction) -> str:
    """Two/three-letter tag for a record direction: ``RX`` / ``TX`` / ``SYS``."""
    if direction is Direction.RX:
        return "RX"
    if direction is Direction.TX:
        return "TX"
    return "SYS"


def format_rate_bps(bps: float) -> str:
    """Human-readable byte rate, e.g. ``12 B/s`` / ``1.5 KB/s`` / ``2.0 MB/s``."""
    if bps >= 1024 * 1024:
        return f"{bps / 1024 / 1024:.1f} MB/s"
    if bps >= 1024:
        return f"{bps / 1024:.1f} KB/s"
    return f"{bps:.0f} B/s"


def _is_printable(byte: int) -> bool:
    return 0x20 <= byte <= 0x7E


def _strip_line_terminator(text: str) -> str:
    """Remove the one trailing line terminator a ``LINE`` record carries."""
    if text.endswith("\r\n"):
        return text[:-2]
    if text.endswith(("\n", "\r")):
        return text[:-1]
    return text  # e.g. a non-ASCII-compatible codec: nothing recognisable to strip


class _BaseFormatter:
    """Shared prefix/notice handling for the concrete formatters."""

    def __init__(self, options: FormatOptions) -> None:
        self._options = options

    def _prefix(self, record: StreamRecord) -> str:
        """``[12:00:00.123] RX `` - empty when both timestamp and direction are off."""
        parts: list[str] = []
        if self._options.show_timestamp:
            parts.append(
                f"[{format_timestamp(record.timestamp_ns, self._options.timestamp_format)}]"
            )
        if self._options.show_direction:
            parts.append(format_direction(record.direction))
        if not parts:
            return ""
        return " ".join(parts) + " "

    def _notice_line(self, record: StreamRecord) -> str:
        """Notices render as one system line in every mode."""
        return f"{self._prefix(record)}{record.text}".rstrip()

    def _size_header(self, record: StreamRecord) -> str:
        """``[12:00:00.123] RX 20 字节`` - plus the truncation marker when due."""
        marker = TRUNCATED_MARKER if record.truncated else ""
        return f"{self._prefix(record)}{len(record.data)} 字节{marker}".rstrip()


class TextFormatter(_BaseFormatter):
    """``[12:00:00.123] RX 文本`` - one line per ``\\n``-separated piece of the text."""

    def format(self, record: StreamRecord) -> list[str]:
        if record.kind is RecordKind.NOTICE:
            return [self._notice_line(record)]
        prefix = self._prefix(record)
        text = record.text
        if record.kind is RecordKind.LINE:
            text = _strip_line_terminator(text)  # one record = one screen line
        marker = TRUNCATED_MARKER if record.truncated else ""
        if not text:
            head = prefix.rstrip() if prefix else ""
            return [f"{head}{marker}"] if marker else [head]
        parts = text.split("\n")
        if parts[-1] == "":
            parts.pop()  # a trailing "\n" closes a line, it does not open an empty one
        # Trailing whitespace is meaningless on a serial monitor; rstrip keeps empty
        # "\n"-pieces from producing dangling spaces after the RX/TX tag.
        lines = [f"{prefix}{part}".rstrip() for part in parts]
        lines[-1] = f"{lines[-1]}{marker}"
        return lines


class HexFormatter(_BaseFormatter):
    """Hex dump: one header line (time/direction/size) plus offset rows of ``bytes_per_row``."""

    def format(self, record: StreamRecord) -> list[str]:
        if record.kind is RecordKind.NOTICE:
            return [self._notice_line(record)]
        data = record.data
        lines = [self._size_header(record)]
        width = self._options.bytes_per_row
        for offset in range(0, len(data), width):
            chunk = data[offset : offset + width]
            hex_part = " ".join(f"{b:02X}" for b in chunk)
            lines.append(f"{offset:08x}  {hex_part}")
        return lines


class MixedFormatter(_BaseFormatter):
    """xxd-like dump: offset | hex pairs | printable ASCII (``.`` for the rest)."""

    def format(self, record: StreamRecord) -> list[str]:
        if record.kind is RecordKind.NOTICE:
            return [self._notice_line(record)]
        data = record.data
        lines = [self._size_header(record)]
        width = self._options.bytes_per_row
        hex_width = width * 3 - 1
        for offset in range(0, len(data), width):
            chunk = data[offset : offset + width]
            hex_part = " ".join(f"{b:02X}" for b in chunk)
            ascii_part = "".join(chr(b) if _is_printable(b) else "." for b in chunk)
            lines.append(f"{offset:08x}  {hex_part:<{hex_width}}  |{ascii_part}|")
        return lines


def create_formatter(mode: DisplayMode, options: FormatOptions) -> RecordFormatter:
    """The formatter for ``mode``; an unknown mode raises ``ValueError``."""
    formatters = {
        DisplayMode.TEXT: TextFormatter,
        DisplayMode.HEX: HexFormatter,
        DisplayMode.MIXED: MixedFormatter,
    }
    try:
        factory = formatters[DisplayMode(mode)]
    except ValueError as exc:
        raise ValueError(f"unknown display mode: {mode!r}") from exc
    return factory(options)
