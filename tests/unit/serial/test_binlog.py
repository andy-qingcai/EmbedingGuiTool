"""Unit tests for the lossless binlog format and its reader."""

from __future__ import annotations

import struct
from pathlib import Path

import pytest

from egt.tools.serial.application.ports import CaptureError
from egt.tools.serial.infrastructure.binlog import (
    DIR_RX,
    DIR_TX,
    ENTRY_HEADER_SIZE,
    HEADER_SIZE,
    MAGIC,
    VERSION,
    BinlogEntry,
    BinlogReader,
    append_entry,
    read_binlog,
    write_header,
)

_HEADER = struct.Struct(">4sBBH")
_ENTRY = struct.Struct(">BQI")


def build_file_bytes(entries: list[tuple[int, int, bytes]]) -> bytes:
    """Independent construction of a valid file (checks the documented layout)."""
    out = _HEADER.pack(MAGIC, VERSION, 0, 0)
    for direction, ts, data in entries:
        out += _ENTRY.pack(direction, ts, len(data)) + data
    return out


def write_file(tmp_path, entries: list[tuple[int, int, bytes]], *, cut: int = 0) -> Path:
    path = tmp_path / "capture.bin"
    payload = build_file_bytes(entries)
    path.write_bytes(payload[: len(payload) - cut] if cut else payload)
    return path


ENTRIES = [
    (DIR_RX, 1_000, b"first rx"),
    (DIR_TX, 2_000, b"tx bytes"),
    (DIR_RX, 3_000, "中文负载".encode()),
]


# ---------------------------------------------------------------------------
# writer primitives
# ---------------------------------------------------------------------------


def test_write_header_layout(tmp_path) -> None:
    path = tmp_path / "h.bin"
    with open(path, "wb") as stream:
        written = write_header(stream)
    assert written == HEADER_SIZE == 8
    raw = path.read_bytes()
    assert raw == b"EGTS" + bytes([1, 0, 0, 0])


def test_append_entry_layout_and_byte_count(tmp_path) -> None:
    path = tmp_path / "a.bin"
    with open(path, "wb") as stream:
        write_header(stream)
        assert append_entry(stream, DIR_TX, 42, b"abc") == ENTRY_HEADER_SIZE + 3
    raw = path.read_bytes()
    assert raw[8:8 + ENTRY_HEADER_SIZE] == _ENTRY.pack(DIR_TX, 42, 3)
    assert raw[8 + ENTRY_HEADER_SIZE:] == b"abc"


def test_append_entry_rejects_unknown_direction(tmp_path) -> None:
    with open(tmp_path / "x.bin", "wb") as stream:
        with pytest.raises(CaptureError):
            append_entry(stream, 7, 1, b"x")


# ---------------------------------------------------------------------------
# happy path roundtrip
# ---------------------------------------------------------------------------


def test_roundtrip_all_entries(tmp_path) -> None:
    path = write_file(tmp_path, ENTRIES)
    with BinlogReader(path) as reader:
        assert list(reader) == [
            BinlogEntry(direction, ts, data)
            for direction, ts, data in ENTRIES
        ]
        assert reader.truncated is False


def test_roundtrip_zero_length_payload(tmp_path) -> None:
    path = write_file(tmp_path, [(DIR_RX, 5, b"")])
    entries = list(read_binlog(path))
    assert entries == [BinlogEntry(DIR_RX, 5, b"")]


def test_header_only_file_has_no_entries(tmp_path) -> None:
    path = write_file(tmp_path, [])
    reader = read_binlog(path)
    assert list(reader) == []
    assert reader.truncated is False


def test_read_nonexistent_file_raises(tmp_path) -> None:
    with pytest.raises(CaptureError):
        read_binlog(tmp_path / "missing.bin")


# ---------------------------------------------------------------------------
# corruption (always raises, strict or not)
# ---------------------------------------------------------------------------


def test_bad_magic_raises(tmp_path) -> None:
    path = tmp_path / "bad.bin"
    path.write_bytes(b"NOPE" + bytes(4))
    with pytest.raises(CaptureError) as exc_info:
        read_binlog(path)
    assert "魔数" in exc_info.value.args[0]


def test_bad_version_raises(tmp_path) -> None:
    path = tmp_path / "v2.bin"
    path.write_bytes(_HEADER.pack(MAGIC, 99, 0, 0))
    with pytest.raises(CaptureError):
        read_binlog(path)


def test_short_header_raises_even_non_strict(tmp_path) -> None:
    path = tmp_path / "cut.bin"
    path.write_bytes(b"EGTS\x01")  # 6 of 8 header bytes
    with pytest.raises(CaptureError):
        read_binlog(path, strict=False)


def test_bad_direction_byte_raises(tmp_path) -> None:
    path = tmp_path / "dir.bin"
    broken = build_file_bytes([(7, 1, b"x")])  # direction 7 does not exist
    path.write_bytes(broken)
    reader = read_binlog(path)
    with pytest.raises(CaptureError):
        list(reader)


# ---------------------------------------------------------------------------
# truncation (crash cut): default stop-and-flag, strict raises
# ---------------------------------------------------------------------------


def test_truncated_record_header_stops_and_flags(tmp_path) -> None:
    path = write_file(tmp_path, ENTRIES, cut=10)  # cuts into the 3rd record header
    reader = read_binlog(path)
    first = next(reader)
    second = next(reader)
    assert (first.data, second.data) == (b"first rx", b"tx bytes")
    with pytest.raises(StopIteration):
        next(reader)
    assert reader.truncated is True
    reader.close()


def test_truncated_payload_stops_and_flags(tmp_path) -> None:
    entries = [(DIR_RX, 1, b"complete"), (DIR_TX, 2, b"cut-here")]
    path = write_file(tmp_path, entries, cut=4)  # 4 payload bytes missing at tail
    reader = read_binlog(path)
    assert next(reader).data == b"complete"
    with pytest.raises(StopIteration):
        next(reader)
    assert reader.truncated is True
    reader.close()


def test_strict_mode_raises_at_truncation_point(tmp_path) -> None:
    path = write_file(tmp_path, ENTRIES, cut=5)
    reader = read_binlog(path, strict=True)
    assert next(reader).data == b"first rx"
    assert next(reader).data == b"tx bytes"
    with pytest.raises(CaptureError) as exc_info:
        next(reader)
    assert "截断" in exc_info.value.args[0]
    reader.close()


def test_truncation_after_last_complete_entry_not_reported(tmp_path) -> None:
    path = write_file(tmp_path, ENTRIES)
    reader = read_binlog(path)
    assert len(list(reader)) == 3
    assert reader.truncated is False
