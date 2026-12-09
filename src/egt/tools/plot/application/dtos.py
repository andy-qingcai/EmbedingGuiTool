"""Data transfer objects of the plot application layer (immutable read models).

``RawChunk`` is what the INGESTION adapters hand over; ``RowBatch`` is the
PROCESSING output the display draws from. Everything here is stdlib-only
(``array`` / ``bytes``).
"""

from __future__ import annotations

from array import array
from dataclasses import dataclass, field
from enum import Enum

from egt.tools.plot.domain.errors import StoreError
from egt.tools.plot.domain.spec import ParserSpec


class SourceKind(str, Enum):
    """Where a data source's bytes come from."""

    SERIAL = "serial"  # a session of the serial tool: subscribed to, or opened on request
    FILE = "file"


@dataclass(frozen=True, slots=True)
class SourcePort:
    """A serial port the plot tool may ask the serial service to open."""

    device: str
    description: str = ""


@dataclass(frozen=True, slots=True)
class SourceInfo:
    """A data source as the outside world describes it (not: what was parsed from it)."""

    source_id: str
    kind: SourceKind
    display_name: str
    #: SERIAL: the session is alive - opening or open, as the serial tool
    #: reports it; False once it closed or failed. A FILE source is open by
    #: definition. The lists of sessions (``PlotSnapshot.sources``) only ever
    #: hold alive ones.
    is_open: bool = False
    encoding: str = "utf-8"
    #: Why the source cannot be used, when that is known (a failed open, a lost port).
    error: str | None = None
    #: SERIAL: the session hands over whole lines (its framing is LINE), so what
    #: arrives first is a complete line. Otherwise the first bytes may be the
    #: tail of a line that began before the plot read this source.
    line_framed: bool = False


@dataclass(frozen=True, slots=True)
class RawChunk:
    """Raw bytes of one source in arrival order: the ingest stage's output.

    ``timestamp_ns`` is the wall-clock time the bytes arrived (for SERIAL, the
    record's timestamp). The chunk never raises on any content - interpreting
    the bytes is the processing stage's business.
    """

    source_id: str
    timestamp_ns: int
    data: bytes

    def __len__(self) -> int:
        return len(self.data)


@dataclass(frozen=True, slots=True)
class SeriesStats:
    """One series over the rows still retained by the worker's store."""

    name: str
    count: int
    minimum: float | None
    maximum: float | None
    last: float | None


@dataclass(frozen=True, slots=True)
class ParseStats:
    """What the processing stage did with the bytes of the current source so far.

    The counters start again with every new source, ``clear`` and ``set_parser``
    (except ``dropped_chunks``, which a rebuild keeps: the bytes were lost all
    the same).
    """

    lines: int = 0  # text lines handed to the parser
    header_lines: int = 0  # ...of which named the columns
    unparsed: int = 0  # ...of which yielded not one sample
    frames: int = 0  # binary frames decoded
    skipped_bytes: int = 0  # bytes outside any frame, or cut from overlong lines
    dropped_chunks: int = 0  # chunks the ingest queue could not take: the curve breaks there


@dataclass(frozen=True, slots=True)
class PlotSnapshot:
    """Immutable view of the plot session at a moment in time."""

    revision: int
    source: SourceInfo | None = None
    #: The source was opened by the plot tool itself: detaching closes it.
    owned: bool = False
    parser: ParserSpec = field(default_factory=ParserSpec)
    series: tuple[SeriesStats, ...] = ()
    #: Rows produced since the source was attached (or last rebuilt): indices ``0 .. rows-1``.
    rows: int = 0
    #: Rows still held by the worker's store (the ring drops the oldest past its capacity).
    retained: int = 0
    dropped_rows: int = 0
    #: Values that came for a series past the store's limit (``MAX_SERIES``): they
    #: are in no series, so they are not drawn. Zero until a series was refused.
    undrawn_values: int = 0
    parse: ParseStats = field(default_factory=ParseStats)
    #: Serial sessions one may attach to (live when the snapshot was made).
    sources: tuple[SourceInfo, ...] = ()
    #: A file is still being read and parsed.
    loading: bool = False
    #: Last failure; kept until the next action succeeds.
    error: str | None = None


@dataclass(frozen=True, slots=True)
class RowBatch:
    """A contiguous run of rows: the PROCESSING output the display copies into its own store.

    ``values`` holds one ``array('d')`` per name of ``series``, aligned with it;
    a row the series has no value for is NaN there. Treated as read-only after
    construction.
    """

    start_index: int
    series: tuple[str, ...]
    timestamps: array
    values: tuple[array, ...]

    def __post_init__(self) -> None:
        count = len(self.timestamps)
        if len(self.values) != len(self.series):
            raise StoreError(f"{len(self.series)} series names for {len(self.values)} value arrays")
        for name, column in zip(self.series, self.values, strict=False):
            if len(column) != count:
                raise StoreError(f"series {name!r} has {len(column)} values for {count} rows")

    def __len__(self) -> int:
        return len(self.timestamps)
