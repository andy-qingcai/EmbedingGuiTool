"""The frame pipeline of the heatmap tool: bytes of ONE source -> frames in a store.

PROCESSING stage (pure Python, no locks): a :class:`FramePipeline` is owned by
the heatmap worker thread alone. Bytes go in through
:meth:`~FramePipeline.feed`, frames land in the bounded
:class:`~egt.tools.heatmap.domain.frame_store.FrameStore`, and the most recent
raw bytes are kept so a changed frame specification can split the stream again
(:meth:`~FramePipeline.rebuild`) - so rows, columns, the header and the value
type can be tried until the picture makes sense.

Bytes lost before they reached the pipeline
(:meth:`~FramePipeline.note_drop`, an ingest queue that had to drop a chunk)
make a hole: the decoder's buffer and sync are forgotten and the first frame
appended after the hole carries ``after_gap=True``. The loss stays marked in
the retained bytes, so a :meth:`~FramePipeline.rebuild` reproduces the hole at
the same place instead of stitching the two sides of it into one stream.

A stream that ends (:meth:`~FramePipeline.finish`) is split to its last byte:
the decoder holds its newest frame back for a look-ahead, and the end of the
stream answers the question the look-ahead was waiting for. A pause in a live
stream does the same, more gently (:meth:`~FramePipeline.flush`).
"""

from __future__ import annotations

from collections import deque
from dataclasses import dataclass

from egt.tools.heatmap.domain.frame_decoder import FrameLayout, build_frame_decoder
from egt.tools.heatmap.domain.frame_store import (
    MAX_FRAMES,
    MAX_STORE_BYTES,
    FrameStore,
    StoredFrame,
)
from egt.tools.heatmap.domain.spec import FrameSpec

#: Raw bytes kept for :meth:`~FramePipeline.rebuild` (4 MiB, oldest dropped first).
RETAINED_BYTES = 4 << 20

#: One piece of the retained stream: a chunk and its arrival time, or ``None``
#: where bytes were lost before they reached the pipeline (a drop marker).
_Retained = tuple[bytes, int] | None


@dataclass(frozen=True, slots=True)
class PipelineStats:
    """What the processing stage did with the bytes of the current stream so far.

    The counters start again with every new source, ``clear`` and ``rebuild``.
    They belong to the *pipeline*, not to the decoder: the decoder restarts at
    every drop, the running totals must not. ``dropped_chunks`` is missing here
    on purpose - the ingest queue drops chunks before the pipeline sees them,
    so the owning runtime keeps that count and fills it into the snapshot.
    """

    frames: int = 0  # frames appended to the store
    skipped_bytes: int = 0  # bytes that were not part of any frame (noise, false syncs)
    gaps: int = 0  # holes in the stream (bytes lost before they reached the pipeline)
    #: Raw bytes dropped by the retention limit: a later rebuild only covers
    #: what is still held, so this is "how much of the stream can no longer
    #: be re-split".
    retained_dropped_bytes: int = 0


@dataclass(slots=True)
class _Counters:
    """Mutable counters; :attr:`FramePipeline.stats` publishes them as a frozen value."""

    frames: int = 0
    skipped_bytes: int = 0
    gaps: int = 0
    retained_dropped_bytes: int = 0


class FramePipeline:
    """Bytes of one source -> frames in a :class:`FrameStore` (single owner, no locks)."""

    def __init__(
        self,
        spec: FrameSpec,
        *,
        max_frames: int = MAX_FRAMES,
        max_bytes: int = MAX_STORE_BYTES,
        retained_bytes: int = RETAINED_BYTES,
    ) -> None:
        self._retained_limit = max(int(retained_bytes), 1)
        self._store = FrameStore(max_frames=max_frames, max_bytes=max_bytes)
        self._counters = _Counters()
        self._need_gap = False  # note_drop: the next appended frame says ``after_gap``
        self._finished = False  # finish() was called and nothing was fed since
        self._last_feed_ns = 0
        self._retained: deque[_Retained] = deque()
        self._retained_used = 0
        self._decoder = build_frame_decoder(spec)  # raises FrameSpecError for a bad spec
        self._spec = spec

    # ---- configuration ---------------------------------------------------------------

    @property
    def spec(self) -> FrameSpec:
        """The frame specification in force."""
        return self._spec

    @property
    def layout(self) -> FrameLayout:
        """The derived layout that split every frame the store currently holds."""
        return self._decoder.layout

    @property
    def store(self) -> FrameStore:
        """The frames (read from other threads only under the owning runtime's lock)."""
        return self._store

    @property
    def stats(self) -> PipelineStats:
        """The running counters of the current stream."""
        counters = self._counters
        return PipelineStats(
            frames=counters.frames,
            skipped_bytes=counters.skipped_bytes,
            gaps=counters.gaps,
            retained_dropped_bytes=counters.retained_dropped_bytes,
        )

    @property
    def retained_bytes(self) -> int:
        """Raw bytes currently kept for :meth:`rebuild`.

        At most the constructor limit - except that one chunk is always kept
        whole (the limit is applied between chunks, never by cutting one).
        """
        return self._retained_used

    @property
    def holds_pending_output(self) -> bool:
        """Whether :meth:`flush` could still release a frame (a look-ahead hold).

        False once only the beginning of the next frame is buffered: that frame
        has to arrive first, and a caller polling this flag between flushes
        would otherwise never come to rest.
        """
        return self._decoder.holds_frame

    # ---- ingestion -------------------------------------------------------------------

    def feed(self, data: bytes, *, timestamp_ns: int) -> list[StoredFrame]:
        """Add the next chunk of the stream; return the frames it completed.

        The frames are already appended to the store. A frame is dated by the
        chunk its first byte arrived with, not by the one that completed it.
        """
        data = bytes(data)
        self._finished = False
        self._last_feed_ns = timestamp_ns
        if data:
            self._retain(data, timestamp_ns)
        return self._feed_through(data, timestamp_ns)

    def flush(self) -> list[StoredFrame]:
        """Release the frame an idle stream holds back for its look-ahead.

        A slow source may pause between frames; its newest frame would
        otherwise wait for a successor that is seconds away. The runtime calls
        this when no bytes arrived for a while. Nothing is dropped.
        """
        frames = self._decoder.flush()
        self._take_decoder_counters()
        return self._store_frames(frames)

    def finish(self) -> list[StoredFrame]:
        """End of stream: release the held-back frame, drop the remainder as skipped."""
        self._finished = True
        frames = self._decoder.finish()
        self._take_decoder_counters()
        return self._store_frames(frames)

    def note_drop(self) -> None:
        """Raw bytes were lost before they reached the pipeline (a full ingest queue).

        The decoder's buffer and sync are forgotten - what it had buffered was
        half of a frame whose other half is gone - and the next frame appended
        says ``after_gap=True``. The hole is marked in the retained bytes, so a
        :meth:`rebuild` reproduces it at the same place.
        """
        self._resume_after_hole()
        self._retained.append(None)

    def _resume_after_hole(self) -> None:
        """Forget the decoder's buffer and sync; the next frame gets its gap flag."""
        self._take_decoder_counters()
        self._decoder.reset()
        self._counters.gaps += 1
        self._need_gap = True

    def reset_partial_state(self) -> None:
        """Forget the decoder's buffer and sync (bug containment; no gap, no counter)."""
        self._take_decoder_counters()
        self._decoder.reset()

    # ---- rebuild and resets ----------------------------------------------------------

    def rebuild(self, spec: FrameSpec) -> list[StoredFrame]:
        """Split the retained bytes again with ``spec``; return every frame.

        The spec is validated first: an unusable one raises
        :class:`~egt.tools.heatmap.domain.errors.FrameSpecError` and leaves
        everything untouched. Otherwise the store and the counters are reset
        and the retained chunks are fed again with their original timestamps
        (frames are numbered from 0 again, holes reappear where they were).
        Retention itself is not extended by the re-feed.
        """
        decoder = build_frame_decoder(spec)  # raises before anything is touched
        # -- committed from here on ----------------------------------------------------
        self._spec = spec
        self._decoder = decoder
        self._store.clear()
        self._counters = _Counters()
        self._need_gap = False
        self._last_feed_ns = 0
        finished = self._finished
        self._finished = False
        stored: list[StoredFrame] = []
        for item in list(self._retained):
            if item is None:
                self._resume_after_hole()  # a drop, at its place in the stream
                continue
            data, timestamp_ns = item
            stored.extend(self._feed_through(data, timestamp_ns))
        if finished:
            stored.extend(self.finish())
        return stored

    def start_over(self, spec: FrameSpec | None = None) -> None:
        """Forget everything, for a new source: the frames, the counters, the retention.

        With ``spec`` the stream is also read by another specification from its
        first byte on. The decoder is rebuilt either way: its buffer and its
        sync state belong to the stream that just ended.
        """
        decoder_spec = self._spec if spec is None else spec
        self._decoder = build_frame_decoder(decoder_spec)  # raises for a bad spec
        self._spec = decoder_spec
        self.clear()

    def clear(self) -> None:
        """Forget frames, counters, the decoder's state AND the retained bytes.

        A later :meth:`rebuild` must not resurrect what was cleared. The spec
        stays.
        """
        self._store.clear()
        self._decoder.reset()  # forgets the decoder's own counters as well
        self._counters = _Counters()
        self._need_gap = False
        self._finished = False
        self._last_feed_ns = 0
        self._retained.clear()
        self._retained_used = 0

    # ---- internals -------------------------------------------------------------------

    def _feed_through(self, data: bytes, timestamp_ns: int) -> list[StoredFrame]:
        """Feed the decoder and bank its counters (the pipeline keeps the running total)."""
        frames = self._decoder.feed(data, timestamp_ns)
        self._take_decoder_counters()
        return self._store_frames(frames)

    def _take_decoder_counters(self) -> None:
        """Move the decoder's skipped-byte count into the running total.

        The decoder restarts its counters at every :meth:`~MatrixFrameDecoder.reset`
        (a drop, a clear); before that, whatever it counted is transferred here.
        """
        self._counters.skipped_bytes += self._decoder.skipped_bytes
        self._decoder.skipped_bytes = 0

    def _store_frames(self, frames: list) -> list[StoredFrame]:
        """Append decoded frames to the store, honouring a pending ``after_gap`` flag."""
        if not frames:
            return []
        stored: list[StoredFrame] = []
        for frame in frames:
            after_gap = self._need_gap
            self._need_gap = False
            stored.append(self._store.append(frame.timestamp_ns, frame.data, after_gap=after_gap))
        self._counters.frames += len(stored)
        return stored

    def _retain(self, data: bytes, timestamp_ns: int) -> None:
        """Keep the chunk for :meth:`rebuild`; oldest chunks go once over the limit."""
        self._retained.append((data, timestamp_ns))
        self._retained_used += len(data)
        while len(self._retained) > 1 and self._retained_used > self._retained_limit:
            dropped = self._retained.popleft()  # O(1): a slow stream keeps many small chunks
            if dropped is not None:
                self._retained_used -= len(dropped[0])
                self._counters.retained_dropped_bytes += len(dropped[0])
