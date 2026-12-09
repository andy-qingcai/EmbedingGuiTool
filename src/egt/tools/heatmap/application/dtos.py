"""Data transfer objects of the heatmap application layer (immutable read models).

``RawChunk`` is what the INGESTION adapters hand over; ``FrameNotice`` and
``FrameData`` are what the display works with: the first only says which frames
arrived, the second is one frame fetched by its index. Everything here is
stdlib-only (``array`` / ``bytes``).
"""

from __future__ import annotations

from array import array
from dataclasses import dataclass, field
from enum import Enum

from egt.tools.heatmap.domain.errors import StoreError
from egt.tools.heatmap.domain.spec import FrameSpec, is_count


class SourceKind(str, Enum):
    """Where a data source's bytes come from."""

    SERIAL = "serial"  # a session of the serial tool: subscribed to, or opened on request
    FILE = "file"


@dataclass(frozen=True, slots=True)
class SourcePort:
    """A serial port the heatmap tool may ask the serial service to open."""

    device: str
    description: str = ""


@dataclass(frozen=True, slots=True)
class SourceInfo:
    """A data source as the outside world describes it (not: what was decoded from it)."""

    source_id: str
    kind: SourceKind
    display_name: str
    #: SERIAL: the session is alive - opening or open, as the serial tool
    #: reports it; False once it closed or failed. A FILE source is open by
    #: definition. The lists of sessions (``HeatmapSnapshot.sources``) only ever
    #: hold alive ones.
    is_open: bool = False
    #: Why the source cannot be used, when that is known (a failed open, a lost port).
    error: str | None = None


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
class FrameNotice:
    """Frames the worker appended to its history: indices, never the values.

    The display fetches the one frame it wants to show with ``read_frame``; a
    notice that is lost costs nothing but a later look at the snapshot.
    """

    #: Oldest index the history still holds (the ring evicts from the front).
    first_index: int
    #: Index of the newest frame of the stream so far; ``-1`` before the first one.
    latest: int
    #: Frames since the stream started (attach, load, ``clear``, ``set_spec``).
    total: int


@dataclass(frozen=True, slots=True)
class FrameData:
    """One frame of the history, decoded and ready to draw.

    ``cells`` holds ``rows * cols`` values in stream order (row by row) as
    ``array('d')``; a NaN is a value the device did not supply. ``minimum`` and
    ``maximum`` are taken over the finite values; ``None`` when there is none.
    """

    index: int
    timestamp_ns: int
    rows: int
    cols: int
    cells: array
    minimum: float | None
    maximum: float | None
    #: Raw bytes were lost right before this frame: the stream has a hole here.
    after_gap: bool = False

    def __post_init__(self) -> None:
        if not is_count(self.rows) or not is_count(self.cols) or self.rows < 1 or self.cols < 1:
            raise StoreError(f"frame shape must be ints >= 1, got {self.rows} x {self.cols}")
        if len(self.cells) != self.rows * self.cols:
            raise StoreError(
                f"{len(self.cells)} values for a {self.rows} x {self.cols} frame"
            )

    def __len__(self) -> int:
        return len(self.cells)


@dataclass(frozen=True, slots=True)
class HeatmapSnapshot:
    """Immutable view of the heatmap session at a moment in time.

    Frames are numbered from 0 for the current stream - since the source was
    attached, the file loaded, the last ``clear`` or the last ``set_spec``.
    ``total`` counts them all; the history holds only ``retained`` of them,
    starting at ``first_index``.
    """

    revision: int
    source: SourceInfo | None = None
    #: The source was opened by the heatmap tool itself: detaching closes it.
    owned: bool = False
    spec: FrameSpec = field(default_factory=FrameSpec)
    #: Frames of the stream so far.
    total: int = 0
    #: Index of the oldest frame the history still holds (``total`` when it is empty).
    first_index: int = 0
    #: Frames the history holds right now.
    retained: int = 0
    #: Frames the history had to give up (its frame or byte limit was reached).
    dropped_frames: int = 0
    #: Arrival time of the newest frame; ``None`` before the first one.
    latest_timestamp_ns: int | None = None
    #: Holes in the stream so far: raw bytes the ingest queue dropped. The frames
    #: in between are lost, and how many they were cannot be known.
    gaps: int = 0
    #: Bytes that were not part of any frame (noise before a header, false syncs).
    skipped_bytes: int = 0
    #: Raw bytes the retention limit already dropped: a ``set_spec`` can only
    #: re-split what is still held, so these are out of reach of a rebuild.
    retained_dropped_bytes: int = 0
    #: Chunks the ingest queue could not take (each one makes a hole).
    dropped_chunks: int = 0
    #: Serial sessions one may attach to (alive when the snapshot was made).
    sources: tuple[SourceInfo, ...] = ()
    #: A file is still being read and decoded.
    loading: bool = False
    #: Last failure; kept until the next action succeeds.
    error: str | None = None
