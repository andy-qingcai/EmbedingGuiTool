"""The btsnoop container: file header and packet records.

A btsnoop file is the HCI log an Android bug report ships as
``btsnoop_hci.log``. It holds a 16-byte file header followed by records::

    magic "btsnoop\\0" | version (uint32) | datalink (uint32)
    [optional 8-byte timestamp of the log]

and each record::

    original_length | included_length | flags | cumulative_drops | timestamp

All fields are big-endian. Timestamps count microseconds since year 0 ("ISO
time" as Android calls it); :data:`YEAR_ZERO_TO_UNIX_US` turns them into Unix
microseconds.

Two shapes of the file are read:

* records start right after the 16-byte header (the common case);
* the file carries the optional 8-byte timestamp, so records start at 24.

There is no flag that says which one a file is, so the reader decides by what
looks like a record: at offset 16 first, then at 24. A timestamp that happens
to look like a plausible record header can fool it; that is a documented limit
of the format, not of the decoder.

Damage is reported, never hidden: a bad file header raises
:class:`~egt.tools.hci.domain.errors.BtsnoopFormatError`; a damaged record ends
the parse, keeps everything read before it, and explains in
:attr:`BtsnoopLog.error` which record (and byte offset) was wrong. The payloads
stay in the one ``bytes`` object; the log stores offsets, so a large file costs
its own size plus a few arrays, not a Python object per packet.
"""

from __future__ import annotations

from array import array
from collections.abc import Callable, Iterator
from dataclasses import dataclass

from egt.tools.hci.domain.errors import BtsnoopFormatError

#: What every btsnoop file starts with.
MAGIC = b"btsnoop\0"
#: The only file version the format has.
SUPPORTED_VERSION = 1
#: Datalink type of an HCI UART log with the H4 packet type byte.
DATALINK_H4 = 1002
#: Length of the fixed part of the file header (magic + version + datalink).
FILE_HEADER_BYTES = 16
#: Length of the optional ISO-time field some writers append to the header.
ISO_TIME_BYTES = 8
#: Length of a record header (five big-endian fields).
RECORD_HEADER_BYTES = 24
#: A record longer than this is corrupt, not a packet (an ACL packet is ~1 KB).
MAX_RECORD_BYTES = 1 << 20
#: Microseconds from year 0 (the btsnoop epoch) to the Unix epoch.
YEAR_ZERO_TO_UNIX_US = 0x00DCDDB30F2F8000

#: Flags bit 0: 1 = sent (host -> controller), 0 = received (controller -> host).
FLAG_SENT = 0x01
#: Flags bit 1: a command or event (as opposed to ACL/SCO/ISO data).
FLAG_COMMAND_OR_EVENT = 0x02
#: Bits the format defines; anything else is ignored, as Android ignores it.
KNOWN_FLAGS = FLAG_SENT | FLAG_COMMAND_OR_EVENT

ProgressCallback = Callable[[int, int], None]


def to_unix_us(timestamp_us: int) -> int:
    """A btsnoop timestamp (microseconds since year 0) as Unix microseconds."""
    return timestamp_us - YEAR_ZERO_TO_UNIX_US


@dataclass(frozen=True, slots=True)
class BtsnoopHeader:
    """The file header, as read."""

    version: int
    datalink: int
    #: The optional header timestamp (microseconds since year 0); ``None`` when absent.
    iso_timestamp_us: int | None = None

    @property
    def is_h4(self) -> bool:
        """Whether the records carry the H4 packet type byte (datalink 1002)."""
        return self.datalink == DATALINK_H4

    @property
    def datalink_text(self) -> str:
        """The datalink as the display names it; unknown values stay as numbers."""
        if self.is_h4:
            return f"{self.datalink}（HCI UART H4）"
        return f"{self.datalink}（未知链路类型，仍按 H4 尝试解析）"

    @property
    def iso_timestamp_unix_us(self) -> int | None:
        if self.iso_timestamp_us is None:
            return None
        return to_unix_us(self.iso_timestamp_us)


@dataclass(frozen=True, slots=True)
class BtsnoopStats:
    """Counters over a whole log (or over what could be read of it)."""

    total: int = 0
    commands: int = 0
    events: int = 0
    acl: int = 0
    sco: int = 0
    iso: int = 0
    unknown: int = 0
    #: The highest cumulative drop count seen; 0 when the log reports none.
    drops: int = 0
    #: Unix microseconds of the first and last record; ``None`` without records.
    first_timestamp_us: int | None = None
    last_timestamp_us: int | None = None


@dataclass(frozen=True, slots=True)
class BtsnoopRecord:
    """One record of the log, materialised on request."""

    index: int
    #: Microseconds since year 0, exactly as the file stores it.
    timestamp_us: int
    original_length: int
    included_length: int
    flags: int
    cumulative_drops: int
    #: The included bytes, starting with the H4 packet type when there is one.
    payload: memoryview

    @property
    def unix_timestamp_us(self) -> int:
        return to_unix_us(self.timestamp_us)

    @property
    def sent(self) -> bool:
        """``True`` when the host sent the packet (flags bit 0)."""
        return bool(self.flags & FLAG_SENT)

    @property
    def command_or_event(self) -> bool:
        """Whether flags bit 1 says command/event (informational; H4 type wins)."""
        return bool(self.flags & FLAG_COMMAND_OR_EVENT)

    @property
    def packet_type(self) -> int | None:
        """The H4 packet type byte, or ``None`` for a record without data."""
        return self.payload[0] if len(self.payload) else None


class BtsnoopLog:
    """A parsed log: the file bytes plus one compact entry per record.

    Immutable in practice: the arrays are filled while parsing and never
    touched afterwards, so a reader may keep a reference and read records from
    another thread.
    """

    __slots__ = (
        "header",
        "data",
        "error",
        "_offsets",
        "_lengths",
        "_originals",
        "_flags",
        "_drops",
        "_timestamps",
        "_stats",
    )

    def __init__(
        self,
        header: BtsnoopHeader,
        data: bytes,
        *,
        offsets: array,
        lengths: array,
        originals: array,
        flags: array,
        drops: array,
        timestamps: array,
        stats: BtsnoopStats,
        error: str | None = None,
    ) -> None:
        self.header = header
        self.data = data
        self.error = error
        self._offsets = offsets
        self._lengths = lengths
        self._originals = originals
        self._flags = flags
        self._drops = drops
        self._timestamps = timestamps
        self._stats = stats

    def __len__(self) -> int:
        return len(self._offsets)

    @property
    def stats(self) -> BtsnoopStats:
        return self._stats

    @property
    def truncated(self) -> bool:
        """Whether the parse stopped before the end of the file."""
        return self.error is not None

    def record(self, index: int) -> BtsnoopRecord:
        """Record ``index``; raises ``IndexError`` when the log does not hold it."""
        if not isinstance(index, int) or isinstance(index, bool):
            raise TypeError(f"record index must be an int, got {index!r}")
        if index < 0 or index >= len(self._offsets):
            raise IndexError(f"record {index} is outside 0..{len(self._offsets) - 1}")
        start = self._offsets[index]
        length = self._lengths[index]
        return BtsnoopRecord(
            index=index,
            timestamp_us=self._timestamps[index],
            original_length=self._originals[index],
            included_length=length,
            flags=self._flags[index],
            cumulative_drops=self._drops[index],
            payload=memoryview(self.data)[start : start + length],
        )

    def records(self) -> Iterator[BtsnoopRecord]:
        for index in range(len(self)):
            yield self.record(index)

    def packet_type(self, index: int) -> int | None:
        """The H4 type byte of record ``index`` without materialising it."""
        length = self._lengths[index]
        if not length:
            return None
        return self.data[self._offsets[index]]

    def flags(self, index: int) -> int:
        return self._flags[index]

    def sent(self, index: int) -> bool:
        return bool(self._flags[index] & FLAG_SENT)

    def timestamp_us(self, index: int) -> int:
        """The raw (year-0) timestamp of record ``index``."""
        return self._timestamps[index]


def _looks_like_record(data: bytes, offset: int) -> bool:
    """Whether a record header at ``offset`` is plausible (and its data fits)."""
    remaining = len(data) - offset
    if remaining == 0:
        return True  # a header timestamp with no records after it
    if remaining < RECORD_HEADER_BYTES:
        return False
    original = int.from_bytes(data[offset : offset + 4], "big")
    included = int.from_bytes(data[offset + 4 : offset + 8], "big")
    flags = int.from_bytes(data[offset + 8 : offset + 12], "big")
    if original == 0 or original > MAX_RECORD_BYTES:
        return False
    if included > original or flags & ~KNOWN_FLAGS:
        return False
    if remaining < RECORD_HEADER_BYTES + included:
        return False
    return True


def _detect_records_offset(data: bytes) -> int:
    """Where the first record starts: 16 for a plain header, 24 with the ISO time."""
    if len(data) <= FILE_HEADER_BYTES:
        return FILE_HEADER_BYTES
    if _looks_like_record(data, FILE_HEADER_BYTES):
        return FILE_HEADER_BYTES
    with_time = FILE_HEADER_BYTES + ISO_TIME_BYTES
    if (
        len(data) >= with_time
        and data[FILE_HEADER_BYTES:with_time] != b"\x00" * ISO_TIME_BYTES
        and _looks_like_record(data, with_time)
    ):
        return with_time
    return FILE_HEADER_BYTES


def parse_btsnoop(
    data: bytes,
    *,
    progress: ProgressCallback | None = None,
    progress_every: int = 2000,
) -> BtsnoopLog:
    """Read ``data`` as a btsnoop log.

    Raises :class:`BtsnoopFormatError` for a header that is not btsnoop (or a
    version this reader does not know). A damaged record does not raise: the
    log keeps the records read before it and :attr:`BtsnoopLog.error` says
    which one was wrong. ``progress(records_seen, byte_offset)`` is called on
    the parsing thread every ``progress_every`` records.
    """
    size = len(data)
    if size < FILE_HEADER_BYTES:
        raise BtsnoopFormatError(
            f"文件太短：{size} 字节，连 btsnoop 文件头（{FILE_HEADER_BYTES} 字节）都不够"
        )
    if data[: len(MAGIC)] != MAGIC:
        actual = bytes(data[: len(MAGIC)])
        raise BtsnoopFormatError(
            f"不是 btsnoop 文件：文件头是 {actual!r}，应为 {MAGIC!r}"
        )
    version = int.from_bytes(data[8:12], "big")
    if version != SUPPORTED_VERSION:
        raise BtsnoopFormatError(f"不支持的 btsnoop 版本 {version}（只支持 {SUPPORTED_VERSION}）")
    datalink = int.from_bytes(data[12:16], "big")

    offset = _detect_records_offset(data)
    iso_timestamp_us: int | None = None
    if offset > FILE_HEADER_BYTES:
        iso_timestamp_us = int.from_bytes(data[FILE_HEADER_BYTES:offset], "big")
    header = BtsnoopHeader(version=version, datalink=datalink, iso_timestamp_us=iso_timestamp_us)

    offsets = array("Q")
    lengths = array("I")
    originals = array("I")
    flags = array("I")
    drops = array("I")
    timestamps = array("Q")

    commands = events = acl = sco = iso = unknown = 0
    max_drops = 0
    first_ts: int | None = None
    last_ts: int | None = None
    error: str | None = None
    step = max(int(progress_every), 1)

    while offset < size:
        index = len(offsets)
        remaining = size - offset
        if remaining < RECORD_HEADER_BYTES:
            error = (
                f"第 {index} 条记录不完整（文件偏移 {offset}）："
                f"需要 {RECORD_HEADER_BYTES} 字节的记录头，只剩 {remaining} 字节"
            )
            break
        original = int.from_bytes(data[offset : offset + 4], "big")
        included = int.from_bytes(data[offset + 4 : offset + 8], "big")
        record_flags = int.from_bytes(data[offset + 8 : offset + 12], "big")
        cumulative = int.from_bytes(data[offset + 12 : offset + 16], "big")
        timestamp = int.from_bytes(data[offset + 16 : offset + 24], "big")

        if original > MAX_RECORD_BYTES:
            error = (
                f"第 {index} 条记录（文件偏移 {offset}）的 original_length={original} "
                f"超过上限 {MAX_RECORD_BYTES}，文件可能已损坏"
            )
            break
        if included > original:
            error = (
                f"第 {index} 条记录（文件偏移 {offset}）的 included_length={included} "
                f"大于 original_length={original}"
            )
            break
        end = offset + RECORD_HEADER_BYTES + included
        if end > size:
            available = size - offset - RECORD_HEADER_BYTES
            error = (
                f"第 {index} 条记录不完整（文件偏移 {offset}）："
                f"记录头声明 {included} 字节数据，文件只剩 {available} 字节"
            )
            break

        payload_start = offset + RECORD_HEADER_BYTES
        packet_type = data[payload_start] if included else None
        if packet_type == 0x01:
            commands += 1
        elif packet_type == 0x02:
            acl += 1
        elif packet_type == 0x03:
            sco += 1
        elif packet_type == 0x04:
            events += 1
        elif packet_type == 0x05:
            iso += 1
        else:
            unknown += 1

        offsets.append(payload_start)
        lengths.append(included)
        originals.append(original)
        flags.append(record_flags)
        drops.append(cumulative)
        timestamps.append(timestamp)
        if cumulative > max_drops:
            max_drops = cumulative
        unix_us = to_unix_us(timestamp)
        if first_ts is None:
            first_ts = unix_us
        last_ts = unix_us

        offset = end
        if progress is not None and len(offsets) % step == 0:
            progress(len(offsets), offset)

    stats = BtsnoopStats(
        total=len(offsets),
        commands=commands,
        events=events,
        acl=acl,
        sco=sco,
        iso=iso,
        unknown=unknown,
        drops=max_drops,
        first_timestamp_us=first_ts,
        last_timestamp_us=last_ts,
    )
    return BtsnoopLog(
        header,
        data,
        offsets=offsets,
        lengths=lengths,
        originals=originals,
        flags=flags,
        drops=drops,
        timestamps=timestamps,
        stats=stats,
        error=error,
    )
