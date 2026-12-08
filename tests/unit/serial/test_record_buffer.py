"""Bounded display-buffer tests: trimming, counters, immutability (no Qt)."""

from __future__ import annotations

import pytest

from egt.tools.serial.domain.stream import Direction, RecordKind, StreamRecord
from egt.tools.serial.presentation.record_buffer import ReceiveBuffer


def make_record(data: bytes = b"x", *, seq: int = 1) -> StreamRecord:
    return StreamRecord(
        seq=seq,
        session_id="s1",
        direction=Direction.RX,
        timestamp_ns=1,
        kind=RecordKind.DATA,
        data=data,
        text=data.decode("utf-8", errors="replace"),
    )


class TestReceiveBuffer:
    def test_append_under_limits_keeps_everything(self) -> None:
        buffer = ReceiveBuffer(max_records=10, max_bytes=1024)
        removed = buffer.append([make_record(b"ab", seq=1), make_record(b"cd", seq=2)])
        assert removed == 0
        assert len(buffer) == 2
        assert buffer.byte_size == 4
        assert [r.seq for r in buffer.records] == [1, 2]
        assert buffer.dropped == 0
        assert buffer.total_appended == 2

    def test_trims_oldest_when_record_count_exceeded(self) -> None:
        buffer = ReceiveBuffer(max_records=3)
        records = [make_record(b"a", seq=n) for n in range(1, 6)]
        removed = buffer.append(records)
        assert removed == 2
        assert [r.seq for r in buffer.records] == [3, 4, 5]
        assert buffer.dropped == 2
        assert buffer.total_appended == 5

    def test_trims_oldest_when_byte_budget_exceeded(self) -> None:
        buffer = ReceiveBuffer(max_records=100, max_bytes=2500)
        big = [make_record(b"a" * 1000, seq=n) for n in range(1, 5)]
        removed = buffer.append(big)
        assert removed == 2  # 4 x 1000 > 2500: keep the two newest
        assert buffer.byte_size == 2000
        assert [r.seq for r in buffer.records] == [3, 4]
        assert buffer.dropped == 2

    def test_trimmed_count_is_returned_per_call(self) -> None:
        buffer = ReceiveBuffer(max_records=2)
        assert buffer.append([make_record(seq=1), make_record(seq=2)]) == 0
        assert buffer.append([make_record(seq=3)]) == 1
        assert buffer.append([make_record(seq=4)]) == 1

    def test_single_oversized_record_is_dropped_by_itself(self) -> None:
        # A record bigger than the whole budget must not wedge the buffer.
        buffer = ReceiveBuffer(max_bytes=10)
        assert buffer.append([make_record(b"z" * 100, seq=1)]) == 1
        assert len(buffer) == 0
        assert buffer.byte_size == 0
        assert buffer.dropped == 1

    def test_clear_drops_records_but_keeps_cumulative_counters(self) -> None:
        buffer = ReceiveBuffer(max_records=1)
        buffer.append([make_record(seq=1), make_record(seq=2)])
        dropped_before = buffer.dropped
        assert dropped_before == 1
        buffer.clear()
        assert len(buffer) == 0
        assert buffer.byte_size == 0
        assert buffer.dropped == dropped_before
        assert buffer.total_appended == 2

    def test_records_view_is_an_immutable_snapshot(self) -> None:
        buffer = ReceiveBuffer()
        buffer.append([make_record(seq=1)])
        view = buffer.records
        assert isinstance(view, tuple)
        buffer.append([make_record(seq=2)])
        assert len(view) == 1  # the earlier snapshot is unaffected

    @pytest.mark.parametrize("kwargs", [{"max_records": 0}, {"max_bytes": 0}])
    def test_limits_must_be_positive(self, kwargs: dict[str, int]) -> None:
        with pytest.raises(ValueError):
            ReceiveBuffer(**kwargs)
