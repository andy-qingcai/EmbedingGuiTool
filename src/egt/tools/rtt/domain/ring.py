"""RTT ring-buffer arithmetic and the reads/writes a host performs on one.

The target keeps two 32-bit offsets per buffer. For an up buffer the target
writes at ``WrOff`` and the host reads at ``RdOff``; for a down buffer the host
writes at ``WrOff`` and the target reads at ``RdOff``. SEGGER reserves one byte
so that ``WrOff == RdOff`` always means empty and a full buffer still has
distinct offsets; the same rule is used here (``free = size - 1 - used``).

The functions read the *live* offsets from target memory each time (the target
advances ``WrOff`` while we poll) and return the new offset instead of writing
it: the caller decides whether to commit the consumption with
:func:`write_rd_off` / :func:`write_wr_off`.
"""

from __future__ import annotations

from dataclasses import dataclass

from egt.tools.rtt.domain.errors import RttBufferError, RttMemoryError
from egt.tools.rtt.domain.layout import DIRECTION_DOWN, DIRECTION_UP, RttChannel
from egt.tools.rtt.domain.ports import MemoryReader, MemoryWriter


@dataclass(frozen=True, slots=True)
class UpRead:
    """Bytes read from an up channel and the ``RdOff`` that consumes them."""

    data: bytes
    rd_off: int
    wr_off: int
    size: int


@dataclass(frozen=True, slots=True)
class DownWrite:
    """Outcome of a down-buffer write: how much fit and the advanced ``WrOff``."""

    requested: int
    written: int
    wr_off: int
    rd_off: int
    size: int

    @property
    def truncated(self) -> bool:
        return self.written < self.requested


def read_u32(reader: MemoryReader, address: int) -> int:
    """One little-endian 32-bit field from target memory."""
    raw = reader.read_memory(address, 4)
    if len(raw) != 4:
        raise RttMemoryError(
            f"读取 {address:#x} 处的 32 位字段失败：只收到 {len(raw)} 字节"
        )
    return int.from_bytes(raw, "little")


def write_u32(writer: MemoryWriter, address: int, value: int) -> None:
    """One little-endian 32-bit field into target memory."""
    if not 0 <= value <= 0xFFFFFFFF:
        raise ValueError(f"value must fit in 32 bits, got {value!r}")
    writer.write_memory(address, value.to_bytes(4, "little"))


def used_bytes(size: int, wr_off: int, rd_off: int) -> int:
    """Bytes currently in the ring; ``0`` when both offsets are equal (empty)."""
    if size <= 0:
        raise RttBufferError(f"缓冲大小必须为正，收到 {size}")
    return (wr_off - rd_off) % size


def free_bytes(size: int, wr_off: int, rd_off: int) -> int:
    """Bytes a write can still take; one byte is reserved to tell full from empty."""
    used = used_bytes(size, wr_off, rd_off)
    return max(size - 1 - used, 0)


def _normalise(size: int, offset: int) -> int:
    """A target may briefly expose ``Size`` as an offset; wrap it."""
    return offset % size


def read_offsets(channel: RttChannel, reader: MemoryReader) -> tuple[int, int]:
    """``(WrOff, RdOff)`` as they are in target memory now, wrapped into the buffer."""
    wr = _normalise(channel.size, read_u32(reader, channel.wr_off_address))
    rd = _normalise(channel.size, read_u32(reader, channel.rd_off_address))
    return wr, rd


def write_rd_off(channel: RttChannel, writer: MemoryWriter, rd_off: int) -> None:
    write_u32(writer, channel.rd_off_address, rd_off % channel.size)


def write_wr_off(channel: RttChannel, writer: MemoryWriter, wr_off: int) -> None:
    write_u32(writer, channel.wr_off_address, wr_off % channel.size)


def read_up_buffer(
    channel: RttChannel,
    reader: MemoryReader,
    *,
    max_bytes: int | None = None,
) -> UpRead:
    """Read what an up channel holds now (at most ``max_bytes``), without consuming it.

    The returned ``rd_off`` is the value to write back with :func:`write_rd_off`
    once the bytes are accepted; the target may have written more in the
    meantime, which the next poll picks up. A short read from target memory
    returns the bytes that did arrive and advances by exactly that many.
    """
    if channel.direction != DIRECTION_UP:
        raise RttBufferError(f"通道 {channel.index} 不是 up 通道")
    if max_bytes is not None and max_bytes < 0:
        raise ValueError(f"max_bytes must be >= 0, got {max_bytes!r}")
    wr, rd = read_offsets(channel, reader)
    available = used_bytes(channel.size, wr, rd)
    if max_bytes is not None:
        available = min(available, max_bytes)
    if available == 0:
        return UpRead(b"", rd, wr, channel.size)

    first = min(available, channel.size - rd)
    data = bytearray(reader.read_memory(channel.data_address + rd, first))
    if len(data) < first:
        return UpRead(bytes(data), (rd + len(data)) % channel.size, wr, channel.size)
    remaining = available - first
    if remaining:
        data += reader.read_memory(channel.data_address, remaining)
    return UpRead(bytes(data), (rd + len(data)) % channel.size, wr, channel.size)


def write_down_buffer(
    channel: RttChannel,
    reader: MemoryReader,
    writer: MemoryWriter,
    data: bytes,
) -> DownWrite:
    """Write as much of ``data`` as fits into a down channel and advance ``WrOff``.

    A full buffer writes nothing (``written == 0``, ``truncated`` is true); the
    caller reports how much was accepted. ``data`` must not be empty - that is a
    caller defect, not a full buffer.
    """
    if channel.direction != DIRECTION_DOWN:
        raise RttBufferError(f"通道 {channel.index} 不是 down 通道")
    if not data:
        raise ValueError("data must not be empty")
    wr, rd = read_offsets(channel, reader)
    free = free_bytes(channel.size, wr, rd)
    take = min(len(data), free)
    if take == 0:
        return DownWrite(len(data), 0, wr, rd, channel.size)

    first = min(take, channel.size - wr)
    writer.write_memory(channel.data_address + wr, bytes(data[:first]))
    if take > first:
        writer.write_memory(channel.data_address, bytes(data[first:take]))
    new_wr = (wr + take) % channel.size
    write_wr_off(channel, writer, new_wr)
    return DownWrite(len(data), take, new_wr, rd, channel.size)


__all__ = [
    "DownWrite",
    "UpRead",
    "free_bytes",
    "read_offsets",
    "read_u32",
    "read_up_buffer",
    "used_bytes",
    "write_down_buffer",
    "write_rd_off",
    "write_u32",
    "write_wr_off",
]
