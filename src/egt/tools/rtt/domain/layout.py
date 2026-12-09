"""SEGGER RTT control-block layout: signature, descriptor fields, channel lookup.

The control block (``SEGGER_RTT_CB``) starts with a 16-byte ``acID`` holding
``"SEGGER RTT"`` and is followed by the two channel counts and the descriptor
tables::

    offset  field
    0x00    acID[16]              "SEGGER RTT" NUL padded
    0x10    MaxNumUpBuffers       int32
    0x14    MaxNumDownBuffers     int32
    0x18    aUp[MaxNumUpBuffers]
    ...     aDown[MaxNumDownBuffers]

Two descriptor layouts are understood, because the fields the protocol needs
are the same but the wire layout differs:

``SIMPLE`` (the layout this tool synthesises for tests and the one the task
specifies) - name pointer, Size, Flags, WrOff, RdOff. The ring data follows the
descriptor table in the same block (up channels first, then down channels, each
``Size`` bytes back to back); a descriptor carries no data pointer, so this is
the only place the data can be.

``SEGGER`` (the layout SEGGER's own ``SEGGER_RTT.h`` declares for current RTT
releases) - name pointer, pBuffer pointer, Size, WrOff, RdOff, Flags. Here the
ring data lives wherever ``pBuffer`` points.

Both support 32- and 64-bit targets; a pointer is 4 or 8 bytes and the ``int``
fields are little-endian 32-bit values (Cortex-M targets). The parser validates
sizes, flags and offsets, which is also how a scan decides which of the two
layouts a block uses: a block of the other layout normally fails that check.
"""

from __future__ import annotations

from dataclasses import dataclass, replace
from enum import Enum

from egt.tools.rtt.domain.errors import RttLayoutError
from egt.tools.rtt.domain.ports import MemoryReader

#: The signature in ``acID``; the remaining six bytes are NUL.
RTT_ID = b"SEGGER RTT"
RTT_ID_FIELD = RTT_ID + b"\x00" * (16 - len(RTT_ID))

#: ``acID[16]`` + two int32 counters.
CONTROL_BLOCK_HEADER_SIZE = 24

#: SEGGER_RTT_MAX_NUM_UP_BUFFERS / _DOWN_BUFFERS are small (2 or 3); a block
#: claiming hundreds is not a block, it is a false positive in scanned memory.
MAX_CHANNELS = 32

#: A channel buffer bigger than this is not an RTT buffer.
MAX_BUFFER_SIZE = 64 << 20

#: A name is a NUL-terminated string; stop well before any sane name ends.
NAME_LIMIT = 64

#: Pointers on the targets this tool serves (Cortex-M, and 64-bit targets whose
#: RAM still sits low) stay well below 2^48. A "pointer" above that is two
#: adjacent 32-bit fields read as one 64-bit pointer - i.e. the wrong pointer
#: width - so the check is also what keeps 32- and 64-bit layouts apart.
MAX_ADDRESS = 1 << 48

DIRECTION_UP = "up"
DIRECTION_DOWN = "down"


class BufferLayout(str, Enum):
    """Where the five/six descriptor fields sit."""

    SIMPLE = "simple"
    SEGGER = "segger"


@dataclass(frozen=True, slots=True)
class RttLayout:
    """Pointer width and descriptor flavour; both can be detected from memory."""

    pointer_size: int = 4
    buffer_layout: BufferLayout = BufferLayout.SIMPLE

    def __post_init__(self) -> None:
        if self.pointer_size not in (4, 8):
            raise ValueError(f"pointer_size must be 4 or 8, got {self.pointer_size!r}")
        if not isinstance(self.buffer_layout, BufferLayout):
            raise TypeError(f"buffer_layout must be a BufferLayout, got {self.buffer_layout!r}")

    @property
    def descriptor_size(self) -> int:
        """Bytes one descriptor takes (pointer fields first, then 32-bit fields)."""
        if self.buffer_layout is BufferLayout.SIMPLE:
            return self.pointer_size + 4 * 4
        return 2 * self.pointer_size + 4 * 4

    def control_block_size(self, max_up: int, max_down: int) -> int:
        """Bytes from the signature through the last descriptor."""
        return CONTROL_BLOCK_HEADER_SIZE + (max_up + max_down) * self.descriptor_size


@dataclass(frozen=True, slots=True)
class RttChannel:
    """One up or down channel, with absolute addresses for every live field."""

    index: int
    direction: str
    name: str
    name_address: int
    data_address: int
    size: int
    flags: int
    wr_off_address: int
    rd_off_address: int

    def __post_init__(self) -> None:
        if self.direction not in (DIRECTION_UP, DIRECTION_DOWN):
            raise ValueError(f"direction must be {DIRECTION_UP!r} or {DIRECTION_DOWN!r}")
        if self.size <= 0:
            raise ValueError(f"channel {self.index}: size must be positive, got {self.size!r}")


@dataclass(frozen=True, slots=True)
class RttControlBlock:
    """A parsed control block: where it is, which layout, and its channels."""

    address: int
    pointer_size: int
    buffer_layout: BufferLayout
    max_up: int
    max_down: int
    up: tuple[RttChannel, ...]
    down: tuple[RttChannel, ...]

    @property
    def layout(self) -> RttLayout:
        return RttLayout(self.pointer_size, self.buffer_layout)

    @property
    def channels(self) -> tuple[RttChannel, ...]:
        return self.up + self.down

    def up_channel(self, index: int) -> RttChannel | None:
        return next((channel for channel in self.up if channel.index == index), None)

    def down_channel(self, index: int) -> RttChannel | None:
        return next((channel for channel in self.down if channel.index == index), None)


def _u32(blob: bytes, offset: int) -> int:
    return int.from_bytes(blob[offset : offset + 4], "little")


def _pointer(blob: bytes, offset: int, pointer_size: int) -> int:
    return int.from_bytes(blob[offset : offset + pointer_size], "little")


def _read_name(reader: MemoryReader, address: int, limit: int = NAME_LIMIT) -> str:
    """A NUL-terminated UTF-8 name from target memory; ``""`` for a null pointer."""
    if address <= 0:
        return ""
    raw = reader.read_memory(address, limit)
    end = raw.find(b"\x00")
    if end >= 0:
        raw = raw[:end]
    return raw.decode("utf-8", errors="replace")


def find_control_block(memory: bytes) -> int | None:
    """Offset of the first exact ``SEGGER RTT`` signature, or ``None``.

    The signature is searched at every offset: a control block is naturally
    aligned, but scanning without that assumption costs nothing and catches a
    block a linker placed oddly. The 16-byte field must match exactly (NUL
    padding included) so a stray string in a log buffer is not taken for one.
    """
    offset = memory.find(RTT_ID_FIELD)
    return None if offset < 0 else offset


def _layout_fields(layout: RttLayout) -> tuple[int, int | None, int, int, int, int]:
    """``(name, data or None, size, flags, wr, rd)`` offsets inside a descriptor."""
    pointer = layout.pointer_size
    if layout.buffer_layout is BufferLayout.SIMPLE:
        return (0, None, pointer, pointer + 4, pointer + 8, pointer + 12)
    return (0, pointer, 2 * pointer, 2 * pointer + 12, 2 * pointer + 4, 2 * pointer + 8)


def _checked_offset(name: str, value: int, size: int) -> int:
    if not 0 <= value <= size:
        raise RttLayoutError(f"{name} {value:#x} is outside a {size:#x}-byte buffer")
    return value


def parse_control_block(
    blob: bytes,
    base_address: int = 0,
    *,
    pointer_size: int = 4,
    buffer_layout: BufferLayout = BufferLayout.SIMPLE,
) -> RttControlBlock:
    """Parse a control block whose signature is at ``blob[0]``.

    ``base_address`` is the target address of ``blob[0]``; every returned
    address is absolute. Raises :class:`RttLayoutError` for a signature-less
    or inconsistent block.
    """
    layout = RttLayout(pointer_size, buffer_layout)
    if len(blob) < CONTROL_BLOCK_HEADER_SIZE:
        raise RttLayoutError(
            f"控制块头部被截断：需要 {CONTROL_BLOCK_HEADER_SIZE} 字节，只有 {len(blob)} 字节"
        )
    signature = blob[:16]
    if signature != RTT_ID_FIELD:
        raise RttLayoutError("这里没有 SEGGER RTT 控制块签名")
    max_up = _u32(blob, 16)
    max_down = _u32(blob, 20)
    if not 0 <= max_up <= MAX_CHANNELS or not 0 <= max_down <= MAX_CHANNELS:
        raise RttLayoutError(
            f"通道数量不合理：up={max_up} down={max_down}（上限 {MAX_CHANNELS}）"
        )
    needed = layout.control_block_size(max_up, max_down)
    if len(blob) < needed:
        raise RttLayoutError(
            f"控制块不完整：需要 {needed} 字节，只有 {len(blob)} 字节"
            f"（up={max_up} down={max_down}，描述符 {layout.descriptor_size} 字节）"
        )

    name_off, data_off, size_off, flags_off, wr_off, rd_off = _layout_fields(layout)
    descriptor = layout.descriptor_size
    data_cursor = base_address + needed  # SIMPLE only: the rings follow the table
    channels: list[RttChannel] = []
    for direction, count, first_index in (
        (DIRECTION_UP, max_up, 0),
        (DIRECTION_DOWN, max_down, max_up),
    ):
        for position in range(count):
            offset = CONTROL_BLOCK_HEADER_SIZE + (first_index + position) * descriptor
            selector = f"{direction} 通道 {position}"
            name_address = _pointer(blob, offset + name_off, pointer_size)
            if not 0 < name_address < MAX_ADDRESS:
                raise RttLayoutError(f"{selector}：名称为空指针或地址超出 48 位")
            size = _u32(blob, offset + size_off)
            if not 0 < size <= MAX_BUFFER_SIZE:
                raise RttLayoutError(f"{selector}：缓冲大小 {size} 不合理")
            flags = _u32(blob, offset + flags_off)
            if flags & 0xFF000000:
                raise RttLayoutError(f"{selector}：Flags {flags:#x} 的高 8 位必须为 0")
            wr = _u32(blob, offset + wr_off)
            rd = _u32(blob, offset + rd_off)
            _checked_offset(f"{selector} WrOff", wr, size)
            _checked_offset(f"{selector} RdOff", rd, size)
            if data_off is None:
                data_address = data_cursor
                data_cursor += size
            else:
                data_address = _pointer(blob, offset + data_off, pointer_size)
                if not 0 < data_address < MAX_ADDRESS:
                    raise RttLayoutError(f"{selector}：缓冲数据为空指针或地址超出 48 位")
            channels.append(
                RttChannel(
                    index=position,
                    direction=direction,
                    name="",
                    name_address=name_address,
                    data_address=data_address,
                    size=size,
                    flags=flags,
                    wr_off_address=base_address + offset + wr_off,
                    rd_off_address=base_address + offset + rd_off,
                )
            )
    up = tuple(channel for channel in channels if channel.direction == DIRECTION_UP)
    down = tuple(channel for channel in channels if channel.direction == DIRECTION_DOWN)
    return RttControlBlock(
        address=base_address,
        pointer_size=pointer_size,
        buffer_layout=buffer_layout,
        max_up=max_up,
        max_down=max_down,
        up=up,
        down=down,
    )


def detect_control_block(
    blob: bytes,
    base_address: int = 0,
    *,
    pointer_size: int | None = None,
    buffer_layout: BufferLayout | None = None,
) -> RttControlBlock:
    """Parse a signature-bearing block, trying the layouts when they are not given.

    The first combination that validates wins. Simple is tried first: it is the
    field list this tool is specified against and the layout its tests
    synthesise. On a real SEGGER block the simple reading normally fails at
    once (its ``Size`` would be the ``pBuffer`` pointer, far above any buffer
    size). A target whose RAM starts below 64 MiB can defeat that heuristic in
    principle; specify ``buffer_layout`` explicitly there.
    """
    if pointer_size not in (None, 4, 8):
        raise ValueError(f"pointer_size must be None, 4 or 8, got {pointer_size!r}")
    sizes = (4, 8) if pointer_size is None else (pointer_size,)
    layouts = (
        (BufferLayout.SIMPLE, BufferLayout.SEGGER)
        if buffer_layout is None
        else (buffer_layout,)
    )
    failures: list[str] = []
    for size in sizes:
        for flavour in layouts:
            try:
                return parse_control_block(
                    blob,
                    base_address,
                    pointer_size=size,
                    buffer_layout=flavour,
                )
            except RttLayoutError as exc:
                failures.append(f"{size} 位 {flavour.value}: {exc}")
    raise RttLayoutError("找到了 RTT 签名，但没有一种布局能解析：" + "；".join(failures))


def read_channel_name(
    reader: MemoryReader, channel: RttChannel, limit: int = NAME_LIMIT
) -> str:
    """The channel's name from target memory (``""`` when it has none)."""
    return _read_name(reader, channel.name_address, limit)


def resolve_channel_names(
    control_block: RttControlBlock, reader: MemoryReader, limit: int = NAME_LIMIT
) -> RttControlBlock:
    """Return the block with every channel's name read from the target."""
    up = tuple(
        replace(channel, name=_read_name(reader, channel.name_address, limit))
        for channel in control_block.up
    )
    down = tuple(
        replace(channel, name=_read_name(reader, channel.name_address, limit))
        for channel in control_block.down
    )
    return replace(control_block, up=up, down=down)


__all__ = [
    "CONTROL_BLOCK_HEADER_SIZE",
    "DIRECTION_DOWN",
    "DIRECTION_UP",
    "MAX_BUFFER_SIZE",
    "MAX_CHANNELS",
    "MAX_ADDRESS",
    "NAME_LIMIT",
    "RTT_ID",
    "RTT_ID_FIELD",
    "BufferLayout",
    "RttChannel",
    "RttControlBlock",
    "RttLayout",
    "detect_control_block",
    "find_control_block",
    "parse_control_block",
    "read_channel_name",
    "resolve_channel_names",
]
