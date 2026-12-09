"""Fixed-length binary frame decoder of the plot tool (PROCESSING stage, pure Python).

A source in the BINARY kind sends frames of one fixed length: an optional
header (``AA 55``), then a ``struct`` layout (``<BB8sB``). The decoder finds
the frame boundaries in a byte stream that arrives in arbitrary chunks - half a
frame may be in one chunk, the rest in the next.

Sync is established by look-ahead: while the stream is not known to be aligned,
a header only starts a frame when the *next* frame's header follows
``frame_length`` bytes later - or when the stream ends. A header pattern that
occurs inside a payload is thereby skipped after one wrong guess instead of
derailing the stream. Once aligned, a frame that begins exactly where the
previous one ended is taken without look-ahead, so noise *behind* a frame can
never get that frame rejected; noise or a gap breaks the alignment and re-arms
the look-ahead.

Nothing is thrown away silently: bytes skipped before a header and frames
whose bytes do not unpack are counted.

A float field (``f`` / ``d``) may hold a NaN - the device's "no reading", which
becomes a gap like any missing sample. An infinity is never a usable sample
and becomes a gap as well.
"""

from __future__ import annotations

import math
import struct
from collections.abc import Iterator
from dataclasses import dataclass
from string import hexdigits

from egt.tools.plot.domain.errors import ParserSpecError
from egt.tools.plot.domain.spec import BYTE_ORDERS, ParserSpec

#: ``struct`` codes that become a series (integers, floats, bool).
NUMERIC_CODES = frozenset("bBhHiIqQefd?")
#: Codes that occupy bytes without producing a series (padding, strings).
SKIPPED_CODES = frozenset("xsp")
#: Byte-order / alignment characters; only ever accepted as a leading byte order.
ORDER_CHARS = "@=<>!"

#: Longest frame and header a spec may declare.
MAX_FRAME_LENGTH = 4096
MAX_HEADER_LENGTH = 16

#: One decoded frame: one value per numeric field, in the layout's order.
Frame = tuple[float, ...]


@dataclass(frozen=True, slots=True)
class FrameLayout:
    """Everything the decoder needs, derived and checked from a BINARY spec."""

    header: bytes
    frame_length: int
    struct_format: str  # includes the byte-order prefix
    names: tuple[str, ...]  # one name per numeric field
    numeric_positions: tuple[int, ...]  # index of each numeric field in unpack() output
    #: Whether any field is a float (``f`` / ``d``): its values may be non-finite.
    has_floats: bool

    @property
    def header_length(self) -> int:
        return len(self.header)

    @property
    def field_count(self) -> int:
        return len(self.names)


def parse_header_hex(text: str) -> bytes:
    """``"AA 55"`` / ``"AA55"`` / ``"0xAA, 0x55"`` -> ``b"\\xAA\\x55"``; blank -> ``b""``."""
    cleaned = text.replace("0x", "").replace("0X", "").replace(",", "").replace("_", "")
    cleaned = "".join(cleaned.split())
    if not cleaned:
        return b""
    if len(cleaned) % 2 or any(char not in hexdigits for char in cleaned):
        raise ParserSpecError(f"帧头必须是成对的十六进制字节，如 AA 55：{text!r}")
    header = bytes.fromhex(cleaned)
    if len(header) > MAX_HEADER_LENGTH:
        raise ParserSpecError(f"帧头过长（最多 {MAX_HEADER_LENGTH} 字节）：{text!r}")
    return header


def frame_layout(spec: ParserSpec) -> FrameLayout:
    """The layout a BINARY :class:`ParserSpec` describes.

    Raises :class:`ParserSpecError` when the spec cannot describe frames: a bad
    header, a field format that is not a ``struct`` format or has no numeric
    field, a frame length that is not a positive integer or is shorter than
    header plus fields, a number of field names that does not match the fields.
    """
    header = parse_header_hex(spec.frame_header_hex)
    field_format = spec.field_format.strip()
    if field_format[:1] in ORDER_CHARS:  # the byte order is chosen separately
        field_format = field_format[1:]
    if not field_format:
        raise ParserSpecError("字段格式不能为空，例如 BB8sB 或 HHhf")
    items = list(_iter_codes(field_format))
    unsupported = sorted(
        {code for code, _ in items if code not in NUMERIC_CODES and code not in SKIPPED_CODES}
    )
    if unsupported:
        raise ParserSpecError(f"字段格式含有不支持的类型码：{''.join(unsupported)}")
    order = spec.byte_order
    if order not in BYTE_ORDERS:
        raise ParserSpecError(f"字节序只能是 {' 或 '.join(BYTE_ORDERS)}")
    try:
        size = struct.calcsize(order + field_format)
    except struct.error as exc:
        raise ParserSpecError(f"字段格式无效：{exc}") from exc

    positions: list[int] = []
    result_index = 0
    for code, count in items:
        if code == "x":
            continue  # padding: no unpack result
        if code in ("s", "p"):
            result_index += 1  # a string: one result, never a series
            continue
        positions.extend(range(result_index, result_index + count))
        result_index += count
    if not positions:
        raise ParserSpecError("字段格式至少需要一个数值字段（如 B H f）")

    length = spec.frame_length
    if isinstance(length, bool) or not isinstance(length, int) or length < 1:
        raise ParserSpecError(f"帧长必须是正整数：{length!r}")
    if length > MAX_FRAME_LENGTH:
        raise ParserSpecError(f"帧长过大（最多 {MAX_FRAME_LENGTH} 字节）：{length}")
    if length < len(header) + size:
        raise ParserSpecError(f"帧长小于 帧头 {len(header)} 字节 + 字段 {size} 字节：{length}")
    names = _field_names(spec.field_names, len(positions))
    has_floats = any(code in ("f", "d") for code, _count in items)
    return FrameLayout(header, length, order + field_format, names, tuple(positions), has_floats)


def build_frame_decoder(spec: ParserSpec) -> FrameDecoder:
    """The decoder a BINARY :class:`ParserSpec` describes (raises for a bad spec)."""
    return FrameDecoder(frame_layout(spec))


def _iter_codes(field_format: str) -> Iterator[tuple[str, int]]:
    """``"BB8sB"`` -> ``("B", 1), ("B", 1), ("s", 8), ("B", 1)``."""
    index, end = 0, len(field_format)
    while index < end:
        count, repeated = 0, False
        while index < end and field_format[index].isdigit():
            count = count * 10 + int(field_format[index])
            index += 1
            repeated = True
        if index >= end:
            raise ParserSpecError(f"字段格式以数字结尾、缺少类型码：{field_format!r}")
        code = field_format[index]
        index += 1
        if code in ORDER_CHARS:
            raise ParserSpecError(f"字节序只能写在最前面：{field_format!r}")
        if code in ("s", "p") and not repeated:
            raise ParserSpecError(f"字符串字段 {code} 需要长度，如 8s：{field_format!r}")
        if repeated and count == 0:
            raise ParserSpecError(f"重复次数不能为 0：{field_format!r}")
        yield code, count if repeated else 1


def _field_names(names: tuple[str, ...], count: int) -> tuple[str, ...]:
    stripped = tuple(name.strip() for name in names)
    if not any(stripped):
        return tuple(f"f{number}" for number in range(1, count + 1))
    if any(not name for name in stripped):
        raise ParserSpecError("字段名不能为空白")
    if len(stripped) != count:
        raise ParserSpecError(
            f"字段名有 {len(stripped)} 个，但数值字段有 {count} 个（字符串与填充字段不计）"
        )
    if len(set(stripped)) != len(stripped):
        raise ParserSpecError(f"字段名重复：{', '.join(stripped)}")
    return stripped


class FrameDecoder:
    """Stateful decoder: feed it the stream in any chunking, collect whole frames.

    Not thread-safe: it belongs to the thread that parses the stream.
    """

    def __init__(self, layout: FrameLayout) -> None:
        self._layout = layout
        self._struct = struct.Struct(layout.struct_format)
        self._buf = bytearray()
        # True while the buffer starts exactly where a frame starts (a headerless
        # stream always does); set by a look-ahead-validated frame, cleared by a break.
        self._synced = not layout.header
        #: Frames decoded since construction or the last :meth:`reset`.
        self.frames = 0
        #: Bytes that were not part of any frame (noise before a header, false syncs).
        self.skipped_bytes = 0
        #: Complete frames whose bytes did not unpack (cannot happen with a
        #: validated layout; kept honest rather than dropping the counter).
        self.bad_frames = 0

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

    def feed(self, data: bytes) -> list[Frame]:
        """Add the next chunk of the stream; return the frames completed by it.

        With a header, a frame is returned only once the next frame's header
        has been seen behind it (look-ahead sync check) - so the newest frame
        of a live stream is held back until its successor starts arriving.
        """
        self._buf += data
        return self._take(finishing=False)

    def finish(self) -> list[Frame]:
        """End of stream: return the frame still held back, drop the remainder."""
        frames = self._take(finishing=True)
        self.skipped_bytes += len(self._buf)
        self._buf.clear()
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
        self._buf.clear()
        self._synced = not self._layout.header
        self.frames = 0
        self.skipped_bytes = 0
        self.bad_frames = 0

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
                body = bytes(buf[:frame_length])
                del buf[:frame_length]
                self._unpack(body, frames)
                continue
            if self._synced:
                # A frame starts where the last one ended: trusted without look-ahead,
                # so a burst of noise after it cannot get it rejected.
                if len(buf) < header_length:
                    break
                if buf.startswith(header):
                    if len(buf) < frame_length:
                        break
                    body = bytes(buf[:frame_length])
                    del buf[:frame_length]
                    self._unpack(body, frames)
                    continue
                self._synced = False  # the stream broke: a gap, noise, dropped bytes
            found = buf.find(header, search_from)
            if found < 0:
                # No header ahead: keep only a tail that could be the start of one.
                keep_from = max(search_from, len(buf) - (header_length - 1))
                self.skipped_bytes += keep_from
                del buf[:keep_from]
                break
            end = found + frame_length
            if len(buf) < end:  # the frame is incomplete: wait for the rest
                self.skipped_bytes += found
                del buf[:found]
                break
            following = buf[end : end + header_length]
            if len(following) == header_length and following != header:
                search_from = found + 1  # a header pattern inside a payload: guess again
                continue
            if len(following) < header_length and not finishing:
                self.skipped_bytes += found  # look-ahead needs more input
                del buf[:found]
                break
            body = bytes(buf[found:end])
            self.skipped_bytes += found
            del buf[:end]
            search_from = 0
            self._synced = True
            self._unpack(body, frames)
        return frames

    def _unpack(self, body: bytes, frames: list[Frame]) -> None:
        try:
            unpacked = self._struct.unpack_from(body, self._layout.header_length)
        except struct.error:
            self.bad_frames += 1
            return
        values = tuple(float(unpacked[i]) for i in self._layout.numeric_positions)
        if self._layout.has_floats:
            # NaN stays (a missing reading); an infinity is not a sample.
            values = tuple(
                value if value != value or -math.inf < value < math.inf else math.nan
                for value in values
            )
        frames.append(values)
        self.frames += 1
