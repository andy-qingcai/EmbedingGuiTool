"""StreamPipeline tests: sequencing, framing switch drain, encoding, notices."""

from __future__ import annotations

import pytest

from egt.tools.serial.application.pipeline import StreamPipeline
from egt.tools.serial.domain.errors import ConfigError
from egt.tools.serial.domain.framing import DEFAULT_MAX_LINE_BYTES
from egt.tools.serial.domain.stream import DataChunk, Direction, FramingMode, RecordKind

SID = "sess01"


def rx(data: bytes, ts: int) -> DataChunk:
    return DataChunk(SID, Direction.RX, ts, data)


def tx(data: bytes, ts: int) -> DataChunk:
    return DataChunk(SID, Direction.TX, ts, data)


def make(framing: FramingMode = FramingMode.LINE, encoding: str = "utf-8") -> StreamPipeline:
    return StreamPipeline(SID, framing, encoding)


class TestSequencing:
    def test_lines_get_strictly_increasing_seq_from_one(self) -> None:
        pipeline = make()
        records = pipeline.feed(rx(b"a\nb\nc\n", 100))
        assert [r.seq for r in records] == [1, 2, 3]
        assert [r.text for r in records] == ["a\n", "b\n", "c\n"]

    def test_seq_is_strict_across_directions_and_notices(self) -> None:
        pipeline = make(FramingMode.CHUNK)
        first = pipeline.feed(rx(b"1", 1))
        second = pipeline.feed(tx(b"2", 2))
        notice = pipeline.make_notice("提示", 3)
        assert [r.seq for r in (*first, *second, notice)] == [1, 2, 3]

    def test_record_metadata_is_filled(self) -> None:
        pipeline = make(FramingMode.CHUNK)
        (record,) = pipeline.feed(rx(b"x", 99))
        assert record.session_id == SID
        assert record.direction is Direction.RX
        assert record.kind is RecordKind.DATA
        assert record.timestamp_ns == 99
        assert record.data == b"x"

    def test_tx_chunk_becomes_one_verbatim_data_record(self) -> None:
        pipeline = make()
        (record,) = pipeline.feed(tx(b"AT\r\n", 5))
        assert record.direction is Direction.TX
        assert record.kind is RecordKind.DATA
        assert record.data == b"AT\r\n"  # TX is never reframed
        assert record.text == "AT\r\n"

    def test_empty_chunks_produce_no_records_and_consume_no_seq(self) -> None:
        pipeline = make()
        assert pipeline.feed(rx(b"", 1)) == []
        assert pipeline.feed(tx(b"", 1)) == []
        (record,) = pipeline.feed(rx(b"z\n", 2))
        assert record.seq == 1


class TestLineMode:
    def test_multi_chunk_line_takes_first_byte_timestamp(self) -> None:
        pipeline = make()
        assert pipeline.feed(rx(b"par", 10)) == []
        records = pipeline.feed(rx(b"tial\n", 20))
        assert [r.text for r in records] == ["partial\n"]
        assert records[0].timestamp_ns == 10

    def test_flush_drains_residual_as_data(self) -> None:
        pipeline = make()
        pipeline.feed(rx(b"tail-end", 3))
        assert pipeline.pending_bytes == len(b"tail-end")
        records = pipeline.flush()
        assert [r.kind for r in records] == [RecordKind.DATA]
        assert records[0].text == "tail-end"
        assert records[0].timestamp_ns == 3
        assert pipeline.pending_bytes == 0

    def test_flush_when_nothing_pending_is_empty(self) -> None:
        assert make().flush() == []


class TestFramingSwitch:
    def test_switch_drains_old_framer_residual_first(self) -> None:
        pipeline = make(FramingMode.LINE)
        pipeline.feed(rx(b"resid", 5))
        drained = pipeline.set_framing(FramingMode.CHUNK)
        assert [r.kind for r in drained] == [RecordKind.DATA]
        assert drained[0].text == "resid"
        assert pipeline.framing is FramingMode.CHUNK
        assert pipeline.pending_bytes == 0

    def test_records_after_switch_follow_the_new_mode(self) -> None:
        pipeline = make(FramingMode.LINE)
        pipeline.set_framing(FramingMode.CHUNK)
        records = pipeline.feed(rx(b"with\nnewline", 1))
        assert [r.kind for r in records] == [RecordKind.DATA]
        assert records[0].data == b"with\nnewline"  # no line splitting in chunk mode

    def test_switch_to_same_mode_keeps_residual_and_returns_nothing(self) -> None:
        pipeline = make(FramingMode.LINE)
        pipeline.feed(rx(b"keep", 1))
        assert pipeline.set_framing(FramingMode.LINE) == []
        assert pipeline.pending_bytes == 4
        assert [r.text for r in pipeline.flush()] == ["keep"]


class TestEncoding:
    def test_decodes_with_session_encoding(self) -> None:
        pipeline = make(encoding="gbk")
        (record,) = pipeline.feed(rx("温度".encode("gbk") + b"\n", 1))
        assert record.text == "温度\n"

    def test_switch_encoding_applies_to_subsequent_records(self) -> None:
        pipeline = make(encoding="utf-8")
        pipeline.set_encoding("gbk")
        assert pipeline.encoding == "gbk"
        (record,) = pipeline.feed(rx("温度".encode("gbk") + b"\n", 1))
        assert record.text == "温度\n"

    def test_user_spelling_is_kept_lowercase(self) -> None:
        pipeline = make(encoding="UTF-8")
        assert pipeline.encoding == "utf-8"
        pipeline.set_encoding("GBK")
        assert pipeline.encoding == "gbk"

    def test_unknown_encoding_raises_and_keeps_old_value(self) -> None:
        pipeline = make(encoding="utf-8")
        with pytest.raises(ConfigError, match="no-such"):
            pipeline.set_encoding("no-such-codec")
        assert pipeline.encoding == "utf-8"

    def test_constructor_rejects_unknown_encoding(self) -> None:
        with pytest.raises(ConfigError):
            StreamPipeline(SID, FramingMode.LINE, "not-a-codec")

    def test_undecodable_bytes_become_replacement_characters(self) -> None:
        pipeline = make(encoding="utf-8")
        (record,) = pipeline.feed(rx(b"\xff\n", 1))
        assert record.text == "\ufffd\n"


class TestNotices:
    def test_notice_shape(self) -> None:
        pipeline = make()
        notice = pipeline.make_notice("已连接 COM1（115200 8N1）", 777)
        assert notice.kind is RecordKind.NOTICE
        assert notice.direction is Direction.SYS
        assert notice.data == b""
        assert notice.text == "已连接 COM1（115200 8N1）"
        assert notice.timestamp_ns == 777
        assert notice.session_id == SID

    def test_notices_consume_sequence_numbers(self) -> None:
        pipeline = make()
        pipeline.make_notice("一", 1)
        (record,) = pipeline.feed(rx(b"x\n", 2))
        assert record.seq == 2


class TestTruncationFlag:
    def test_forced_split_reaches_the_record_and_normal_records_stay_clean(self) -> None:
        pipeline = make(FramingMode.LINE)
        records = pipeline.feed(rx(b"x" * (DEFAULT_MAX_LINE_BYTES * 2 + 3), 1))
        assert [r.kind for r in records] == [RecordKind.DATA, RecordKind.DATA]
        assert all(r.truncated for r in records)  # the display must be able to say so
        assert pipeline.pending_bytes == 3
        tail = pipeline.flush()
        assert [r.data for r in tail] == [b"x" * 3]
        assert not any(r.truncated for r in tail)  # an idle flush is not a forced split
