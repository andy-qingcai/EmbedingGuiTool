"""EnvelopeBuffer tests: bucket compression, NaN gaps, ring trimming, windows."""

from __future__ import annotations

import math
from array import array

import pytest

from egt.tools.ppk2.application.dtos import SampleBatch
from egt.tools.ppk2.presentation.envelope import EnvelopeBuffer


def batch(start_index: int, currents, missed: int = 0) -> SampleBatch:
    return SampleBatch(
        start_index=start_index,
        current_ua=array("f", [float(v) for v in currents]),
        logic=bytes(len(currents)),
        missed=missed,
        timestamp_ns=1_700_000_000_123_000_000,
    )


class TestCompression:
    def test_empty_buffer_answers_queries_gracefully(self) -> None:
        buffer = EnvelopeBuffer()
        assert buffer.buckets == ()
        assert buffer.latest_index == -1
        assert buffer.first_index is None
        assert buffer.dropped == 0
        assert len(buffer) == 0
        assert buffer.window(0, 100) == []
        assert buffer.bucket_at(0) is None

    def test_samples_are_folded_into_min_max_buckets(self) -> None:
        buffer = EnvelopeBuffer(bucket_samples=4)
        buffer.append(batch(0, [3, -1, 2, 0, 7, 5, 4, 6]))
        buckets = buffer.buckets
        assert len(buckets) == 2
        assert buckets[0].start_index == 0
        assert buckets[0].min_ua == -1
        assert buckets[0].max_ua == 3
        assert buckets[1].start_index == 4
        assert buckets[1].min_ua == 4
        assert buckets[1].max_ua == 7
        assert buffer.latest_index == 7

    def test_single_sample_spike_survives_inside_a_calm_bucket(self) -> None:
        buffer = EnvelopeBuffer(bucket_samples=50)
        currents = [10.0] * 50
        currents[17] = 8_000_000.0  # an 8 A spike for 10 us
        buffer.append(batch(0, currents))
        bucket = buffer.buckets[0]
        assert bucket.max_ua == 8_000_000.0
        assert bucket.min_ua == 10.0

    def test_partial_bucket_spans_batches(self) -> None:
        buffer = EnvelopeBuffer(bucket_samples=4)
        buffer.append(batch(0, [1.0, 2.0]))  # bucket [0..3) half full
        buffer.append(batch(2, [-5.0, 9.0]))  # completes it
        buckets = buffer.buckets
        assert len(buckets) == 1
        assert buckets[0].min_ua == -5.0
        assert buckets[0].max_ua == 9.0
        assert len(buffer) == 1

    def test_empty_batch_is_a_no_op(self) -> None:
        buffer = EnvelopeBuffer()
        buffer.append(batch(0, []))
        assert buffer.buckets == ()
        assert buffer.latest_index == -1


class TestGaps:
    def test_nan_samples_are_ignored(self) -> None:
        buffer = EnvelopeBuffer(bucket_samples=4)
        buffer.append(batch(0, [math.nan, 2.0, math.nan, 8.0]))
        bucket = buffer.buckets[0]
        assert bucket.min_ua == 2.0
        assert bucket.max_ua == 8.0
        assert not bucket.is_gap

    def test_all_nan_bucket_becomes_a_gap(self) -> None:
        buffer = EnvelopeBuffer(bucket_samples=4)
        buffer.append(batch(0, [math.nan] * 4))
        buffer.append(batch(4, [1.0, 2.0, 3.0, 4.0]))
        first, second = buffer.buckets
        assert first.is_gap
        assert first.min_ua is None and first.max_ua is None
        assert not second.is_gap

    def test_partial_all_nan_bucket_reads_as_gap_until_data_arrives(self) -> None:
        buffer = EnvelopeBuffer(bucket_samples=4)
        buffer.append(batch(0, [math.nan, math.nan]))  # incomplete run
        bucket = buffer.buckets[0]
        assert bucket.is_gap  # nothing seen so far
        buffer.append(batch(2, [5.0, 1.0]))
        assert buffer.buckets[0].min_ua == 1.0  # data arrived for the same run

    def test_forward_gap_synthesises_gap_buckets(self) -> None:
        buffer = EnvelopeBuffer(bucket_samples=4)
        buffer.append(batch(0, [1.0, 1.0, 1.0, 1.0]))
        buffer.append(batch(12, [2.0, 2.0, 2.0, 2.0]))  # indices 4..11 vanished
        starts = [b.start_index for b in buffer.buckets]
        assert starts == [0, 4, 8, 12]
        assert buffer.buckets[1].is_gap
        assert buffer.buckets[2].is_gap
        assert buffer.buckets[3].min_ua == 2.0

    def test_jump_past_an_incomplete_bucket_leaves_a_partial_tail(self) -> None:
        buffer = EnvelopeBuffer(bucket_samples=4)
        buffer.append(batch(0, [1.0, 1.0, 1.0]))  # bucket [0..3) open at count 3
        buffer.append(batch(6, [2.0, 2.0]))  # jump: seals [0..3); samples land in [4..7)
        buckets = buffer.buckets
        assert [b.start_index for b in buckets] == [0, 4]
        assert buckets[0].min_ua == 1.0
        assert buckets[0].max_ua == 1.0
        assert buckets[1].min_ua == 2.0
        assert buckets[1].max_ua == 2.0
        assert buffer.latest_index == 7


class TestOrdering:
    def test_backward_index_raises(self) -> None:
        buffer = EnvelopeBuffer(bucket_samples=4)
        buffer.append(batch(0, [1.0, 2.0, 3.0, 4.0]))
        with pytest.raises(ValueError, match="non-monotonic"):
            buffer.append(batch(2, [5.0, 6.0]))

    def test_contiguous_appends_keep_the_ring_contiguous(self) -> None:
        buffer = EnvelopeBuffer(bucket_samples=4)
        buffer.append(batch(0, [1.0] * 4))
        buffer.append(batch(4, [2.0] * 4))
        assert [b.start_index for b in buffer.buckets] == [0, 4]


class TestRing:
    def test_oldest_buckets_are_evicted_and_counted(self) -> None:
        buffer = EnvelopeBuffer(bucket_samples=2, max_buckets=3)
        buffer.append(batch(0, [float(v) for v in range(10)]))  # 5 buckets
        buckets = buffer.buckets
        assert len(buckets) == 3
        assert [b.start_index for b in buckets] == [4, 6, 8]
        assert buffer.dropped == 2
        assert buffer.first_index == 4
        assert buffer.latest_index == 9

    def test_clear_keeps_the_cumulative_drop_counter(self) -> None:
        buffer = EnvelopeBuffer(bucket_samples=2, max_buckets=2)
        buffer.append(batch(0, [1.0] * 6))
        assert buffer.dropped == 1
        buffer.clear()
        assert buffer.buckets == ()
        assert buffer.latest_index == -1
        assert buffer.dropped == 1  # cumulative, like the serial receive buffer


class TestWindows:
    def test_window_returns_overlapping_buckets(self) -> None:
        buffer = EnvelopeBuffer(bucket_samples=5)
        buffer.append(batch(0, [float(v) for v in range(20)]))
        buckets = buffer.window(3, 12)
        assert [b.start_index for b in buckets] == [0, 5, 10]  # 15 starts at/after 12

    def test_window_is_clamped_and_can_be_empty(self) -> None:
        buffer = EnvelopeBuffer(bucket_samples=5)
        buffer.append(batch(0, [1.0] * 10))
        assert buffer.window(-100, 5) != []
        assert buffer.window(100, 200) == []
        assert buffer.window(7, 7) == []
        assert buffer.window(9, 3) == []

    def test_window_after_trimming_starts_at_the_ring_origin(self) -> None:
        buffer = EnvelopeBuffer(bucket_samples=2, max_buckets=3)
        buffer.append(batch(0, [float(v) for v in range(10)]))
        buckets = buffer.window(0, 10)
        assert [b.start_index for b in buckets] == [4, 6, 8]

    def test_bucket_at_answers_for_data_gap_and_open_buckets(self) -> None:
        buffer = EnvelopeBuffer(bucket_samples=4)
        buffer.append(batch(0, [math.nan] * 4))
        buffer.append(batch(4, [1.0] * 4))
        buffer.append(batch(8, [2.0, 2.0]))  # open tail
        assert buffer.bucket_at(4) is buffer.buckets[1]
        assert buffer.bucket_at(2).is_gap
        assert buffer.bucket_at(9).start_index == 8
        assert buffer.bucket_at(100) is None

    def test_invalid_construction_arguments_raise(self) -> None:
        with pytest.raises(ValueError):
            EnvelopeBuffer(bucket_samples=0)
        with pytest.raises(ValueError):
            EnvelopeBuffer(max_buckets=0)


class TestOpenBucket:
    def test_buckets_property_includes_the_open_tail(self) -> None:
        buffer = EnvelopeBuffer(bucket_samples=4)
        buffer.append(batch(0, [3.0, 1.0]))
        buckets = buffer.buckets
        assert len(buffer) == 1
        assert buckets[-1].start_index == 0
        assert buckets[-1].min_ua == 1.0
        assert buckets[-1].max_ua == 3.0
