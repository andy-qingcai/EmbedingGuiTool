"""Unit tests for the on-disk capture store and sink."""

from __future__ import annotations

import os
import stat
import sys
from datetime import datetime

import pytest

from egt.shared.clock import ManualClock
from egt.tools.serial.application.ports import CaptureError
from egt.tools.serial.domain.stream import DataChunk, Direction, RecordKind, StreamRecord
from egt.tools.serial.infrastructure.binlog import read_binlog
from egt.tools.serial.infrastructure.capture_store import (
    FileCaptureSink,
    FileCaptureStore,
    escape_line_text,
    format_timestamp,
    sanitize_label,
)

SESSION = "abcdef1234567890"


def make_store(tmp_path, clock: ManualClock | None = None) -> tuple[FileCaptureStore, ManualClock]:
    clock = clock or ManualClock()
    return FileCaptureStore(tmp_path / "sessions", clock), clock


def chunk(ts: int, data: bytes, direction: Direction = Direction.RX) -> DataChunk:
    return DataChunk(SESSION, direction, ts, data)


def record(
    ts: int,
    text: str,
    direction: Direction = Direction.RX,
    kind: RecordKind = RecordKind.DATA,
) -> StreamRecord:
    data = b"" if kind is RecordKind.NOTICE else text.encode()
    return StreamRecord(0, SESSION, direction, ts, kind, data, text)


# ---------------------------------------------------------------------------
# helpers
# ---------------------------------------------------------------------------


def test_sanitize_label_keeps_word_chars_and_replaces_the_rest() -> None:
    assert sanitize_label("lab A/1") == "lab_A_1"
    assert sanitize_label("  小车日志  ") == "小车日志"
    assert sanitize_label("a:b*c?") == "a_b_c"  # trailing separators are stripped
    assert sanitize_label("") == "capture"
    assert sanitize_label("///") == "capture"
    assert len(sanitize_label("x" * 500)) == 40


def test_format_timestamp_millisecond_precision() -> None:
    # 2023-11-14 22:13:20.123 UTC == 1_700_000_000_123_000_000 ns (local tz applied)
    stamp = format_timestamp(1_700_000_000_123_000_000)
    date, time_part = stamp.split(" ")
    assert date.count("-") == 2
    assert time_part.endswith(".123")


def test_escape_line_text() -> None:
    assert escape_line_text("a\rb\nc") == "a\\rb\\nc"
    assert escape_line_text("plain") == "plain"


# ---------------------------------------------------------------------------
# FileCaptureStore: run directory and file naming
# ---------------------------------------------------------------------------


def test_run_dir_created_lazily_with_convention_name(tmp_path) -> None:
    store, clock = make_store(tmp_path)
    assert store.run_dir is None
    assert not (tmp_path / "sessions").exists()
    store.create(SESSION, "lab")
    expected_slug = datetime.fromtimestamp(clock.now_ns() / 1e9).strftime("%Y%m%d_%H%M%S")
    run_dir = tmp_path / "sessions" / f"serial_{expected_slug}"
    assert store.run_dir == run_dir
    assert run_dir.is_dir()


def test_create_uses_sanitized_label_and_session_prefix(tmp_path) -> None:
    store, _clock = make_store(tmp_path)
    sink = store.create(SESSION, "lab test/1")
    assert sink.info.raw_path.name == "lab_test_1_abcdef12.bin"
    assert sink.info.text_path.name == "lab_test_1_abcdef12.log"
    sink.close()


def test_create_with_empty_label_falls_back(tmp_path) -> None:
    store, _clock = make_store(tmp_path)
    sink = store.create("sid12345", "///")
    assert sink.info.raw_path.name == "capture_sid12345.bin"
    sink.close()


def test_duplicate_names_get_index_suffix_never_overwrite(tmp_path) -> None:
    store, _clock = make_store(tmp_path)
    s1 = store.create(SESSION, "lab")
    s2 = store.create(SESSION, "lab")
    s3 = store.create(SESSION, "lab")
    paths = {s.info.raw_path.name for s in (s1, s2, s3)}
    assert len(paths) == 3
    assert s2.info.raw_path.name == "lab_abcdef12_1.bin"
    assert s3.info.raw_path.name == "lab_abcdef12_2.bin"
    for sink in (s1, s2, s3):
        sink.close()
    # none of the earlier files was clobbered
    assert s1.info.raw_path.stat().st_size == 8
    assert s2.info.raw_path.stat().st_size == 8


def test_second_store_in_same_run_reuses_run_dir(tmp_path) -> None:
    store_a, clock = make_store(tmp_path)
    store_b, _ = make_store(tmp_path, clock)
    store_a.create(SESSION, "a")
    store_b.create("1111111111111111", "b")
    assert store_a.run_dir == store_b.run_dir
    assert len(list(store_a.run_dir.iterdir())) == 4  # 2 sessions x 2 files


def test_unwritable_base_dir_raises_capture_error(tmp_path) -> None:
    if sys.platform == "win32":
        pytest.skip("POSIX permission model")
    base = tmp_path / "sessions"
    base.mkdir()
    os.chmod(base, stat.S_IRUSR | stat.S_IXUSR)  # read+execute, no write
    try:
        store = FileCaptureStore(base, ManualClock())
        with pytest.raises(CaptureError) as exc_info:
            store.create(SESSION, "lab")
        assert "创建捕获目录" in exc_info.value.args[0]
    finally:
        os.chmod(base, 0o755)


def test_base_dir_parent_is_a_file_raises_capture_error(tmp_path) -> None:
    blocker = tmp_path / "blocker"
    blocker.write_text("not a directory")
    store = FileCaptureStore(blocker / "sessions", ManualClock())
    with pytest.raises(CaptureError):
        store.create(SESSION, "lab")


# ---------------------------------------------------------------------------
# FileCaptureSink: content, counters, lifecycle
# ---------------------------------------------------------------------------


def test_sink_roundtrip_binlog_and_text_log(tmp_path) -> None:
    store, clock = make_store(tmp_path)
    sink = store.create(SESSION, "rt")
    started = clock.now_ns()
    assert sink.info.started_at_ns == started
    sink.write_chunk(chunk(1_000, b"rx-data"))
    sink.write_chunk(chunk(2_000, b"tx", Direction.TX))
    sink.write_record(record(3_000, "hello", Direction.RX))
    sink.write_record(record(4_000, "启动完成\n第二行", Direction.SYS, RecordKind.NOTICE))

    info = sink.info
    # payload bytes only: the 8-byte file header and 13-byte entry framing do not count
    assert info.bytes_written == 7 + 2
    assert info.raw_path.stat().st_size == 8 + (13 + 7) + (13 + 2)

    entries = list(read_binlog(info.raw_path))
    assert [(e.direction, e.timestamp_ns, e.data) for e in entries] == [
        (0, 1_000, b"rx-data"),
        (1, 2_000, b"tx"),
    ]
    lines = info.text_path.read_text(encoding="utf-8").splitlines()
    assert len(lines) == 2
    assert lines[0].startswith("[") and lines[0].endswith("] RX hello")
    assert "\\n" in lines[1]
    body = lines[1].split("] ", 1)[1]  # strip the "[...]" timestamp prefix
    assert body == "SYS 启动完成\\n第二行"
    sink.close()


def test_sink_flushes_every_write_immediately(tmp_path) -> None:
    """Crash-safety semantics: content is on disk right after each write, no close needed."""
    store, _clock = make_store(tmp_path)
    sink = store.create(SESSION, "flush")
    sink.write_chunk(chunk(1, b"early"))
    sink.write_record(record(2, "line"))
    on_disk_bin = sink.info.raw_path.read_bytes()
    on_disk_log = sink.info.text_path.read_text(encoding="utf-8")
    assert on_disk_bin.endswith(b"early")
    assert "line" in on_disk_log
    sink.close()


def test_sink_info_is_a_frozen_snapshot_with_live_counter(tmp_path) -> None:
    store, _clock = make_store(tmp_path)
    sink = store.create(SESSION, "counter")
    before = sink.info
    sink.write_chunk(chunk(1, b"abc"))
    after = sink.info
    assert before.bytes_written == 0
    assert after.bytes_written == 3
    assert after.raw_path.stat().st_size == 8 + 13 + 3
    assert after.raw_path == before.raw_path
    sink.close()


def test_sink_write_after_close_raises(tmp_path) -> None:
    store, _clock = make_store(tmp_path)
    sink = store.create(SESSION, "closed")
    sink.close()
    sink.close()  # idempotent
    with pytest.raises(CaptureError) as chunk_err:
        sink.write_chunk(chunk(1, b"x"))
    assert "捕获已关闭" in chunk_err.value.args[0]
    with pytest.raises(CaptureError):
        sink.write_record(record(2, "x"))
    with pytest.raises(CaptureError):
        sink.flush()


def test_sink_rejects_sys_direction_in_binlog(tmp_path) -> None:
    store, _clock = make_store(tmp_path)
    sink = store.create(SESSION, "sys")
    with pytest.raises(CaptureError):
        sink.write_chunk(chunk(1, b"notice bytes", Direction.SYS))
    sink.close()


def test_sink_satisfies_capture_sink_shape() -> None:
    """Structural check against the CaptureSink port (the Protocol is not runtime_checkable)."""
    assert isinstance(FileCaptureSink.info, property)
    for attribute in ("write_chunk", "write_record", "flush", "close"):
        assert callable(getattr(FileCaptureSink, attribute, None))


def test_concurrent_sinks_do_not_interfere(tmp_path) -> None:
    store, _clock = make_store(tmp_path)
    sink_a = store.create(SESSION, "a")
    sink_b = store.create("1111111111111111", "b")
    sink_a.write_chunk(chunk(1, b"from-a"))
    sink_b.write_chunk(chunk(2, b"from-b", Direction.TX))
    entries_a = list(read_binlog(sink_a.info.raw_path))
    entries_b = list(read_binlog(sink_b.info.raw_path))
    assert [e.data for e in entries_a] == [b"from-a"]
    assert [(e.direction, e.data) for e in entries_b] == [(1, b"from-b")]
    sink_a.close()
    sink_b.close()
