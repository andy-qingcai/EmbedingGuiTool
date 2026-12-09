"""Data transfer objects of the plot application layer (immutable read models).

``RawChunk`` (and the source descriptions) come from the shared source
vocabulary; ``RowBatch`` is the PROCESSING output the display draws from.
Everything here is stdlib-only (``array`` / ``bytes``).
"""

from __future__ import annotations

from array import array
from dataclasses import dataclass, field

from egt.shared.sources import RawChunk, SourceInfo, SourceKind, SourcePort
from egt.tools.plot.domain.errors import StoreError
from egt.tools.plot.domain.spec import ParserSpec

__all__ = [
    "ParseStats",
    "PlotSnapshot",
    "RawChunk",
    "RowBatch",
    "SeriesStats",
    "SourceInfo",
    "SourceKind",
    "SourcePort",
]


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
