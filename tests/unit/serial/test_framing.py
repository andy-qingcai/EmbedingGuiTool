"""Framer tests: line splitting, chunk framing, bounded handling, binary fidelity."""

from __future__ import annotations

import random

import pytest

from egt.tools.serial.domain.framing import (
    DEFAULT_MAX_LINE_BYTES,
    ChunkFramer,
    LineFramer,
    create_framer,
)
from egt.tools.serial.domain.stream import FramingMode, RecordKind


def kinds(records):
    return [r.kind for r in records]


def datas(records):
    return [r.data for r in records]


class TestChunkFramer:
    def test_one_chunk_is_one_data_record(self) -> None:
        framer = ChunkFramer()
        records = framer.feed(b"any\r\nbytes", 42)
        assert datas(records) == [b"any\r\nbytes"]
        assert kinds(records) == [RecordKind.DATA]
        assert records[0].timestamp_ns == 42

    def test_empty_chunk_produces_nothing(self) -> None:
        assert ChunkFramer().feed(b"", 1) == []

    def test_flush_and_pending_are_trivial(self) -> None:
        framer = ChunkFramer()
        framer.feed(b"x", 1)
        assert framer.flush() == []
        assert framer.pending_bytes == 0

    def test_reset_is_a_no_op(self) -> None:
        framer = ChunkFramer()
        framer.feed(b"x", 1)
        framer.reset()
        assert framer.pending_bytes == 0


class TestLineFramerSeparators:
    def test_lf_separator(self) -> None:
        framer = LineFramer()
        records = framer.feed(b"hello\nworld\n", 100)
        assert kinds(records) == [RecordKind.LINE, RecordKind.LINE]
        assert datas(records) == [b"hello\n", b"world\n"]  # a record is its wire bytes

    def test_crlf_separator(self) -> None:
        framer = LineFramer()
        records = framer.feed(b"a\r\nb\r\n", 1)
        assert datas(records) == [b"a\r\n", b"b\r\n"]

    def test_cr_separator(self) -> None:
        framer = LineFramer()
        records = framer.feed(b"a\rb\rc\r", 1)
        # The trailing \r is held back (it may still grow into \r\n).
        assert datas(records) == [b"a\r", b"b\r"]
        assert framer.pending_bytes == 2
        assert datas(framer.flush()) == [b"c\r"]

    def test_crlf_wins_over_cr_at_same_position(self) -> None:
        framer = LineFramer()
        records = framer.feed(b"a\r\n", 1)
        assert datas(records) == [b"a\r\n"]  # one \r\n, not \r plus a held \n
        assert framer.pending_bytes == 0

    def test_crlf_split_across_two_chunks_is_held_then_completed(self) -> None:
        framer = LineFramer()
        assert framer.feed(b"ab\r", 10) == []  # \r may still grow into \r\n
        assert framer.pending_bytes == 3
        records = framer.feed(b"\ncd\n", 20)
        assert datas(records) == [b"ab\r\n", b"cd\n"]


class TestLineFramerBuffering:
    def test_partial_line_spans_chunks_and_keeps_first_byte_time(self) -> None:
        framer = LineFramer()
        assert framer.feed(b"hel", 100) == []
        records = framer.feed(b"lo\n", 200)
        assert datas(records) == [b"hello\n"]
        assert records[0].timestamp_ns == 100  # time of the FIRST byte, not the last chunk

    def test_flush_emits_residual_as_data_record(self) -> None:
        framer = LineFramer()
        framer.feed(b"residual", 7)
        records = framer.flush()
        assert kinds(records) == [RecordKind.DATA]
        assert datas(records) == [b"residual"]
        assert records[0].timestamp_ns == 7
        assert framer.pending_bytes == 0
        assert framer.flush() == []  # idempotent once drained

    def test_flush_treats_trailing_lone_cr_as_terminator(self) -> None:
        framer = LineFramer()
        framer.feed(b"abc\r", 1)
        records = framer.flush()
        assert kinds(records) == [RecordKind.LINE]
        assert datas(records) == [b"abc\r"]

    def test_empty_chunks_are_ignored(self) -> None:
        framer = LineFramer()
        assert framer.feed(b"", 5) == []
        assert framer.pending_bytes == 0

    def test_reset_discards_buffer(self) -> None:
        framer = LineFramer()
        framer.feed(b"half", 1)
        framer.reset()
        assert framer.pending_bytes == 0
        assert framer.flush() == []

    def test_binary_bytes_pass_through_untouched(self) -> None:
        framer = LineFramer()
        payload = bytes(range(256)).replace(b"\n", b"").replace(b"\r", b"") + b"\n"
        records = framer.feed(payload, 1)
        assert records[0].data == payload  # byte-faithful, terminator included


class TestLineFramerBounded:
    def test_overlong_line_is_force_split_without_loss(self) -> None:
        framer = LineFramer(max_line_bytes=8)
        records = framer.feed(b"x" * 20, 1)  # no separator anywhere
        assert [r.kind for r in records] == [RecordKind.DATA, RecordKind.DATA]
        assert datas(records) == [b"x" * 8, b"x" * 8]
        assert all(r.truncated for r in records)
        assert framer.pending_bytes == 4  # remainder is still buffered, nothing lost
        tail = framer.flush()
        assert datas(tail) == [b"x" * 4]

    def test_complete_lines_take_priority_over_force_split(self) -> None:
        framer = LineFramer(max_line_bytes=8)
        records = framer.feed(b"ab\n" + b"c" * 10, 1)
        assert kinds(records)[0] is RecordKind.LINE
        assert datas(records)[0] == b"ab\n"
        # The rest was force-split because it exceeds the cap without a separator.
        assert [r.kind for r in records[1:]] == [RecordKind.DATA]
        assert framer.pending_bytes == 2

    def test_terminated_lines_are_not_capped_but_framing_resumes(self) -> None:
        framer = LineFramer(max_line_bytes=8)
        records = framer.feed(b"A" * 10 + b"\nB\n", 1)
        # A *terminated* line is delivered whole (the cap bounds unterminated tails);
        # framing resumes normally afterwards.
        assert kinds(records) == [RecordKind.LINE, RecordKind.LINE]
        assert datas(records) == [b"A" * 10 + b"\n", b"B\n"]
        assert framer.pending_bytes == 0

    def test_feed_never_grows_the_buffer_past_the_cap_plus_remainder(self) -> None:
        framer = LineFramer(max_line_bytes=16)
        framer.feed(b"\xfe" * 5000, 1)
        assert framer.pending_bytes <= 16


class TestLineFramerValidation:
    def test_empty_separators_rejected(self) -> None:
        with pytest.raises(ValueError, match="separator"):
            LineFramer(separators=())

    def test_empty_separator_bytes_rejected(self) -> None:
        with pytest.raises(ValueError, match="separator"):
            LineFramer(separators=(b"\n", b""))

    def test_non_positive_max_line_bytes_rejected(self) -> None:
        with pytest.raises(ValueError, match="max_line_bytes"):
            LineFramer(max_line_bytes=0)

    def test_custom_separators(self) -> None:
        framer = LineFramer(separators=(b";",))
        records = framer.feed(b"a;b;", 1)
        assert datas(records) == [b"a;", b"b;"]


class TestDefaultsAndFactory:
    def test_default_max_line_bytes(self) -> None:
        assert DEFAULT_MAX_LINE_BYTES == 4096
        assert LineFramer()._max_line_bytes == DEFAULT_MAX_LINE_BYTES

    def test_factory_creates_the_matching_framer(self) -> None:
        assert isinstance(create_framer(FramingMode.CHUNK), ChunkFramer)
        assert isinstance(create_framer(FramingMode.LINE), LineFramer)

    def test_factory_rejects_raw_garbage(self) -> None:
        with pytest.raises(ValueError):
            create_framer("no-such-mode")  # type: ignore[arg-value]
        with pytest.raises(ValueError):
            create_framer(FramingMode("nope"))  # type: ignore[arg-value]


class TestLineFramerConservation:
    """The concatenated record data is the stream itself: nothing lost, nothing invented."""

    def test_records_concatenate_back_to_the_stream(self) -> None:
        rng = random.Random(20261208)
        alphabet = [b"\n", b"\r\n", b"\r", b"a", b"\x00", b"\xff", b"ab"]
        for _ in range(60):
            stream = b"".join(rng.choice(alphabet) for _ in range(rng.randint(0, 160)))
            framer = LineFramer(max_line_bytes=rng.choice([1, 4, 16, 64]))
            pieces: list[bytes] = []
            pos = 0
            while pos < len(stream):
                step = rng.randint(1, 7)  # terminators are split across chunks at will
                pieces += [r.data for r in framer.feed(stream[pos : pos + step], pos)]
                pos += step
            pieces += [r.data for r in framer.flush()]
            assert b"".join(pieces) == stream
            assert framer.pending_bytes == 0
