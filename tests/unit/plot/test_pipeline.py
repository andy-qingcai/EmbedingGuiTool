"""StreamPipeline tests: line splitting, decoding, retention, rebuild, drops.

Pure single-thread tests: no threads, no ports, deterministic bytes in and
rows out. The store is read through ``value_at`` / ``read`` after every step.
"""

from __future__ import annotations

import math
import struct
from datetime import datetime

import pytest

from egt.tools.plot.application.pipeline import MAX_LINE_BYTES, RETAINED_BYTES, StreamPipeline
from egt.tools.plot.domain.errors import ParserSpecError
from egt.tools.plot.domain.spec import ParseKind, ParserSpec

KV = ParserSpec(kind=ParseKind.KEY_VALUE)


def make(spec: ParserSpec = KV, **kwargs: object) -> StreamPipeline:
    return StreamPipeline(spec, **kwargs)


def feed(pipeline: StreamPipeline, data: bytes, ts: int = 1_000) -> int:
    return pipeline.feed(data, timestamp_ns=ts)


# ---- text kinds -------------------------------------------------------------------


class TestLineSplitting:
    def test_breaks_across_chunks_lf_cr_and_crlf(self) -> None:
        pipeline = make()
        feed(pipeline, b"T=1\nT=2\r")
        feed(pipeline, b"\r\nT=3\r")
        feed(pipeline, b"\nT=4")
        assert pipeline.store.row_count == 3  # the empty line is ignored
        assert [pipeline.store.value_at("T", i) for i in range(3)] == [1.0, 2.0, 3.0]
        feed(pipeline, b"\n")
        assert pipeline.store.value_at("T", 3) == 4.0
        assert pipeline.stats.lines == 4

    def test_a_carriage_return_alone_ends_a_line(self) -> None:
        # Firmware that ends its lines with "\r" only: three lines here, not one
        # line in which the last key silently wins.
        pipeline = make()
        assert feed(pipeline, b"T=1\rT=2\r") == 2
        assert pipeline.stats.lines == 2 and pipeline.stats.skipped_bytes == 0
        columns = make(ParserSpec(kind=ParseKind.DELIMITED, header=False))
        assert feed(columns, b"1\r2\r3\r") == 3
        assert [columns.store.value_at("ch1", index) for index in range(3)] == [1.0, 2.0, 3.0]

    def test_partial_line_waits_for_its_terminator(self) -> None:
        pipeline = make()
        assert feed(pipeline, b"T=1\nT=") == 1
        assert feed(pipeline, b"2") == 0
        assert pipeline.store.row_count == 1
        assert feed(pipeline, b"\n") == 1
        assert pipeline.store.value_at("T", 1) == 2.0

    def test_finish_parses_the_pending_line(self) -> None:
        pipeline = make()
        feed(pipeline, b"T=1\nT=2")
        assert pipeline.finish() == 1
        assert pipeline.store.row_count == 2
        assert pipeline.store.value_at("T", 1) == 2.0
        assert pipeline.finish() == 0  # idempotent once the stream is done

    def test_flush_keeps_a_text_partial_line(self) -> None:
        pipeline = make()
        feed(pipeline, b"T=1\nT=2")
        assert pipeline.flush() == 0
        assert pipeline.store.row_count == 1
        assert pipeline.finish() == 1

    def test_overlong_line_is_cut_and_counted(self) -> None:
        pipeline = make(ParserSpec(kind=ParseKind.DELIMITED, header=False))  # a linear splitter
        rest = 5000
        feed(pipeline, b"z" * (MAX_LINE_BYTES + rest))  # no terminator yet
        feed(pipeline, b"\n25.5\n")
        stats = pipeline.stats
        assert stats.lines == 2  # the cut line was parsed, then 25.5
        assert stats.unparsed == 1  # the cut line carries no number
        assert stats.skipped_bytes == rest  # the discarded tail up to the terminator
        assert pipeline.store.row_count == 1
        assert pipeline.store.value_at("ch1", 0) == 25.5

    def test_undecodable_bytes_become_replacement_characters(self) -> None:
        pipeline = make()
        feed(pipeline, b"\xff=5\nT=6\n")
        stats = pipeline.stats
        assert stats.lines == 2
        assert stats.unparsed == 1  # U+FFFD is no key start character
        assert pipeline.store.row_count == 1
        assert pipeline.store.value_at("T", 0) == 6.0

    def test_capture_prefix_sets_the_row_time(self) -> None:
        pipeline = make()
        stamp = datetime(2026, 12, 9, 8, 30, 0)
        prefix = stamp.strftime("[%Y-%m-%d %H:%M:%S.500] RX ")
        expected = int(stamp.timestamp()) * 1_000_000_000 + 500_000_000
        feed(pipeline, f"{prefix}T=7\n".encode(), ts=42)
        assert pipeline.store.timestamp_at(0) == expected
        assert pipeline.store.value_at("T", 0) == 7.0

    def test_sent_and_tool_lines_of_a_capture_log_are_not_data(self) -> None:
        # Without this the first SYS line would be taken for the CSV header and
        # the real header would be parsed as a data line: the names would be lost.
        pipeline = make(ParserSpec(kind=ParseKind.DELIMITED))
        notice = "[2026-12-09 01:39:46.023] SYS 落盘已开始".encode()
        log = (
            notice
            + b"\n[2026-12-09 01:39:46.123] TX ping\n"
            + b"[2026-12-09 01:39:46.223] RX a,b\n[2026-12-09 01:39:46.323] RX 1,2\n"
        )
        feed(pipeline, log)
        assert pipeline.store.row_count == 1
        assert pipeline.store.value_at("a", 0) == 1.0 and pipeline.store.value_at("b", 0) == 2.0
        assert (pipeline.stats.lines, pipeline.stats.header_lines, pipeline.stats.unparsed) == (
            2,
            1,
            0,
        )

    def test_header_line_is_counted_and_makes_no_row(self) -> None:
        pipeline = make(ParserSpec(kind=ParseKind.DELIMITED))
        feed(pipeline, b"temp hum\n25.5 61\n")
        stats = pipeline.stats
        assert stats.lines == 2
        assert stats.header_lines == 1
        assert pipeline.store.row_count == 1
        assert pipeline.store.series == ("temp", "hum")
        assert pipeline.store.value_at("temp", 0) == 25.5

    def test_unparsed_lines_are_counted(self) -> None:
        pipeline = make()
        feed(pipeline, b"T=1\n\n   \nhello world\nT=2\n")
        stats = pipeline.stats
        assert stats.lines == 4  # the empty line is not counted at all
        assert stats.unparsed == 2  # the blank-with-spaces line and "hello world"
        assert pipeline.store.row_count == 2

    def test_missing_values_become_nan_and_late_series_fill_back(self) -> None:
        pipeline = make()
        feed(pipeline, b"T=1\nT=2 H=3\n")
        assert pipeline.store.series == ("T", "H")
        assert pipeline.store.value_at("T", 0) == 1.0
        assert pipeline.store.value_at("H", 0) is None  # NaN in the batch, None on read
        assert pipeline.store.value_at("H", 1) == 3.0

    def test_feed_returns_rows_added_including_gap_rows(self) -> None:
        pipeline = make()
        feed(pipeline, b"T=1\n")
        pipeline.note_drop()
        assert feed(pipeline, b"T=2\n") == 0  # the resync sacrifices the very next line
        assert feed(pipeline, b"T=3\n") == 2  # the gap row plus the parsed row


class TestUnknownEncoding:
    def test_constructor_rejects_unknown_codec(self) -> None:
        with pytest.raises(ParserSpecError):
            make(encoding="not-a-codec")

    def test_setter_rejects_unknown_codec_and_keeps_the_old_one(self) -> None:
        pipeline = make()
        with pytest.raises(ParserSpecError):
            pipeline.encoding = "nope"
        assert pipeline.encoding == "utf-8"


# ---- binary kind ------------------------------------------------------------------


def frame(number: int) -> bytes:
    return b"\xaa\x55" + struct.pack("<H", number)


BINARY = ParserSpec.binary(frame_header_hex="AA 55", frame_length=4, field_format="H")


class TestBinary:
    def test_frames_across_chunk_boundaries(self) -> None:
        pipeline = make(BINARY)
        feed(pipeline, frame(1)[:2])
        assert pipeline.store.row_count == 0
        feed(pipeline, frame(1)[2:] + frame(2)[:3])
        assert pipeline.store.row_count == 1
        feed(pipeline, frame(2)[3:])
        assert pipeline.store.value_at("f1", 0) == 1.0
        assert pipeline.stats.frames == 2  # frame 2 was released by its successor

    def test_flush_releases_the_held_back_frame(self) -> None:
        pipeline = make(BINARY)
        feed(pipeline, frame(1))
        assert pipeline.store.row_count == 0  # look-ahead: no successor header yet
        assert pipeline.flush() == 1
        assert pipeline.store.value_at("f1", 0) == 1.0

    def test_skipped_bytes_accumulate_across_resets(self) -> None:
        pipeline = make(BINARY)
        feed(pipeline, b"\x01\x02" + frame(1) + frame(2))
        assert pipeline.store.row_count == 2
        assert pipeline.stats.skipped_bytes == 2
        assert pipeline.stats.frames == 2
        pipeline.note_drop()  # decoder.reset() must not lose the running total
        feed(pipeline, b"\x03" + frame(3) + frame(4))
        assert pipeline.stats.skipped_bytes == 3
        assert pipeline.store.row_count == 5  # gap row plus two frames
        assert pipeline.store.value_at("f1", 2) is None  # the gap row

    def test_only_a_whole_held_frame_counts_as_pending_output(self) -> None:
        pipeline = make(BINARY)
        feed(pipeline, frame(1))
        assert pipeline.holds_pending_output is True  # held back for its look-ahead
        assert pipeline.flush() == 1
        feed(pipeline, frame(2)[:3])  # the next frame is still arriving
        assert pipeline.holds_pending_output is False  # a flush could release nothing

    def test_finish_releases_the_last_frame_and_counts_the_remainder(self) -> None:
        pipeline = make(BINARY)
        feed(pipeline, frame(1) + frame(2)[:1])
        assert pipeline.finish() == 1
        assert pipeline.stats.skipped_bytes == 1  # the torn byte

    def test_resetting_the_partial_state_forgets_the_buffered_bytes(self) -> None:
        # How the runtime contains a bug: nothing half-decoded survives it.
        pipeline = make(BINARY)
        feed(pipeline, frame(1))
        assert pipeline.holds_pending_output is True  # held back for its look-ahead
        pipeline.reset_partial_state()
        assert pipeline.holds_pending_output is False
        feed(pipeline, frame(2) + frame(3))
        assert pipeline.store.row_count == 2  # frames 2 and 3; frame 1 never reappears
        assert pipeline.store.value_at("f1", 0) == 2.0 and pipeline.store.value_at("f1", 1) == 3.0


# ---- retention and rebuild --------------------------------------------------------


class TestRetentionAndRebuild:
    def test_retention_stays_bounded_oldest_first(self) -> None:
        pipeline = make(retained_bytes=64)
        for number in range(30):
            feed(pipeline, f"T={number}\n".encode(), ts=number)
        rows_before = pipeline.store.row_count
        assert pipeline.retained_bytes <= 64
        assert pipeline.retained_bytes > 0
        count = pipeline.rebuild(KV)  # only the newest chunks survive
        assert rows_before == 30
        assert 0 < count < rows_before
        assert pipeline.store.value_at("T", count - 1) == 29.0  # the newest line is kept

    def test_rebuild_text_to_text_numbers_rows_from_zero(self) -> None:
        pipeline = make()
        feed(pipeline, b"T=1\njunk\nT=2\n")
        count = pipeline.rebuild(ParserSpec(kind=ParseKind.REGEX, pattern=r"T=(?P<T>\d+)"))
        assert count == 2
        assert pipeline.store.value_at("T", 0) == 1.0
        assert pipeline.store.value_at("T", 1) == 2.0
        assert pipeline.stats.unparsed == 1  # "junk" matches no pattern either: fresh stats

    def test_rebuild_text_to_binary(self) -> None:
        pipeline = make()
        feed(pipeline, b"T=1\nT=2\n")
        spec = ParserSpec.binary(frame_length=4, field_format="2sH", byte_order="<")
        count = pipeline.rebuild(spec)
        assert count == 2
        assert pipeline.store.series == ("f1",)
        expected = [struct.unpack("<H", tail)[0] for tail in (b"1\n", b"2\n")]
        assert [pipeline.store.value_at("f1", i) for i in range(2)] == expected

    def test_rebuild_binary_to_text(self) -> None:
        payload = b"ab\n"
        pipeline = make(
            ParserSpec.binary(frame_header_hex="AA 55", frame_length=2 + 3 + 1, field_format="3sB")
        )
        feed(pipeline, b"\xaa\x55" + payload + b"\x01" + b"\xaa\x55" + payload + b"\x01")
        assert pipeline.store.row_count == 2
        count = pipeline.rebuild(KV)
        assert count == 0  # frame bytes carry no key=value pairs
        assert pipeline.stats.frames == 0  # fresh counters
        assert pipeline.stats.lines == 2  # two terminated lines were handed to the parser

    def test_rebuild_with_bad_spec_leaves_everything_untouched(self) -> None:
        pipeline = make()
        feed(pipeline, b"T=1\nT=2\n")
        before_rows, before_stats, before_series = (
            pipeline.store.row_count,
            pipeline.stats,
            pipeline.store.series,
        )
        with pytest.raises(ParserSpecError):
            pipeline.rebuild(ParserSpec(kind=ParseKind.REGEX, pattern="("))
        assert pipeline.store.row_count == before_rows
        assert pipeline.stats == before_stats
        assert pipeline.store.series == before_series
        assert pipeline.spec == KV

    def test_rebuild_drops_the_torn_head_of_an_incomplete_stream(self) -> None:
        pipeline = make()
        feed(pipeline, b"0123456789")  # mid-line: a session subscribed mid-stream
        pipeline.mark_stream_incomplete()
        feed(pipeline, b"abcdef\nT=1\n")
        assert pipeline.store.row_count == 1  # the torn line was skipped on the fly
        count = pipeline.rebuild(ParserSpec(kind=ParseKind.REGEX, pattern=r"T=(?P<T>\d+)"))
        # Without the trim, the torn head "0123456789abcdef" would match the regex.
        assert count == 1
        assert pipeline.store.value_at("T", 0) == 1.0

    def test_a_stream_without_one_terminator_yields_nothing_at_a_rebuild(self) -> None:
        # Everything retained is the tail of a line. Kept at the rebuild, it
        # would wait for a terminator and then be parsed as the head of the
        # first whole line behind it.
        pipeline = make(ParserSpec(kind=ParseKind.DELIMITED, header=False))
        feed(pipeline, b"12 34")
        pipeline.mark_stream_incomplete()
        assert pipeline.rebuild(ParserSpec(kind=ParseKind.DELIMITED, header=False)) == 0
        feed(pipeline, b"\n56 78\n")
        assert pipeline.store.row_count == 1
        assert pipeline.store.value_at("ch1", 0) == 56.0

    def test_a_new_source_is_read_with_a_parser_that_has_seen_nothing(self) -> None:
        pipeline = make(ParserSpec(kind=ParseKind.DELIMITED))
        feed(pipeline, b"a,b\n1,2\n")
        pipeline.start_over()
        feed(pipeline, b"x,y\n3,4\n")  # its header is not the previous source's
        assert pipeline.store.series == ("x", "y")
        assert pipeline.store.value_at("x", 0) == 3.0 and pipeline.store.value_at("y", 0) == 4.0
        assert pipeline.stats.header_lines == 1 and pipeline.stats.unparsed == 0

    def test_clear_keeps_the_header_names_of_the_stream_that_goes_on(self) -> None:
        pipeline = make(ParserSpec(kind=ParseKind.DELIMITED))
        feed(pipeline, b"a,b\n1,2\n")
        pipeline.clear()
        feed(pipeline, b"3,4\n")  # the same stream: no second header is coming
        assert pipeline.store.series == ("a", "b")
        assert pipeline.store.value_at("b", 0) == 4.0

    def test_clear_forgets_the_retention(self) -> None:
        pipeline = make()
        feed(pipeline, b"T=1\nT=2\n")
        pipeline.clear()
        assert pipeline.store.row_count == 0
        assert pipeline.retained_bytes == 0
        assert pipeline.stats.lines == 0
        assert pipeline.rebuild(ParserSpec(kind=ParseKind.REGEX, pattern=r"T=(?P<T>\d+)")) == 0


# ---- note_drop --------------------------------------------------------------------


class TestNoteDrop:
    def test_gap_row_and_resync_to_the_next_line(self) -> None:
        pipeline = make()
        feed(pipeline, b"T=1\nT=2")
        pipeline.note_drop()  # the partial "T=2" is discarded
        feed(pipeline, b"garbage\nT=3\n")  # up to the first terminator is skipped
        assert pipeline.store.row_count == 3  # T=1, the gap row, T=3
        assert pipeline.store.value_at("T", 0) == 1.0
        assert pipeline.store.value_at("T", 1) is None  # the gap row
        assert pipeline.store.value_at("T", 2) == 3.0

    def test_gap_row_is_inserted_only_once(self) -> None:
        pipeline = make()
        feed(pipeline, b"T=1\n")
        pipeline.note_drop()
        pipeline.note_drop()
        feed(pipeline, b"gone\nT=2\n")
        assert pipeline.store.row_count == 3

    def test_no_gap_row_while_the_store_is_empty(self) -> None:
        pipeline = make()
        pipeline.note_drop()
        feed(pipeline, b"gone\nT=1\n")
        assert pipeline.store.row_count == 1
        assert pipeline.store.value_at("T", 0) == 1.0

    def test_binary_drop_resets_the_decoder(self) -> None:
        pipeline = make(BINARY)
        feed(pipeline, frame(1))
        assert pipeline.flush() == 1
        feed(pipeline, frame(2)[:3])  # half a frame buffered
        pipeline.note_drop()
        assert pipeline.holds_pending_output is False
        feed(pipeline, frame(3) + frame(4)[:2])
        assert pipeline.store.row_count == 3  # the gap row, then frame 3
        assert pipeline.store.value_at("f1", 2) == 3.0
        assert pipeline.store.value_at("f1", 1) is None


# ---- a stream that begins mid-line ---------------------------------------------------


class TestMidStreamStart:
    def test_what_precedes_the_first_terminator_is_skipped_live_for_columns(self) -> None:
        # A session read from now on, in chunks: "25.3," began before the plot
        # read it. The tail alone would put 61.2 into column 1.
        pipeline = make(ParserSpec(kind=ParseKind.DELIMITED))
        pipeline.mark_stream_incomplete()
        feed(pipeline, b"61.2\n25.3,61.2\n")
        assert pipeline.store.row_count == 1
        assert pipeline.store.value_at("ch1", 0) == 25.3
        assert pipeline.store.value_at("ch2", 0) == 61.2
        assert pipeline.stats.skipped_bytes == 4  # "61.2", not its terminator


# ---- holes and rebuild ----------------------------------------------------------------


class TestHolesSurviveARebuild:
    def test_a_drop_breaks_the_curve_again_after_a_rebuild(self) -> None:
        pipeline = make()
        feed(pipeline, b"T=1\nT=2")
        pipeline.note_drop()
        feed(pipeline, b"x\nT=3\n")
        assert [pipeline.store.value_at("T", i) for i in range(3)] == [1.0, None, 3.0]
        # Without its marker the rebuild would stitch "T=2" and "x" into the value T=2.
        assert pipeline.rebuild(KV) == 3
        assert [pipeline.store.value_at("T", i) for i in range(3)] == [1.0, None, 3.0]

    def test_a_hole_behind_a_torn_head_still_breaks_the_curve_at_a_rebuild(self) -> None:
        pipeline = make()
        feed(pipeline, b"orn head")
        pipeline.mark_stream_incomplete()
        feed(pipeline, b"\nT=1\nT=2")
        pipeline.note_drop()
        feed(pipeline, b"\nT=3\n")
        assert [pipeline.store.value_at("T", i) for i in range(3)] == [1.0, None, 3.0]
        assert pipeline.rebuild(KV) == 3
        assert [pipeline.store.value_at("T", i) for i in range(3)] == [1.0, None, 3.0]

    def test_retention_evicts_markers_together_with_their_chunks(self) -> None:
        pipeline = make(retained_bytes=32)
        feed(pipeline, b"T=1\n")
        pipeline.note_drop()
        for number in range(2, 40):
            feed(pipeline, f"T={number}\n".encode())
        assert pipeline.retained_bytes <= 32
        count = pipeline.rebuild(KV)
        assert count == pipeline.store.row_count > 0  # the newest lines, no stitched one
        assert pipeline.store.value_at("T", count - 1) == 39.0


# ---- a stream that ends -----------------------------------------------------------------


class TestFinish:
    """A file is parsed to its last byte, at a rebuild as well."""

    def test_the_last_line_without_a_terminator_is_kept(self) -> None:
        pipeline = make()
        feed(pipeline, b"T=1\nT=2")  # a file whose last line has no newline
        assert pipeline.store.row_count == 1
        assert pipeline.finish() == 1
        assert pipeline.store.value_at("T", 1) == 2.0

    def test_a_rebuild_of_a_finished_stream_ends_the_same_way(self) -> None:
        pipeline = make()
        feed(pipeline, b"T=1\nT=2")
        pipeline.finish()
        spec = ParserSpec(kind=ParseKind.REGEX, pattern=r"T=(?P<T>\d+)")
        assert pipeline.rebuild(spec) == 2

    def test_a_rebuild_of_a_running_stream_still_waits_for_the_terminator(self) -> None:
        pipeline = make()
        feed(pipeline, b"T=1\nT=2")  # a session goes on: no finish
        assert pipeline.rebuild(KV) == 1

    def test_bytes_fed_after_a_finish_belong_to_a_stream_that_goes_on(self) -> None:
        pipeline = make()
        feed(pipeline, b"T=1\n")
        pipeline.finish()
        feed(pipeline, b"T=2")
        assert pipeline.rebuild(KV) == 1

    def test_the_frame_held_back_while_unsynced_is_released(self) -> None:
        # With a header, the first frame of a stream waits for its successor's
        # header (the look-ahead); the end of the stream answers that question.
        pipeline = make(BINARY)
        feed(pipeline, frame(1))
        assert pipeline.store.row_count == 0
        assert pipeline.finish() == 1
        assert pipeline.rebuild(BINARY) == 1


# ---- constants ----------------------------------------------------------------------


def test_retained_bytes_default_is_two_mebibytes() -> None:
    assert RETAINED_BYTES == 2 << 20
    assert StreamPipeline(KV).retained_bytes == 0


def test_nan_is_a_real_float_gap() -> None:
    pipeline = make()
    feed(pipeline, b"T=1\nT=2 H=3\n")
    _, _timestamps, columns = pipeline.store.read(0, 2)
    column = dict(columns)["H"]
    assert math.isnan(column[0])  # the batch carries NaN, the reader maps it to None
    assert column[1] == 3.0
