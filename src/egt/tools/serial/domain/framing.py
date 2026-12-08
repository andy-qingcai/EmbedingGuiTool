"""Framing of the RX byte stream into records (the processing stage's core).

A framer is a pure object: no I/O, no threads, no third-party imports. One
instance exists per session (the RX side; TX bypasses framing) and it can be
swapped at runtime. ``feed`` consumes one ingestion chunk and returns whatever
records became complete; ``flush`` drains a partial tail (idle refresh) so no
byte is ever silently dropped.

Framers emit :class:`FramedRecord` - a ``StreamRecord`` without ``seq``,
session and text, which the application pipeline assigns. ``timestamp_ns`` is
always the arrival time of the record's *first* byte, even when the record was
assembled from several chunks.
"""

from __future__ import annotations

from collections import deque
from dataclasses import dataclass
from typing import Protocol, runtime_checkable

from egt.tools.serial.domain.errors import ConfigError
from egt.tools.serial.domain.stream import FramingMode, RecordKind

#: Line separators in priority order (longest match wins at equal positions).
DEFAULT_SEPARATORS: tuple[bytes, ...] = (b"\n", b"\r\n", b"\r")
DEFAULT_MAX_LINE_BYTES = 4096


@dataclass(frozen=True, slots=True)
class FramedRecord:
    """A framed slice of the RX stream, not yet a full :class:`StreamRecord`."""

    kind: RecordKind
    data: bytes
    timestamp_ns: int
    truncated: bool = False  # forced split of an over-long line (bounded handling)


@runtime_checkable
class Framer(Protocol):
    """Cuts the RX byte stream into records. Stateless towards the transport."""

    @property
    def pending_bytes(self) -> int:
        """Bytes buffered awaiting completion (a partial line, for example)."""

    def feed(self, chunk: bytes, timestamp_ns: int) -> list[FramedRecord]:
        """Consume one arrival chunk; return the records it completed."""

    def flush(self) -> list[FramedRecord]:
        """Drain the buffered tail as final records (idle refresh / shutdown)."""

    def reset(self) -> None:
        """Discard all buffered state (used when a stream restarts)."""


class ChunkFramer:
    """One ingestion chunk = one ``RecordKind.DATA`` record. No buffering."""

    @property
    def pending_bytes(self) -> int:
        return 0

    def feed(self, chunk: bytes, timestamp_ns: int) -> list[FramedRecord]:
        if not chunk:
            return []
        return [FramedRecord(RecordKind.DATA, bytes(chunk), timestamp_ns)]

    def flush(self) -> list[FramedRecord]:
        return []

    def reset(self) -> None:
        return None


class LineFramer:
    """Splits the stream into newline-delimited records.

    A record's ``data`` is exactly the bytes it covers on the wire: the line
    *plus* its separator (``\\n``, ``\\r\\n`` or ``\\r``, customisable). Dropping
    the separator would make a hex dump disagree with the byte counters and
    hide whether a peer sends ``0A``, ``0D 0A`` or ``0D``; stripping it is the
    display's decision, not the framer's.

    A ``\\r\\n`` split across two chunks is held back until the next chunk
    settles it. A partial line is buffered across chunks; ``flush`` emits it as
    ``DATA`` (a trailing lone ``\\r`` counts as a terminator at flush time). A
    line longer than ``max_line_bytes`` is force-split into ``DATA`` records
    flagged ``truncated`` - bounded handling: no byte is lost and the framer can
    never spin.
    """

    def __init__(
        self,
        separators: tuple[bytes, ...] = DEFAULT_SEPARATORS,
        max_line_bytes: int = DEFAULT_MAX_LINE_BYTES,
    ) -> None:
        seps = tuple(bytes(s) for s in separators)
        if not seps or any(not s for s in seps):
            raise ValueError("separators must be a non-empty tuple of non-empty bytes")
        bad_max = isinstance(max_line_bytes, bool) or not isinstance(max_line_bytes, int)
        if bad_max or max_line_bytes < 1:
            raise ValueError(f"max_line_bytes must be a positive integer, got {max_line_bytes!r}")
        self._separators = seps
        self._max_line_bytes = max_line_bytes
        self._buffer = bytearray()
        # (timestamp_ns, length) per chunk contribution still in the buffer,
        # oldest first - so a record spanning chunks gets its first byte's time.
        self._arrivals: deque[tuple[int, int]] = deque()

    @property
    def pending_bytes(self) -> int:
        return len(self._buffer)

    def feed(self, chunk: bytes, timestamp_ns: int) -> list[FramedRecord]:
        chunk = bytes(chunk)
        if not chunk:
            return []
        self._buffer.extend(chunk)
        self._arrivals.append((timestamp_ns, len(chunk)))
        records = self._drain_lines(final=False)
        records.extend(self._force_split())
        return records

    def flush(self) -> list[FramedRecord]:
        records = self._drain_lines(final=True)
        if self._buffer:
            records.append(self._take(len(self._buffer), RecordKind.DATA, truncated=False))
        return records

    def reset(self) -> None:
        self._buffer.clear()
        self._arrivals.clear()

    # -- internals ---------------------------------------------------------

    def _take(self, n: int, kind: RecordKind, *, truncated: bool) -> FramedRecord:
        """Consume the first ``n`` buffered bytes into a record, honouring arrivals."""
        timestamp_ns = self._arrivals[0][0]
        remaining = n
        while remaining:
            at_ns, length = self._arrivals[0]
            if length <= remaining:
                remaining -= length
                self._arrivals.popleft()
            else:
                self._arrivals[0] = (at_ns, length - remaining)
                remaining = 0
        data = bytes(self._buffer[:n])
        del self._buffer[:n]
        return FramedRecord(kind, data, timestamp_ns, truncated)

    def _find_separator(self) -> tuple[int, bytes] | None:
        """Earliest separator occurrence; longest separator wins at equal positions."""
        best_pos: int | None = None
        best_sep: bytes | None = None
        for sep in self._separators:
            pos = self._buffer.find(sep)
            if pos == -1:
                continue
            closer = best_pos is None or pos < best_pos
            longer_here = pos == best_pos and len(sep) > len(best_sep or b"")
            if closer or longer_here:
                best_pos, best_sep = pos, sep
        if best_pos is None or best_sep is None:
            return None
        return best_pos, best_sep

    def _holds_cr(self, pos: int, sep: bytes, *, final: bool) -> bool:
        """True while a trailing ``\\r`` may still grow into ``\\r\\n``."""
        if final or sep != b"\r" or b"\r\n" not in self._separators:
            return False
        return pos == len(self._buffer) - 1

    def _drain_lines(self, *, final: bool) -> list[FramedRecord]:
        records: list[FramedRecord] = []
        while True:
            found = self._find_separator()
            if found is None:
                return records
            pos, sep = found
            if self._holds_cr(pos, sep, final=final):
                return records
            records.append(self._take(pos + len(sep), RecordKind.LINE, truncated=False))

    def _force_split(self) -> list[FramedRecord]:
        records: list[FramedRecord] = []
        while len(self._buffer) > self._max_line_bytes:
            records.append(self._take(self._max_line_bytes, RecordKind.DATA, truncated=True))
        return records


def create_framer(mode: FramingMode) -> Framer:
    """Factory: the framer implementation for a user-selectable framing mode."""
    mode = FramingMode(mode)
    if mode is FramingMode.CHUNK:
        return ChunkFramer()
    if mode is FramingMode.LINE:
        return LineFramer()
    raise ConfigError(f"不支持的分帧模式：{mode}")
