"""The stream pipeline of the plot tool: bytes of ONE source -> rows in a store.

PROCESSING stage (pure Python, no locks): a :class:`StreamPipeline` is owned by
the plot worker thread alone. Bytes go in through :meth:`~StreamPipeline.feed`,
rows land in the bounded :class:`~egt.tools.plot.domain.store.SeriesStore`, and
the most recent raw bytes are kept so a changed parser specification can
rebuild the rows from them (:meth:`~StreamPipeline.rebuild`).

Text kinds parse line by line: ``\\n`` and ``\\r`` both end a line (``\\r\\n``
is one break), empty lines are ignored, a partial line waits for its
terminator (bounded by ``MAX_LINE_BYTES``). The BINARY kind decodes
fixed-length frames; a pause in the stream releases the frame the decoder
holds back for its look-ahead (:meth:`~StreamPipeline.flush`).

Bytes lost before they reached the pipeline (:meth:`~StreamPipeline.note_drop`)
break the curve instead of being drawn across the hole: the next parsed row is
preceded by one all-NaN gap row. The loss stays marked in the retained bytes,
so a :meth:`~StreamPipeline.rebuild` breaks the curve at the same place instead
of stitching the two sides of the hole into one line.

A stream that ends (:meth:`~StreamPipeline.finish`) is parsed to its last byte:
the last line of a file has no terminator behind it, and a frame decoder holds
its newest frame back for a look-ahead.
"""

from __future__ import annotations

import codecs
from collections import deque
from dataclasses import dataclass

from egt.tools.plot.application.dtos import ParseStats
from egt.tools.plot.application.messages import encoding_unknown
from egt.tools.plot.domain.errors import ParserSpecError
from egt.tools.plot.domain.frame_decoder import FrameDecoder, build_frame_decoder
from egt.tools.plot.domain.parsing import (
    LineParser,
    build_line_parser,
    is_received_line,
    split_capture_prefix,
)
from egt.tools.plot.domain.spec import ParserSpec
from egt.tools.plot.domain.store import SeriesStore

#: A text line longer than this is cut here; the rest up to the next
#: terminator is discarded and counted as skipped bytes.
MAX_LINE_BYTES = 65536

#: Raw bytes kept for :meth:`~StreamPipeline.rebuild` (2 MiB, oldest dropped first).
RETAINED_BYTES = 2 << 20

_NAN = float("nan")

#: One piece of the retained stream: a chunk and its arrival time, or ``None``
#: where bytes were lost before they reached the pipeline (a drop marker).
_Retained = tuple[bytes, int] | None


@dataclass(slots=True)
class _Counters:
    """Mutable parse counters; :attr:`stats` publishes them as a frozen ``ParseStats``."""

    lines: int = 0
    header_lines: int = 0
    unparsed: int = 0
    frames: int = 0
    skipped_bytes: int = 0


def _find_break(buf: bytearray | bytes, pos: int) -> int:
    """Offset of the first ``\\n`` or ``\\r`` at or after ``pos``, or ``-1``."""
    idx_lf = buf.find(b"\n", pos)
    idx_cr = buf.find(b"\r", pos)
    if idx_lf < 0:
        return idx_cr
    if idx_cr < 0:
        return idx_lf
    return min(idx_lf, idx_cr)


def _after_break(buf: bytearray | bytes, idx: int) -> int:
    """Offset just past the break at ``idx`` (``\\r\\n`` counts as one break)."""
    if buf[idx : idx + 1] == b"\r" and buf[idx + 1 : idx + 2] == b"\n":
        return idx + 2
    return idx + 1


def _trim_to_first_break(chunks: list[_Retained]) -> list[_Retained]:
    """Drop every byte before the first line terminator of the retained stream.

    The retained bytes of a partially seen stream may start in the middle of a
    line; that line's remainder would be parsed as garbage. With no terminator
    at all, everything is one unterminated line and nothing survives. Drop
    markers before the cut go too (what follows the cut starts a line); the
    ones behind it stay, so the curve still breaks where bytes were lost.
    """
    walked = 0
    cut = None
    for item in chunks:
        if item is None:
            continue
        data, _ts = item
        idx = _find_break(data, 0)
        if idx < 0:
            walked += len(data)
            continue
        cut = walked + _after_break(data, idx)
        break
    if cut is None:
        return []
    out: list[_Retained] = []
    walked = 0
    for item in chunks:
        if item is None:
            if walked >= cut:
                out.append(None)
            continue
        data, chunk_ts = item
        start, end = walked, walked + len(data)
        walked = end
        if end <= cut:
            continue
        out.append((data[max(start, cut) - start :], chunk_ts))
    return out


class StreamPipeline:
    """Bytes of one source -> rows in a :class:`SeriesStore` (single owner, no locks)."""

    def __init__(
        self,
        spec: ParserSpec,
        *,
        encoding: str = "utf-8",
        max_rows: int = 200_000,
        retained_bytes: int = RETAINED_BYTES,
    ) -> None:
        self._spec = spec
        self._encoding = ""
        self.encoding = encoding  # via the setter: unknown codecs raise at once
        self._store = SeriesStore(max_rows=max_rows)
        self._retained_limit = max(int(retained_bytes), 1)
        self._counters = _Counters()
        self._parser: LineParser | None = None
        self._decoder: FrameDecoder | None = None
        self._pending = bytearray()  # bytes of the partial line (text kinds only)
        self._skip_break = False  # note_drop: discard up to the next terminator
        self._need_gap = False  # note_drop: one all-NaN row before the next parsed row
        self._finished = False  # finish() was called and nothing was fed since
        self._last_feed_ns = 0
        self._retained: deque[_Retained] = deque()
        self._retained_used = 0
        self._retained_complete = True  # retention holds the whole stream so far
        self._install(spec)

    # ---- configuration --------------------------------------------------------------

    @property
    def spec(self) -> ParserSpec:
        """The active parser specification."""
        return self._spec

    @property
    def encoding(self) -> str:
        """Codec the line bytes are decoded with (``errors="replace"``)."""
        return self._encoding

    @encoding.setter
    def encoding(self, value: str) -> None:
        try:
            codecs.lookup(value)
        except LookupError as exc:
            raise ParserSpecError(encoding_unknown(value)) from exc
        self._encoding = value

    @property
    def store(self) -> SeriesStore:
        """The rows (read from other threads only under the owning runtime's lock)."""
        return self._store

    @property
    def stats(self) -> ParseStats:
        """What the processing stage did with the bytes so far.

        ``dropped_chunks`` stays 0 here: the ingest queue drops chunks before
        the pipeline sees them, so the owning runtime fills that field in.
        """
        counters = self._counters
        return ParseStats(
            lines=counters.lines,
            header_lines=counters.header_lines,
            unparsed=counters.unparsed,
            frames=counters.frames,
            skipped_bytes=counters.skipped_bytes,
            dropped_chunks=0,
        )

    @property
    def retained_bytes(self) -> int:
        """Raw bytes currently kept for :meth:`rebuild` (at most the constructor limit)."""
        return self._retained_used

    @property
    def holds_pending_output(self) -> bool:
        """Whether :meth:`flush` could still release rows (a binary look-ahead hold).

        False once only the beginning of the next frame is buffered: that frame
        has to arrive first, and a caller polling this flag between flushes
        would otherwise never come to rest.
        """
        return self._decoder is not None and self._decoder.holds_frame

    # ---- ingestion ------------------------------------------------------------------

    def feed(self, data: bytes, *, timestamp_ns: int) -> int:
        """Add the next chunk of the stream; return the rows it added (gap rows included)."""
        data = bytes(data)
        self._last_feed_ns = timestamp_ns
        self._finished = False
        if data:
            self._retain(data, timestamp_ns)
        if self._decoder is not None:
            return self._feed_binary(data, timestamp_ns)
        return self._feed_text(data, timestamp_ns)

    def flush(self) -> int:
        """Release what a pause in the stream holds back (binary look-ahead); 0 for text."""
        if self._decoder is None:
            return 0
        frames = self._decoder.flush()
        self._counters.skipped_bytes += self._decoder.skipped_bytes
        self._decoder.skipped_bytes = 0
        return self._store_frames(frames, timestamp_ns=self._last_feed_ns)

    def finish(self) -> int:
        """End of stream: parse the pending partial line / release the held-back frame.

        A stream ends when a file was read to its end; a session never ends
        from the pipeline's point of view. A :meth:`rebuild` of a finished
        stream ends the same way, so its last line is kept.
        """
        self._finished = True
        if self._decoder is not None:
            frames = self._decoder.finish()
            self._counters.skipped_bytes += self._decoder.skipped_bytes
            self._decoder.skipped_bytes = 0
            return self._store_frames(frames, timestamp_ns=self._last_feed_ns)
        pending = bytes(self._pending)
        self._pending.clear()
        if not pending:
            return 0
        rows_ts: list[int] = []
        rows: list[dict[str, float]] = []
        self._take_line(pending, self._last_feed_ns, rows_ts, rows)
        return self._append_rows(rows_ts, rows)

    def note_drop(self) -> None:
        """The caller lost bytes before they reached the pipeline.

        Text: the partial line is discarded and everything up to the next
        terminator is skipped before parsing resumes - the first line behind
        the hole may be torn and is never parsed as a value. Binary: the
        decoder's buffer and sync are forgotten. Either way the next appended
        row is preceded by one all-NaN gap row (unless the store is still
        empty). The hole is marked in the retained bytes, so a rebuild
        breaks the curve here as well.
        """
        self._resume_after_hole()
        self._retained.append(None)

    def mark_stream_incomplete(self) -> None:
        """The stream starts in the middle of a line (a session read from now on).

        What comes before the first terminator is the tail of a line that began
        earlier: it is skipped, live and at every textual :meth:`rebuild`,
        instead of being parsed as values of the wrong columns. Nothing to do
        for frames, which find their own boundaries.
        """
        self._retained_complete = False
        if self._decoder is None:
            self._skip_break = True

    def _resume_after_hole(self) -> None:
        """Forget the partial line / the decoder's buffer; the next row gets its gap."""
        if self._decoder is not None:
            self._decoder.reset()
        else:
            self._pending.clear()
            self._skip_break = True
        if self._store.row_count:
            self._need_gap = True

    def reset_partial_state(self) -> None:
        """Forget the partial line / decoder buffer (bug containment; no gap row)."""
        self._pending.clear()
        self._skip_break = False
        if self._decoder is not None:
            self._decoder.reset()

    def rebuild(self, spec: ParserSpec) -> int:
        """Re-parse the retained bytes with ``spec``; return the new row count.

        The spec is validated first: an unusable one raises
        :class:`ParserSpecError` and leaves everything untouched. Otherwise the
        store, the counters and the partial state are reset and the retained
        chunks are fed again with their original timestamps (rows are numbered
        from 0 again). Retention itself is not extended by the re-feed.
        """
        if spec.is_binary:
            parser, decoder = None, build_frame_decoder(spec)
        else:
            parser, decoder = build_line_parser(spec), None
        # -- committed from here on --------------------------------------------------
        self._spec = spec
        self._parser = parser
        self._decoder = decoder
        self._store.clear()
        self._counters = _Counters()
        self._pending.clear()
        self._skip_break = False
        self._need_gap = False
        self._last_feed_ns = 0
        finished = self._finished
        self._finished = False
        chunks: list[_Retained] = list(self._retained)
        if not self._retained_complete and parser is not None and chunks:
            chunks = _trim_to_first_break(chunks)
        for item in chunks:
            if item is None:
                self._resume_after_hole()  # a drop, at its place in the stream
                continue
            data, timestamp_ns = item
            if decoder is not None:
                self._feed_binary(data, timestamp_ns)
            else:
                self._feed_text(data, timestamp_ns)
        if finished:
            self.finish()
        return self._store.row_count

    def start_over(self) -> None:
        """Forget everything, for a new source: what :meth:`clear` forgets, and the parser.

        A line parser remembers the header it took and the column names it
        handed out. Kept across sources, the next source's header would be
        read as a data line and its columns would carry the previous names.
        """
        self.clear()
        self._install(self._spec)

    def clear(self) -> None:
        """Forget rows, counters, partial state AND the retained bytes.

        A later :meth:`rebuild` must not resurrect what was cleared. The spec
        and the encoding stay.
        """
        self._store.clear()
        self._counters = _Counters()
        self._pending.clear()
        self._skip_break = False
        self._need_gap = False
        self._finished = False
        self._last_feed_ns = 0
        if self._decoder is not None:
            self._decoder.reset()
        self._retained.clear()
        self._retained_used = 0
        self._retained_complete = True

    # ---- internals ------------------------------------------------------------------

    def _install(self, spec: ParserSpec) -> None:
        """Build the parser / decoder of ``spec`` (raises :class:`ParserSpecError`)."""
        if spec.is_binary:
            self._parser = None
            self._decoder = build_frame_decoder(spec)
        else:
            self._parser = build_line_parser(spec)
            self._decoder = None

    def _retain(self, data: bytes, timestamp_ns: int) -> None:
        """Keep the chunk for :meth:`rebuild`; oldest chunks go once over the limit."""
        self._retained.append((data, timestamp_ns))
        self._retained_used += len(data)
        while len(self._retained) > 1 and self._retained_used > self._retained_limit:
            dropped = self._retained.popleft()  # O(1): a slow stream keeps many small chunks
            if dropped is not None:
                self._retained_used -= len(dropped[0])
                self._retained_complete = False

    def _feed_text(self, data: bytes, timestamp_ns: int) -> int:
        buf = self._pending
        buf += data
        rows_ts: list[int] = []
        rows: list[dict[str, float]] = []
        pos, size = 0, len(buf)
        while pos < size:
            if self._skip_break:
                idx = _find_break(buf, pos)
                if idx < 0:
                    self._counters.skipped_bytes += size - pos
                    pos = size
                    break
                self._counters.skipped_bytes += idx - pos
                pos = _after_break(buf, idx)
                self._skip_break = False
                continue
            idx = _find_break(buf, pos)
            if idx >= 0:
                self._take_line(bytes(buf[pos:idx]), timestamp_ns, rows_ts, rows)
                pos = _after_break(buf, idx)
                continue
            if size - pos >= MAX_LINE_BYTES:
                # Cut the overlong line here; discard the rest up to the next terminator.
                self._take_line(bytes(buf[pos : pos + MAX_LINE_BYTES]), timestamp_ns, rows_ts, rows)
                pos += MAX_LINE_BYTES
                self._skip_break = True
                continue
            break  # a partial line: it waits for its terminator
        del buf[:pos]
        return self._append_rows(rows_ts, rows)

    def _feed_binary(self, data: bytes, timestamp_ns: int) -> int:
        decoder = self._decoder
        assert decoder is not None
        frames = decoder.feed(data)
        self._counters.skipped_bytes += decoder.skipped_bytes
        decoder.skipped_bytes = 0  # the pipeline keeps the running total itself
        return self._store_frames(frames, timestamp_ns=timestamp_ns)

    def _store_frames(self, frames: list[tuple[float, ...]], *, timestamp_ns: int) -> int:
        if not frames:
            return 0
        decoder = self._decoder
        assert decoder is not None
        names = decoder.layout.names
        rows = [dict(zip(names, frame, strict=True)) for frame in frames]
        self._counters.frames += len(frames)
        return self._append_rows([timestamp_ns] * len(frames), rows)

    def _take_line(
        self,
        line_bytes: bytes,
        feed_ns: int,
        rows_ts: list[int],
        rows: list[dict[str, float]],
    ) -> None:
        """Parse one terminated line.

        Empty lines are ignored and not counted, and so are the ``TX`` and
        ``SYS`` lines of a capture log: what the serial tool sent or noted is
        not what the device said, and a live session delivers RX only.
        """
        text = line_bytes.decode(self._encoding, errors="replace")
        if not text or not is_received_line(text):
            return
        capture_ns, rest = split_capture_prefix(text)
        self._counters.lines += 1
        result = self._parser.parse(rest)  # type: ignore[union-attr]
        if result.is_header:
            self._counters.header_lines += 1
            return
        if result.is_empty:
            self._counters.unparsed += 1
            return
        rows_ts.append(capture_ns if capture_ns is not None else feed_ns)
        rows.append(dict(result.values))

    def _append_rows(self, rows_ts: list[int], rows: list[dict[str, float]]) -> int:
        """Append the parsed rows in ONE extend call (gap row first when one is due)."""
        count = len(rows_ts)
        added = 0
        if count and self._need_gap:
            if self._store.row_count:
                # One all-NaN row: the curve breaks where bytes were lost.
                timestamp = rows_ts[0]
                self._store.extend(self._store.end_index, [timestamp], {})
                added += 1
            self._need_gap = False
        if not count:
            return added
        columns: dict[str, list[float]] = {}
        for position, row in enumerate(rows):
            for name, value in row.items():
                column = columns.get(name)
                if column is None:
                    column = [_NAN] * count
                    columns[name] = column
                column[position] = value
        added += self._store.extend(self._store.end_index, rows_ts, columns)
        return added
