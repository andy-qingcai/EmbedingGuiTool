"""Text line parsers of the plot tool (PROCESSING stage, pure Python).

A line parser turns one text line into named numbers. It never raises on data:
a line that yields nothing is "unparsed" and counted by the pipeline. Only an
invalid :class:`~egt.tools.plot.domain.spec.ParserSpec` raises, and only when
the parser is built.

A sample is always a finite number. A value that overflows a float (``1e999``)
is left out like text: the point is a gap, never ``inf``. Parsing a line costs
time proportional to its length - a port may print a line of hex or base64
thousands of characters long, and the plot worker parses lines one by one.

Kinds:

* ``KEY_VALUE`` - every ``name=value`` / ``name:value`` pair of the line; the key
  is the series name (``T=25.3,H=61.2,N=7`` -> ``T``, ``H``, ``N``).
* ``DELIMITED`` - columns split by a delimiter. The first number at the start of
  a column is its value; a column without one is a gap, so a text prefix
  (``[DBG] 25.3 61.2``) simply leaves its columns empty. Column names come from
  a header line or, without one, are numbered ``ch1, ch2, ...`` in the order the
  columns first carry a number.
* ``REGEX`` - the user's pattern; every named group that matched is a series.
* ``AUTO`` - key=value pairs when the line has any, else delimited columns.
"""

from __future__ import annotations

import math
import re
from collections.abc import Iterator
from dataclasses import dataclass
from datetime import datetime
from typing import Protocol

from egt.tools.plot.domain.errors import ParserSpecError
from egt.tools.plot.domain.spec import MAX_DELIMITER_LENGTH, ParseKind, ParserSpec

#: A decimal number (sign, digits with optional fraction, optional exponent).
_NUMBER = r"[+-]?(?:\d+(?:\.\d*)?|\.\d+)(?:[eE][+-]?\d+)?"
_NUMBER_AT_START = re.compile(_NUMBER)
#: A key: the longest run of name characters starting there (``[=:]`` is not one).
_KEY = re.compile(r"[A-Za-z_][A-Za-z0-9_.\-]*")
#: What turns a key into a pair: the separator, then the value.
_VALUE_AFTER_KEY = re.compile(rf"\s*[=:]\s*(?P<value>{_NUMBER})")
#: Prefix of every record line in a serial-tool capture ``.log``:
#: ``[YYYY-mm-dd HH:MM:SS.mmm] DIR text`` (group 8 is the direction).
_CAPTURE_PREFIX = re.compile(
    r"^\[(\d{4})-(\d{2})-(\d{2}) (\d{2}):(\d{2}):(\d{2})(?:\.(\d{1,9}))?\]\s+(RX|TX|SYS) ?"
)
#: Directions of a capture line that carry no data of the source: what the
#: tool sent (TX) and what the tool itself noted (SYS).
_NOT_RECEIVED = frozenset({"TX", "SYS"})

#: One series sample: ``(series name, value)``.
SeriesValue = tuple[str, float]


@dataclass(frozen=True, slots=True)
class LineResult:
    """What one line yielded: its samples, and whether it was a header line."""

    values: tuple[SeriesValue, ...] = ()
    is_header: bool = False

    @property
    def is_empty(self) -> bool:
        """Neither a header nor a single sample: a blank or unparsed line."""
        return not self.values and not self.is_header


class LineParser(Protocol):
    """Turns one text line into named numbers. Never raises on data."""

    @property
    def names(self) -> tuple[str, ...]:
        """Series names seen so far, in order of first appearance."""

    def parse(self, line: str) -> LineResult:
        """The samples of ``line`` (empty when it carried none)."""


def leading_number(token: str) -> float | None:
    """The number at the start of ``token``, or ``None`` when there is none.

    ``"25.3"`` -> 25.3, ``"1e3"`` -> 1000.0, ``"+.5"`` -> 0.5, ``"25.3C"`` ->
    25.3 (the unit is dropped), ``"v1"`` -> ``None``. A number too large for
    a float (``"1e999"``) is none as well.
    """
    match = _NUMBER_AT_START.match(token.strip())
    if match is None:
        return None
    value = float(match.group())
    return value if math.isfinite(value) else None


def _iter_key_values(line: str) -> Iterator[SeriesValue]:
    """The pairs of ``line``, left to right, each key found exactly once.

    One pass: a key is tried at the start of every run of name characters, and
    never again inside it (the shorter key would meet the same separator). A
    single regular expression with a backtracking ``*`` would retry every
    position of a long run - quadratic on a line of hex or base64.
    """
    position = 0
    while (key := _KEY.search(line, position)) is not None:
        value = _VALUE_AFTER_KEY.match(line, key.end())
        if value is None:
            position = key.end()
            continue
        position = value.end()
        number = float(value.group("value"))
        if math.isfinite(number):
            yield key.group(), number


def key_values(line: str) -> dict[str, float]:
    """Every ``name=value`` / ``name:value`` pair of ``line``, in order of appearance."""
    return dict(_iter_key_values(line))


def has_key_value(line: str) -> bool:
    """Whether ``line`` carries at least one ``name=value`` pair."""
    return next(_iter_key_values(line), None) is not None


def _capture_prefix(line: str) -> tuple[re.Match[str], int] | None:
    """The capture prefix of ``line`` and its whole-second epoch time, if it carries one."""
    match = _CAPTURE_PREFIX.match(line)
    if match is None:
        return None
    try:
        seconds = int(datetime(*(int(match.group(i)) for i in range(1, 7))).timestamp())
    except ValueError:  # e.g. month 13: a look-alike prefix, not a capture line
        return None
    return match, seconds


def split_capture_prefix(line: str) -> tuple[int | None, str]:
    """Strip the ``[time] DIR`` prefix of a serial-tool capture line.

    Returns ``(epoch nanoseconds, rest of the line)``, or ``(None, line)`` when
    the line does not carry one. The capture writes local wall-clock time, so
    the prefix is read as local time as well.
    """
    found = _capture_prefix(line)
    if found is None:
        return None, line
    match, seconds = found
    nanos = int(((match.group(7) or "") + "000000000")[:9])
    return seconds * 1_000_000_000 + nanos, line[match.end() :]


def capture_direction(line: str) -> str | None:
    """``"RX"`` / ``"TX"`` / ``"SYS"`` when ``line`` is a serial-tool capture line.

    A capture ``.log`` holds what the tool sent and what it noted about itself
    next to what the device said. ``is_received_line`` tells the two apart, so
    a log opened as a source shows the same data its session showed live.
    """
    found = _capture_prefix(line)
    return None if found is None else found[0].group(8)


def is_received_line(line: str) -> bool:
    """False for a capture line that is not inbound data (``TX`` / ``SYS``).

    True for any other line: plain data, or an ``RX`` line of a capture log.
    """
    return capture_direction(line) not in _NOT_RECEIVED


def validate_text_spec(spec: ParserSpec) -> None:
    """Raise :class:`ParserSpecError` when a text kind's fields are unusable."""
    if spec.kind is ParseKind.BINARY:
        raise ParserSpecError("文本解析器不支持二进制帧规格")
    if spec.kind is ParseKind.DELIMITED:
        delimiter = spec.delimiter
        if delimiter is not None:
            single_whitespace = len(delimiter) == 1 and delimiter.isspace()
            if not single_whitespace and not delimiter.strip():
                raise ParserSpecError("分隔符不能只由空白组成（单个空格或制表符除外）")
            if len(delimiter) > MAX_DELIMITER_LENGTH:
                raise ParserSpecError(
                    f"分隔符过长（最多 {MAX_DELIMITER_LENGTH} 个字符）：{delimiter!r}"
                )
    elif spec.kind is ParseKind.REGEX:
        _compile(spec.pattern)


def build_line_parser(spec: ParserSpec) -> LineParser:
    """The line parser a text :class:`ParserSpec` describes.

    Raises :class:`ParserSpecError` for an unusable spec - and for the BINARY
    kind, which is not about lines (:mod:`egt.tools.plot.domain.frame_decoder`).
    """
    spec.validated()
    if spec.kind is ParseKind.BINARY:
        raise ParserSpecError("二进制帧不是按行解析的（见 frame_decoder）")
    if spec.kind is ParseKind.KEY_VALUE:
        return _KeyValueParser()
    if spec.kind is ParseKind.REGEX:
        return _RegexParser(spec.pattern)
    if spec.kind is ParseKind.DELIMITED:
        return _DelimitedParser(spec.delimiter, spec.header)
    return _AutoParser()


def _compile(pattern: str) -> re.Pattern[str]:
    if not pattern:
        raise ParserSpecError("正则表达式不能为空")
    try:
        compiled = re.compile(pattern)
    except re.error as exc:
        raise ParserSpecError(f"正则表达式无效：{exc}") from exc
    if not compiled.groupindex:
        raise ParserSpecError("正则表达式至少需要一个命名分组，例如 (?P<temp>[\\d.]+)")
    return compiled


def _split(line: str, delimiter: str | None) -> list[str]:
    if delimiter is None:
        parts = line.split(",") if "," in line else line.split()
    elif delimiter == " ":
        # Runs of whitespace, as documented for the single space: numbers padded
        # to a width (``%5.1f``) then keep their column from line to line. An
        # exact split would count the padding as empty columns, and a number
        # that grows a digit would slide into the next series.
        parts = line.split()
    else:
        parts = line.split(delimiter)
    return [part.strip() for part in parts]


class _DelimitedParser:
    def __init__(self, delimiter: str | None, header: bool | None) -> None:
        self._delimiter = delimiter
        self._header_mode = header
        self._header_names: tuple[str, ...] | None = None
        self._awaiting_first_line = header is None or header is True
        self._column_names: list[str | None] = []
        self._named_columns = 0  # how many positions got a name so far

    @property
    def names(self) -> tuple[str, ...]:
        if self._header_names is not None:
            return self._header_names
        return tuple(name for name in self._column_names if name is not None)

    def parse(self, line: str) -> LineResult:
        tokens = _split(line, self._delimiter)
        if not any(tokens):
            return LineResult()
        if self._awaiting_first_line:
            self._awaiting_first_line = False
            if self._header_mode is True or not _has_number(tokens):
                self._header_names = tuple(
                    token or f"col{position + 1}" for position, token in enumerate(tokens)
                )
                return LineResult((), True)
        values: list[SeriesValue] = []
        for position, token in enumerate(tokens):
            value = leading_number(token)
            if value is not None:
                values.append((self._column_name(position), value))
        return LineResult(tuple(values))

    def _column_name(self, position: int) -> str:
        if self._header_names is not None:
            if position < len(self._header_names):
                return self._header_names[position]
            return f"col{position + 1}"  # more columns than the header named
        while len(self._column_names) <= position:
            self._column_names.append(None)
        name = self._column_names[position]
        if name is None:
            # A position is named exactly once, so counting them as they come
            # gives the same numbers as counting the list would - in O(1), where
            # a scan per new column made a line of n columns cost n squared.
            self._named_columns += 1
            name = f"ch{self._named_columns}"
            self._column_names[position] = name
        return name


class _KeyValueParser:
    def __init__(self) -> None:
        self._names: dict[str, None] = {}  # an ordered set

    @property
    def names(self) -> tuple[str, ...]:
        return tuple(self._names)

    def parse(self, line: str) -> LineResult:
        pairs = key_values(line)
        for name in pairs:
            self._names.setdefault(name, None)
        return LineResult(tuple(pairs.items()))


class _RegexParser:
    def __init__(self, pattern: str) -> None:
        self._regex = _compile(pattern)
        self._names = tuple(self._regex.groupindex)

    @property
    def names(self) -> tuple[str, ...]:
        return self._names

    def parse(self, line: str) -> LineResult:
        match = self._regex.search(line)
        if match is None:
            return LineResult()
        values: list[SeriesValue] = []
        for name in self._names:
            text = match.group(name)
            if text is None:
                continue  # an optional group that did not take part
            try:
                value = float(text.strip())
            except ValueError:
                continue  # a named group that is not a number
            if math.isfinite(value):
                values.append((name, value))
        return LineResult(tuple(values))


class _AutoParser:
    def __init__(self) -> None:
        self._pairs = _KeyValueParser()
        self._columns = _DelimitedParser(None, None)

    @property
    def names(self) -> tuple[str, ...]:
        seen: dict[str, None] = {}
        for name in (*self._pairs.names, *self._columns.names):
            seen.setdefault(name, None)
        return tuple(seen)

    def parse(self, line: str) -> LineResult:
        if has_key_value(line):
            return self._pairs.parse(line)
        return self._columns.parse(line)


def _has_number(tokens: list[str]) -> bool:
    return any(leading_number(token) is not None for token in tokens)
