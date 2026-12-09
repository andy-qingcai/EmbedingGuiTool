"""Fixed-length matrix frame decoder of the heatmap context (PROCESSING stage, pure Python).

A source sends frames of one fixed length: an optional header (``AA 55``), a
few bytes to skip (a sequence number, a length), ``rows x cols`` values of one
width, and whatever follows them to the end of the frame (a checksum). The
decoder finds the frame boundaries in a byte stream that arrives in arbitrary
chunks - half a frame may be in one chunk, the rest in the next.

Sync is established by look-ahead: while the stream is not known to be aligned,
a header only starts a frame when the *next* frame's header follows
``frame_length`` bytes later - or when the stream ends. A header pattern that
occurs inside the values is thereby skipped after one wrong guess instead of
derailing the stream. Once aligned, a frame that begins exactly where the
previous one ended is taken without look-ahead, so noise *behind* a frame can
never get that frame rejected; noise or a gap breaks the alignment and re-arms
the look-ahead. A headerless stream has nothing to align on: every
``frame_length`` bytes is a frame.

Nothing is thrown away silently: bytes skipped before a header are counted.
Each frame carries the arrival time of the chunk its first byte came in, so a
frame that straddles two chunks is dated by the earlier one.
"""

from __future__ import annotations

from array import array
from bisect import bisect_right
from dataclasses import dataclass
from string import hexdigits

from egt.tools.heatmap.domain.errors import FrameSpecError
from egt.tools.heatmap.domain.spec import (
    BYTE_ORDERS,
    CELL_FORMATS,
    MAX_CELL_OFFSET,
    MAX_CELLS,
    MAX_FRAME_BYTES,
    MAX_HEADER_BYTES,
    FrameSpec,
    is_count,
)


@dataclass(frozen=True, slots=True)
class FrameLayout:
    """Everything the decoder needs, derived and checked from a :class:`FrameSpec`."""

    header: bytes
    #: Bytes between the end of the header and the first value.
    cell_offset: int
    #: Offset of the first value inside the frame (``len(header) + cell_offset``).
    cell_start: int
    #: Bytes the values occupy (``rows * cols`` times the value's width).
    cell_bytes: int
    #: Bytes per frame, header included.
    frame_length: int
    rows: int
    cols: int
    cell_format: str
    byte_order: str

    @property
    def header_length(self) -> int:
        return len(self.header)

    @property
    def cells(self) -> int:
        return self.rows * self.cols

    @property
    def cell_size(self) -> int:
        return CELL_FORMATS[self.cell_format][1]

    @property
    def array_code(self) -> str:
        return CELL_FORMATS[self.cell_format][0]

    @property
    def is_float(self) -> bool:
        """Whether a value may be non-finite (float32: NaN is "no reading")."""
        return self.cell_format == "f"

    @property
    def trailing_bytes(self) -> int:
        """Bytes after the values that belong to the frame (a checksum...)."""
        return self.frame_length - self.cell_start - self.cell_bytes


@dataclass(frozen=True, slots=True)
class Frame:
    """One decoded frame: its values as they came over the wire, in stream order."""

    #: Arrival time of the chunk the frame's first byte came in with.
    timestamp_ns: int
    #: ``rows * cols`` values, row by row, ready for :func:`decode_cells`.
    data: bytes

    def __len__(self) -> int:
        return len(self.data)


def parse_header_hex(text: str) -> bytes:
    """``"AA 55"`` / ``"AA55"`` / ``"0xAA, 0x55"`` -> ``b"\\xAA\\x55"``; blank -> ``b""``."""
    cleaned = text.replace("0x", "").replace("0X", "").replace(",", "").replace("_", "")
    cleaned = "".join(cleaned.split())
    if not cleaned:
        return b""
    if len(cleaned) % 2 or any(char not in hexdigits for char in cleaned):
        raise FrameSpecError(f"帧头必须是成对的十六进制字节，如 AA 55：{text!r}")
    header = bytes.fromhex(cleaned)
    if len(header) > MAX_HEADER_BYTES:
        raise FrameSpecError(f"帧头过长（最多 {MAX_HEADER_BYTES} 字节）：{text!r}")
    return header


def frame_layout(spec: FrameSpec) -> FrameLayout:
    """The layout a :class:`FrameSpec` describes.

    Raises :class:`FrameSpecError` when the spec cannot describe frames.
    """
    if not isinstance(spec.header_hex, str):
        raise FrameSpecError(f"帧头必须是文本，如 AA 55：{spec.header_hex!r}")
    header = parse_header_hex(spec.header_hex)
    rows = _dimension(spec.rows, "行数")
    cols = _dimension(spec.cols, "列数")
    cells = rows * cols
    if cells > MAX_CELLS:
        raise FrameSpecError(
            f"行 × 列最多 {MAX_CELLS} 个数值（128 × 128）：{rows} × {cols} = {cells}"
        )
    cell_format = spec.cell_format
    if cell_format not in CELL_FORMATS:
        supported = " / ".join(CELL_FORMATS)
        raise FrameSpecError(f"数值类型只能是 {supported}：{cell_format!r}")
    array_code, cell_size = CELL_FORMATS[cell_format]
    if array(array_code).itemsize != cell_size:
        raise FrameSpecError(
            f"这台机器上类型 {cell_format} 的宽度不是 {cell_size} 字节，无法按它切分"
        )
    if spec.byte_order not in BYTE_ORDERS:
        raise FrameSpecError(f"字节序只能是 {' 或 '.join(BYTE_ORDERS)}")
    offset = spec.cell_offset
    if not is_count(offset) or offset < 0:
        raise FrameSpecError(f"帧头后跳过的字节数必须是不小于 0 的整数：{offset!r}")
    if offset > MAX_CELL_OFFSET:
        raise FrameSpecError(f"帧头后跳过的字节数过多（最多 {MAX_CELL_OFFSET}）：{offset}")
    cell_start = len(header) + offset
    cell_bytes = cells * cell_size
    length = spec.frame_length
    if not is_count(length) or length < 0:
        raise FrameSpecError(f"帧长必须是不小于 0 的整数（0 = 正好装下数值）：{length!r}")
    needed = cell_start + cell_bytes
    if length == 0:
        length = needed
    elif length < needed:
        raise FrameSpecError(
            f"帧长小于 帧头 {len(header)} 字节 + 跳过 {offset} 字节 "
            f"+ 数值 {cell_bytes} 字节：{length}"
        )
    if length > MAX_FRAME_BYTES:
        raise FrameSpecError(f"帧长过大（最多 {MAX_FRAME_BYTES} 字节）：{length}")
    return FrameLayout(
        header=header,
        cell_offset=offset,
        cell_start=cell_start,
        cell_bytes=cell_bytes,
        frame_length=length,
        rows=rows,
        cols=cols,
        cell_format=cell_format,
        byte_order=spec.byte_order,
    )


def _dimension(value: object, name: str) -> int:
    if not is_count(value) or value < 1:
        raise FrameSpecError(f"{name}必须是正整数：{value!r}")
    return value


def build_frame_decoder(spec: FrameSpec) -> MatrixFrameDecoder:
    """The decoder a :class:`FrameSpec` describes (raises for a bad spec)."""
    return MatrixFrameDecoder(frame_layout(spec))


class MatrixFrameDecoder:
    """Stateful decoder: feed it the stream in any chunking, collect whole frames.

    Not thread-safe: it belongs to the thread that parses the stream.
    """

    def __init__(self, layout: FrameLayout) -> None:
        self._layout = layout
        self._buf = bytearray()
        # True while the buffer starts exactly where a frame starts (a headerless
        # stream always does); set by a look-ahead-validated frame, cleared by a break.
        self._synced = not layout.header
        # Where in the buffer each fed chunk began, and when it arrived (parallel
        # lists, ascending): a frame is dated by the chunk its first byte came in.
        self._marks: list[int] = []
        self._times: list[int] = []
        #: Frames decoded since construction or the last :meth:`reset`.
        self.frames = 0
        #: Bytes that were not part of any frame (noise before a header, false syncs).
        self.skipped_bytes = 0

    @property
    def layout(self) -> FrameLayout:
        return self._layout

    @property
    def pending(self) -> int:
        """Bytes buffered while waiting for the rest of a frame (or a look-ahead)."""
        return len(self._buf)

    @property
    def holds_frame(self) -> bool:
        """Whether a whole frame sits in the buffer, held back for a look-ahead.

        True only while the stream is not known to be aligned: once it is, a
        complete frame is returned at once. Bytes of a frame still arriving do
        not count - a flush would release nothing, the frame must first arrive.
        """
        return len(self._buf) >= self._layout.frame_length

    def feed(self, data: bytes, timestamp_ns: int = 0) -> list[Frame]:
        """Add the next chunk of the stream; return the frames completed by it.

        While the stream is not yet aligned, a frame with a header is returned
        only once the next frame's header has been seen behind it (look-ahead
        sync check) - so the very first frame of a live stream waits until its
        successor starts arriving. Once aligned, a complete frame is returned
        at once.
        """
        if not isinstance(timestamp_ns, int) or isinstance(timestamp_ns, bool):
            raise TypeError(f"timestamp_ns must be an int, got {timestamp_ns!r}")
        if data:
            self._marks.append(len(self._buf))
            self._times.append(timestamp_ns)
            self._buf += data
        return self._take(finishing=False)

    def finish(self) -> list[Frame]:
        """End of stream: return the frame still held back, drop the remainder."""
        frames = self._take(finishing=True)
        self.skipped_bytes += len(self._buf)
        self._forget_buffer()
        return frames

    def flush(self) -> list[Frame]:
        """Release the held-back frame of an idle stream (the stream goes on).

        A slow source may pause between frames; its newest frame would otherwise
        wait for a successor that is seconds away. The pipeline calls this when
        no bytes arrived for a while. Unlike :meth:`finish` nothing is dropped.
        """
        return self._take(finishing=True)

    def reset(self) -> None:
        """Forget the buffered bytes, the sync and every counter."""
        self._forget_buffer()
        self._synced = not self._layout.header
        self.frames = 0
        self.skipped_bytes = 0

    def _forget_buffer(self) -> None:
        self._buf.clear()
        self._marks.clear()
        self._times.clear()

    def _drop(self, count: int) -> None:
        """Remove the first ``count`` buffered bytes and shift the chunk marks."""
        del self._buf[:count]
        if not self._buf:
            self._marks.clear()
            self._times.clear()
            return
        first = bisect_right(self._marks, count) - 1  # the chunk the new first byte came in
        self._marks = [0] + [mark - count for mark in self._marks[first + 1 :]]
        self._times = self._times[first:]

    def _emit(self, start: int, frames: list[Frame]) -> None:
        frames.append(self._frame_at(start))
        self.frames += 1

    def _frame_at(self, start: int) -> Frame:
        cell_start = self._layout.cell_start
        first = start + cell_start
        chunk = bisect_right(self._marks, start) - 1
        return Frame(self._times[chunk], bytes(self._buf[first : first + self._layout.cell_bytes]))

    def _take(self, *, finishing: bool) -> list[Frame]:
        layout = self._layout
        header = layout.header
        header_length = len(header)
        frame_length = layout.frame_length
        buf = self._buf
        frames: list[Frame] = []
        search_from = 0  # bytes before this offset are noise, counted when a frame is taken
        while True:
            if not header_length:
                if len(buf) < frame_length:
                    break
                self._emit(0, frames)
                self._drop(frame_length)
                continue
            if self._synced:
                # A frame starts where the last one ended: trusted without look-ahead,
                # so a burst of noise after it cannot get it rejected.
                if len(buf) < header_length:
                    break
                if buf.startswith(header):
                    if len(buf) < frame_length:
                        break
                    self._emit(0, frames)
                    self._drop(frame_length)
                    continue
                self._synced = False  # the stream broke: a gap, noise, dropped bytes
            found = buf.find(header, search_from)
            if found < 0:
                # No header ahead: keep only a tail that could be the start of one.
                keep_from = max(search_from, len(buf) - (header_length - 1))
                self.skipped_bytes += keep_from
                self._drop(keep_from)
                break
            end = found + frame_length
            if len(buf) < end:  # the frame is incomplete: wait for the rest
                self.skipped_bytes += found
                self._drop(found)
                break
            following = buf[end : end + header_length]
            if len(following) == header_length and following != header:
                search_from = found + 1  # a header pattern inside the values: guess again
                continue
            if len(following) < header_length and not finishing:
                self.skipped_bytes += found  # look-ahead needs more input
                self._drop(found)
                break
            self._emit(found, frames)
            self.skipped_bytes += found
            self._drop(end)
            search_from = 0
            self._synced = True
        return frames
