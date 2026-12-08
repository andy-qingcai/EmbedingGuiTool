"""Lossless capture file format (``.bin``) with its reader.

File layout, all integers big-endian::

    offset  size  field
    0       4     magic  b"EGTS"
    4       1     version (currently 1)
    5       1     flags (0; reserved for the future)
    6       2     reserved (0, ignored by the reader)
    --- per entry, repeated ----------------------------------------
    +0      1     direction  0 = RX, 1 = TX
    +1      8     timestamp_ns (u64, wall clock at the first payload byte)
    +9      4     length (u32, payload bytes that follow)

Truncation semantics: a writer crash can cut the file mid-entry. The reader
yields every COMPLETE entry, then stops and sets ``reader.truncated = True``
(non-strict default) or raises :class:`CaptureError` immediately (strict). A
damaged header (bad magic/version/too short) is corruption, not truncation,
and always raises.
"""

from __future__ import annotations

import struct
from collections.abc import Iterator
from pathlib import Path
from typing import BinaryIO

from egt.tools.serial.application.ports import CaptureError

MAGIC = b"EGTS"
VERSION = 1

#: direction byte values
DIR_RX = 0
DIR_TX = 1

_HEADER = struct.Struct(">4sBBH")  # magic, version, flags, reserved
_ENTRY = struct.Struct(">BQI")  # direction, timestamp_ns, length

HEADER_SIZE = _HEADER.size  # 8
ENTRY_HEADER_SIZE = _ENTRY.size  # 13


def write_header(stream: BinaryIO) -> int:
    """Write the 8-byte file header. Returns the byte count."""
    stream.write(_HEADER.pack(MAGIC, VERSION, 0, 0))
    return HEADER_SIZE


def append_entry(stream: BinaryIO, direction: int, timestamp_ns: int, data: bytes) -> int:
    """Append one framed entry. Returns the byte count (header + payload).

    ``direction`` must be :data:`DIR_RX` or :data:`DIR_TX`; the caller owns
    flushing.
    """
    if direction not in (DIR_RX, DIR_TX):
        raise CaptureError(f"无法写入 binlog：方向 {direction!r} 不是 0(RX) 或 1(TX)")
    stream.write(_ENTRY.pack(direction, timestamp_ns, len(data)))
    stream.write(data)
    return ENTRY_HEADER_SIZE + len(data)


class BinlogEntry:
    """One complete entry read back from a ``.bin`` file."""

    __slots__ = ("direction", "timestamp_ns", "data")

    def __init__(self, direction: int, timestamp_ns: int, data: bytes) -> None:
        self.direction = direction
        self.timestamp_ns = timestamp_ns
        self.data = data

    def __repr__(self) -> str:  # pragma: no cover - debugging aid
        return (
            f"BinlogEntry(direction={self.direction}, "
            f"timestamp_ns={self.timestamp_ns}, data={self.data!r})"
        )

    def __eq__(self, other: object) -> bool:
        if not isinstance(other, BinlogEntry):
            return NotImplemented
        return (self.direction, self.timestamp_ns, self.data) == (
            other.direction,
            other.timestamp_ns,
            other.data,
        )


class BinlogReader(Iterator[BinlogEntry]):
    """Iterator over the entries of a ``.bin`` capture file.

    The header is validated eagerly at construction. Entries are yielded one
    by one; after exhaustion ``truncated`` tells whether the file ended
    mid-entry (crash cut). ``strict=True`` raises :class:`CaptureError` at the
    truncation point instead of stopping quietly. Iterating to exhaustion
    closes the file; ``close()`` / the context manager cover early exits.
    """

    def __init__(self, path: Path, *, strict: bool = False) -> None:
        self.truncated = False
        self._strict = strict
        try:
            self._file = open(path, "rb")
        except OSError as exc:
            raise CaptureError(f"无法打开 binlog 文件 {path}：{exc}") from exc
        self._closed = False
        try:
            self._check_header()
            self._iter = self._entries()
        except BaseException:
            self._file.close()
            raise

    def _check_header(self) -> None:
        header = self._file.read(HEADER_SIZE)
        if len(header) < HEADER_SIZE:
            raise CaptureError(f"binlog 文件头不完整（{len(header)}/8 字节）：{self._describe()}")
        magic, version, _flags, _reserved = _HEADER.unpack(header)
        if magic != MAGIC:
            raise CaptureError(f"binlog 魔数错误（应为 {MAGIC!r}）：{self._describe()}")
        if version != VERSION:
            raise CaptureError(
                f"binlog 版本不支持（文件 {version}，本程序 {VERSION}）：{self._describe()}"
            )

    def _describe(self) -> str:
        return f"{self._file.name}"

    def _entries(self) -> Iterator[BinlogEntry]:
        while True:
            head = self._file.read(ENTRY_HEADER_SIZE)
            if not head:
                return
            if len(head) < ENTRY_HEADER_SIZE:
                self._mark_truncated(f"记录头被截断（{len(head)}/{ENTRY_HEADER_SIZE} 字节）")
                return
            direction, timestamp_ns, length = _ENTRY.unpack(head)
            if direction not in (DIR_RX, DIR_TX):
                raise CaptureError(f"binlog 记录方向非法（{direction}）：{self._describe()}")
            data = self._file.read(length)
            if len(data) < length:
                self._mark_truncated(f"记录载荷被截断（{len(data)}/{length} 字节）")
                return
            yield BinlogEntry(direction, timestamp_ns, data)

    def _mark_truncated(self, detail: str) -> None:
        self.truncated = True
        if self._strict:
            raise CaptureError(f"binlog 尾部被截断：{detail}（{self._describe()}）")

    def __next__(self) -> BinlogEntry:
        try:
            return next(self._iter)
        except StopIteration:
            self.close()
            raise

    def __iter__(self) -> BinlogReader:
        return self

    def close(self) -> None:
        if not self._closed:
            self._closed = True
            self._file.close()

    def __enter__(self) -> BinlogReader:
        return self

    def __exit__(self, *exc_info: object) -> None:
        self.close()


def read_binlog(path: Path, *, strict: bool = False) -> BinlogReader:
    """Open a ``.bin`` capture for reading; see :class:`BinlogReader`."""
    return BinlogReader(path, strict=strict)
