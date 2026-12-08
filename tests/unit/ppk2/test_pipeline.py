"""SamplePipeline tests: words -> batches, lost-sample insertion, residual, reset.

Reference values come from a directly-driven ``SampleConverter``, so the
pipeline is verified against the domain conversion term by term.
"""

from __future__ import annotations

from array import array

import pytest

from egt.tools.ppk2.application.dtos import SampleBatch
from egt.tools.ppk2.application.pipeline import MAX_GAP_INSERT, SamplePipeline
from egt.tools.ppk2.domain.converter import SampleConverter
from egt.tools.ppk2.domain.model import (
    COUNTER_MOD,
    CalibrationTable,
    SampleWord,
)
from tests.support.fake_probe import encode_stream, sample_word_bytes

CAL = CalibrationTable()
VDD_MV = 3300
T_NS = 1_000


def direct_convert(words: list[SampleWord], vdd_mv: int = VDD_MV) -> list[float]:
    """The ground truth: the same words through a directly-driven converter."""
    converter = SampleConverter(CAL, vdd_mv)
    return [converter.convert(word) for word in words]


def to_words(data: bytes) -> list[SampleWord]:
    return [
        SampleWord.from_uint32(int.from_bytes(data[i : i + 4], "little"))
        for i in range(0, len(data) - len(data) % 4, 4)
    ]


def currents_of(batch: SampleBatch) -> list[float]:
    return list(batch.current_ua)


def assert_close(left: list[float], right: list[float]) -> None:
    assert len(left) == len(right)
    for a, b in zip(left, right, strict=False):
        if a != a:  # NaN placeholder on both sides at the same position
            assert b != b
        else:
            assert a == pytest.approx(b, rel=1e-5, abs=1e-9)


class TestNormalBatches:
    def test_counter_continuity_produces_no_nan(self) -> None:
        data = encode_stream(range(20), start_counter=3)
        pipeline = SamplePipeline(CAL, VDD_MV)
        batch = pipeline.feed(data, T_NS)
        assert len(batch) == 20
        assert batch.missed == 0
        assert batch.start_index == 0
        assert batch.logic == bytes(20)
        assert batch.timestamp_ns == T_NS
        assert_close(currents_of(batch), direct_convert(to_words(data)))

    def test_empty_feed_yields_empty_batch_without_advancing(self) -> None:
        pipeline = SamplePipeline(CAL, VDD_MV)
        batch = pipeline.feed(b"", T_NS)
        assert len(batch) == 0
        assert pipeline.start_index == 0

    def test_start_index_strictly_increases_across_batches(self) -> None:
        pipeline = SamplePipeline(CAL, VDD_MV)
        first = pipeline.feed(encode_stream(range(5)), T_NS)
        second = pipeline.feed(encode_stream(range(5), start_counter=5), T_NS + 1)
        assert first.start_index == 0
        assert second.start_index == 5
        assert pipeline.start_index == 10

    def test_constructor_start_index_is_honoured(self) -> None:
        pipeline = SamplePipeline(CAL, VDD_MV, start_index=1000)
        batch = pipeline.feed(encode_stream(range(3)), T_NS)
        assert batch.start_index == 1000
        assert pipeline.start_index == 1003


class TestResidual:
    def test_partial_word_is_carried_across_batches(self) -> None:
        data = encode_stream(range(2))
        pipeline = SamplePipeline(CAL, VDD_MV)
        first = pipeline.feed(data[:2], T_NS)  # half a word
        assert len(first) == 0
        assert pipeline.pending_bytes == 2
        second = pipeline.feed(data[2:], T_NS + 1)
        assert len(second) == 2
        assert pipeline.pending_bytes == 0
        assert second.start_index == 0
        assert_close(currents_of(second), direct_convert(to_words(data)))

    def test_odd_number_of_bytes_drops_the_torn_tail(self) -> None:
        data = encode_stream(range(3)) + b"\x01\x02"  # 2 trailing junk bytes
        pipeline = SamplePipeline(CAL, VDD_MV)
        batch = pipeline.feed(data, T_NS)
        assert len(batch) == 3
        assert pipeline.pending_bytes == 2


class TestLostSamples:
    def test_counter_gap_inserts_nan_placeholders(self) -> None:
        # counter 5 -> 10: 4 samples missing between them
        data = encode_stream([100, 200], counters=[5, 10])
        pipeline = SamplePipeline(CAL, VDD_MV)
        batch = pipeline.feed(data, T_NS)
        currents = currents_of(batch)
        assert len(batch) == 6  # real, 4 placeholders, real
        assert batch.missed == 4
        assert currents[0] == currents[0]  # the first word is real
        assert all(current != current for current in currents[1:5])  # NaN placeholders
        assert_close([currents[0]], direct_convert(to_words(data[:4])))
        assert_close([currents[5]], direct_convert(to_words(data[4:8])))
        assert batch.logic == bytes(6)  # logic of lost samples is 0

    def test_gap_of_63_when_counter_does_not_advance(self) -> None:
        # same counter twice: gap = (0 - 1) mod 64 = 63 (the wrap boundary case)
        data = encode_stream([100, 200], counters=[7, 7])
        pipeline = SamplePipeline(CAL, VDD_MV)
        batch = pipeline.feed(data, T_NS)
        assert len(batch) == 65  # real, 63 placeholders, real
        assert batch.missed == 63
        currents = currents_of(batch)
        assert currents[0] == currents[0]
        assert all(current != current for current in currents[1:64])
        assert_close([currents[64]], direct_convert(to_words(data[4:8])))

    def test_counter_wraparound_is_not_a_gap(self) -> None:
        data = encode_stream([100, 200, 300], counters=[62, 63, 0])
        pipeline = SamplePipeline(CAL, VDD_MV)
        batch = pipeline.feed(data, T_NS)
        assert len(batch) == 3
        assert batch.missed == 0

    def test_wraparound_gap_counts_correctly(self) -> None:
        # 62 -> 1: (1 - 62 - 1) mod 64 = 2 missing samples
        data = encode_stream([100, 200], counters=[62, 1])
        pipeline = SamplePipeline(CAL, VDD_MV)
        batch = pipeline.feed(data, T_NS)
        assert len(batch) == 4
        assert batch.missed == 2

    def test_first_word_never_counts_as_a_gap(self) -> None:
        data = encode_stream([100], counters=[17])  # arbitrary start counter
        pipeline = SamplePipeline(CAL, VDD_MV)
        batch = pipeline.feed(data, T_NS)
        assert len(batch) == 1
        assert batch.missed == 0

    def test_max_gap_insert_bound_is_defensive(self) -> None:
        """A single counter gap is <= COUNTER_MOD-1, far below the cap.

        The cap (same as ppk2_mcp) only guards pathological parser states;
        this property walk proves insertion never exceeds the actual gap.
        """
        assert MAX_GAP_INSERT == 1 << 16
        pipeline = SamplePipeline(CAL, VDD_MV)
        counters = [0, 1, 1, 40, 63, 0, 5]  # includes wrap, stall and big jumps
        values = list(range(len(counters)))
        batch = pipeline.feed(encode_stream(values, counters=counters), T_NS)
        expected_missing = sum(
            (counters[i] - counters[i - 1] - 1) % COUNTER_MOD for i in range(1, len(counters))
        )
        assert batch.missed == expected_missing
        assert len(batch) == len(counters) + expected_missing
        assert MAX_GAP_INSERT > COUNTER_MOD  # the cap can never bite on real gaps


class TestConversionOptions:
    def test_range_switch_goes_through_the_spike_filter(self) -> None:
        ranges = [0, 0, 0, 1, 1, 4, 4, 4]
        data = encode_stream(range(200, 208), ranges=ranges)
        pipeline = SamplePipeline(CAL, VDD_MV)
        batch = pipeline.feed(data, T_NS)
        assert_close(currents_of(batch), direct_convert(to_words(data)))

    def test_set_vdd_before_feed_changes_conversion(self) -> None:
        data = encode_stream(range(100, 105))
        pipeline = SamplePipeline(CAL, VDD_MV)
        pipeline.set_vdd_mv(2000)
        batch = pipeline.feed(data, T_NS)
        assert_close(currents_of(batch), direct_convert(to_words(data), vdd_mv=2000))

    def test_set_vdd_mid_stream_keeps_filter_state(self) -> None:
        data_a = encode_stream(range(10))
        data_b = encode_stream(range(10, 15), start_counter=10)
        pipeline = SamplePipeline(CAL, VDD_MV)
        first = pipeline.feed(data_a, T_NS)
        pipeline.set_vdd_mv(4500)
        second = pipeline.feed(data_b, T_NS + 1)
        # The reference converter applies the same VDD change at the same point.
        converter = SampleConverter(CAL, VDD_MV)
        reference = [converter.convert(word) for word in to_words(data_a)]
        converter.update_vdd(4500)
        reference += [converter.convert(word) for word in to_words(data_b)]
        assert_close(currents_of(first) + currents_of(second), reference)


class TestReset:
    def test_reset_restores_constructor_state(self) -> None:
        pipeline = SamplePipeline(CAL, VDD_MV, start_index=50)
        pipeline.feed(encode_stream(range(5)), T_NS)
        pipeline.feed(b"\x01\x02", T_NS + 1)  # residual
        pipeline.reset()
        assert pipeline.pending_bytes == 0
        assert pipeline.start_index == 50
        data = encode_stream([42], counters=[9])  # counter state was cleared
        batch = pipeline.feed(data, T_NS + 2)
        assert len(batch) == 1
        assert batch.missed == 0
        assert batch.start_index == 50
        assert_close(currents_of(batch), direct_convert(to_words(data)))


def test_batch_array_type_is_float32_like_array_f() -> None:
    pipeline = SamplePipeline(CAL, VDD_MV)
    batch = pipeline.feed(encode_stream(range(2)), T_NS)
    assert isinstance(batch.current_ua, array)
    assert batch.current_ua.typecode == "f"


def test_word_encoding_round_trip() -> None:
    word = sample_word_bytes(adc14=1234, rng=3, counter=45, logic=0xA5)
    parsed = SampleWord.from_uint32(int.from_bytes(word, "little"))
    assert parsed.adc14 == 1234 * 4  # official convention: the ADC value is used x4
    assert parsed.range == 3
    assert parsed.counter == 45
    assert parsed.logic == 0xA5
