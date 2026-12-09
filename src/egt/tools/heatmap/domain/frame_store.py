"""The frame history: a bounded ring of the newest frames (PROCESSING stage, pure Python).

The store keeps every frame's values as they arrived (``bytes``, not decoded:
the newest is usually the only one anyone looks at) and remembers where the
stream had a hole. It is bounded twice over, by a number of frames and by a
number of bytes: whichever is reached first, the oldest frames go and are
counted, so the display can say that the beginning of the stream is gone.

Single owner, no locks: the worker thread alone appends; other threads read
through the runtime, which hands out the immutable frames under its lock.
"""

from __future__ import annotations

from collections import deque
from dataclasses import dataclass

from egt.tools.heatmap.domain.errors import StoreError
from egt.tools.heatmap.domain.spec import MAX_FRAME_BYTES, is_count

#: Most frames one history holds.
MAX_FRAMES = 10_000
#: Most bytes of values one history holds (with 24 x 32 uint8 frames: about 87 000).
MAX_STORE_BYTES = 64 << 20


@dataclass(frozen=True, slots=True)
class StoredFrame:
    """One frame of the history: its raw values and where it stands in the stream."""

    #: Position in the stream since it started (0 = the first frame).
    index: int
    #: Arrival time of the chunk the frame's first byte came in with.
    timestamp_ns: int
    #: ``rows * cols`` values, row by row, ready for :func:`decode_cells`.
    data: bytes
    #: Raw bytes were lost right before this frame (an ingest queue that dropped a chunk).
    after_gap: bool = False


class FrameStore:
    """The newest frames of one stream, in order, oldest first."""

    def __init__(self, *, max_frames: int = MAX_FRAMES, max_bytes: int = MAX_STORE_BYTES) -> None:
        if not is_count(max_frames) or max_frames < 1:
            raise StoreError(f"max_frames must be an int >= 1, got {max_frames!r}")
        # One frame always fits: otherwise nothing could be shown at all.
        if not is_count(max_bytes) or max_bytes < MAX_FRAME_BYTES:
            raise StoreError(
                f"max_bytes must be an int >= one frame ({MAX_FRAME_BYTES}), got {max_bytes!r}"
            )
        self._max_frames = max_frames
        self._max_bytes = max_bytes
        self._frames: deque[StoredFrame] = deque()
        self._first = 0
        self._total = 0
        self._dropped = 0
        self._bytes = 0

    @property
    def first_index(self) -> int:
        """Index of the oldest frame still held (``total`` when nothing is)."""
        return self._first

    @property
    def count(self) -> int:
        """Frames held right now."""
        return len(self._frames)

    @property
    def total(self) -> int:
        """Frames appended since the stream started, held or evicted."""
        return self._total

    @property
    def dropped_frames(self) -> int:
        """Frames the ring had to give up."""
        return self._dropped

    @property
    def bytes(self) -> int:
        """Bytes of values held right now."""
        return self._bytes

    @property
    def latest(self) -> StoredFrame | None:
        return self._frames[-1] if self._frames else None

    def append(self, timestamp_ns: int, data: bytes, *, after_gap: bool = False) -> StoredFrame:
        """Add a frame at the end of the stream; evict what no longer fits."""
        if len(data) > self._max_bytes:
            raise StoreError(
                f"a frame of {len(data)} bytes cannot fit a store of {self._max_bytes}"
            )
        frame = StoredFrame(self._total, timestamp_ns, bytes(data), after_gap)
        self._frames.append(frame)
        self._total += 1
        self._bytes += len(data)
        while (self._bytes > self._max_bytes or len(self._frames) > self._max_frames) and len(
            self._frames
        ) > 1:
            oldest = self._frames.popleft()
            self._bytes -= len(oldest.data)
            self._first += 1
            self._dropped += 1
        return frame

    def frame(self, index: int) -> StoredFrame | None:
        """The frame at ``index``; ``None`` when it is not (or no longer) held."""
        if not is_count(index):
            raise StoreError(f"a frame index must be an int, got {index!r}")
        offset = index - self._first
        return self._frames[offset] if 0 <= offset < len(self._frames) else None

    def clear(self) -> None:
        """Forget every frame; the stream starts again at 0."""
        self._frames.clear()
        self._first = 0
        self._total = 0
        self._dropped = 0
        self._bytes = 0
