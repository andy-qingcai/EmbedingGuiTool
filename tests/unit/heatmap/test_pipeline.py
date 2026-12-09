"""FramePipeline tests: splitting, retention, rebuild, drops, counters.

Pure single-thread tests: no threads, no ports, deterministic bytes in and
frames out. The store is read through ``frame()`` after every step.
"""

from __future__ import annotations

import dataclasses
import struct

import pytest

from egt.tools.heatmap.application.pipeline import RETAINED_BYTES, FramePipeline
from egt.tools.heatmap.domain.cells import decode_cells
from egt.tools.heatmap.domain.errors import FrameSpecError
from egt.tools.heatmap.domain.spec import FrameSpec

#: Two rows, two columns, one byte each; the frame is header + 4 values.
SPEC = FrameSpec(header_hex="AA 55", rows=2, cols=2, cell_format="B")
#: The same frame boundaries, but the four value bytes are two uint16.
SPEC_U16 = FrameSpec(header_hex="AA 55", rows=2, cols=1, cell_format="H")
#: No header at all: every ``frame_length`` bytes is a frame.
SPEC_PLAIN = FrameSpec(rows=2, cols=2, cell_format="B")


def make(spec: FrameSpec = SPEC, **kwargs: object) -> FramePipeline:
    return FramePipeline(spec, **kwargs)


def frame(*values: int) -> bytes:
    """One frame of :data:`SPEC`: the header, then ``values`` padded to four bytes."""
    return b"\xaa\x55" + bytes(values).ljust(4, b"\x00")


def feed(pipeline: FramePipeline, data: bytes, ts: int = 1_000) -> list:
    return pipeline.feed(data, timestamp_ns=ts)


# ---- feeding ------------------------------------------------------------------------


class TestFeed:
    def test_frames_across_chunk_boundaries(self) -> None:
        pipeline = make()
        assert feed(pipeline, frame(1)[:4]) == []
        assert pipeline.store.total == 0
        # The look-ahead sees the successor's header: frame 1 is certain now.
        first = feed(pipeline, frame(1)[4:] + frame(2)[:3])
        assert [item.index for item in first] == [0]
        assert first[0].data == frame(1)[2:]
        second = feed(pipeline, frame(2)[3:])
        assert [item.index for item in second] == [1]
        assert pipeline.store.total == 2
        assert pipeline.stats.frames == 2

    def test_a_headerless_stream_is_cut_every_frame_length(self) -> None:
        pipeline = make(SPEC_PLAIN)
        assert feed(pipeline, b"\x01\x02") == []
        done = feed(pipeline, b"\x03\x04")
        assert len(done) == 1
        assert done[0].data == b"\x01\x02\x03\x04"
        assert pipeline.store.total == 1

    def test_a_frame_is_dated_by_the_chunk_its_first_byte_came_in(self) -> None:
        pipeline = make()
        feed(pipeline, frame(1)[:4], ts=100)
        feed(pipeline, frame(1)[4:] + frame(2), ts=200)
        feed(pipeline, frame(3), ts=300)  # completes nothing yet
        assert [pipeline.store.frame(i).timestamp_ns for i in range(2)] == [100, 200]

    def test_noise_before_a_frame_is_skipped_and_counted(self) -> None:
        pipeline = make()
        feed(pipeline, b"\x00" + frame(1) + frame(2))
        assert pipeline.store.total == 2
        assert pipeline.stats.skipped_bytes == 1

    def test_store_frames_carry_the_values_of_the_spec(self) -> None:
        pipeline = make()
        feed(pipeline, frame(1, 2, 3, 4) + frame(5, 6, 7, 8))
        cells = decode_cells(pipeline.store.frame(1).data, pipeline.layout)
        assert list(cells) == [5.0, 6.0, 7.0, 8.0]
        assert (pipeline.layout.rows, pipeline.layout.cols) == (2, 2)

    def test_the_constructor_rejects_an_unusable_spec(self) -> None:
        with pytest.raises(FrameSpecError):
            make(FrameSpec(header_hex="AA 5"))  # an odd number of hex digits


# ---- idle flush and end of stream -----------------------------------------------------


class TestFlushAndFinish:
    def test_flush_releases_the_held_back_frame(self) -> None:
        pipeline = make()
        assert feed(pipeline, frame(1)) == []  # the look-ahead holds it back
        assert pipeline.holds_pending_output is True
        released = pipeline.flush()
        assert len(released) == 1 and released[0].index == 0
        assert pipeline.store.total == 1
        assert pipeline.holds_pending_output is False

    def test_flush_with_nothing_held_releases_nothing(self) -> None:
        pipeline = make()
        assert pipeline.flush() == []
        feed(pipeline, frame(1) + frame(2))  # synced: both come out at once
        assert pipeline.flush() == []
        assert pipeline.store.total == 2

    def test_only_a_whole_held_frame_counts_as_pending_output(self) -> None:
        pipeline = make()
        feed(pipeline, frame(1))
        assert pipeline.holds_pending_output is True  # held back for its look-ahead
        assert len(pipeline.flush()) == 1
        feed(pipeline, frame(2)[:3])  # the next frame is still arriving
        assert pipeline.holds_pending_output is False  # a flush could release nothing

    def test_finish_releases_the_last_frame_and_counts_the_remainder(self) -> None:
        pipeline = make()
        feed(pipeline, frame(1) + b"\x7f")  # one torn byte behind the frame
        assert pipeline.store.total == 0
        released = pipeline.finish()
        assert [item.data for item in released] == [frame(1)[2:]]
        assert pipeline.stats.skipped_bytes == 1
        assert pipeline.finish() == []  # idempotent once the stream is done

    def test_bytes_fed_after_a_finish_belong_to_a_stream_that_goes_on(self) -> None:
        pipeline = make()
        feed(pipeline, frame(1))
        assert pipeline.finish() != []
        appended = feed(pipeline, frame(2))  # the stream went on, and it was still aligned
        assert [item.data for item in appended] == [frame(2)[2:]]
        assert pipeline.store.total == 2


# ---- counters -------------------------------------------------------------------------


class TestCounters:
    def test_skipped_bytes_accumulate_across_a_drop(self) -> None:
        pipeline = make()
        feed(pipeline, b"\x01" + frame(1) + frame(2))
        assert pipeline.stats.skipped_bytes == 1
        pipeline.note_drop()  # the decoder restarts its counters; the totals must not
        feed(pipeline, b"\x02" + frame(3) + frame(4))
        assert pipeline.stats.skipped_bytes == 2
        assert pipeline.stats.frames == 4

    def test_every_drop_is_counted_as_a_gap(self) -> None:
        pipeline = make()
        assert pipeline.stats.gaps == 0
        pipeline.note_drop()
        pipeline.note_drop()
        assert pipeline.stats.gaps == 2

    def test_stats_is_a_frozen_value(self) -> None:
        pipeline = make()
        with pytest.raises(dataclasses.FrozenInstanceError):
            pipeline.stats.frames = 99

    def test_clear_forgets_every_counter(self) -> None:
        pipeline = make()
        feed(pipeline, b"\x01" + frame(1))
        pipeline.note_drop()
        pipeline.clear()
        stats = pipeline.stats
        assert (stats.frames, stats.skipped_bytes, stats.gaps) == (0, 0, 0)


# ---- note_drop ------------------------------------------------------------------------


class TestNoteDrop:
    def test_the_buffer_is_forgotten_and_the_next_frame_says_after_gap(self) -> None:
        pipeline = make()
        feed(pipeline, frame(1))
        assert pipeline.holds_pending_output is True
        pipeline.note_drop()  # frame 1 is gone: its bytes were lost with the buffer
        assert pipeline.holds_pending_output is False
        appended = feed(pipeline, frame(2) + frame(3))
        assert [item.data for item in appended] == [frame(2)[2:], frame(3)[2:]]
        assert [item.after_gap for item in appended] == [True, False]
        assert pipeline.store.total == 2

    def test_several_drops_set_the_flag_only_once(self) -> None:
        pipeline = make()
        feed(pipeline, frame(1) + frame(2))
        pipeline.note_drop()
        pipeline.note_drop()
        appended = feed(pipeline, frame(3) + frame(4))  # after a drop the stream re-syncs
        assert [item.after_gap for item in appended] == [True, False]
        assert pipeline.stats.gaps == 2

    def test_a_drop_before_the_first_frame_marks_that_frame(self) -> None:
        # The flag says bytes were lost right before this frame - true even when
        # nothing before it was ever kept.
        pipeline = make()
        pipeline.note_drop()
        appended = feed(pipeline, b"\x00" + frame(1) + frame(2))
        assert [item.after_gap for item in appended] == [True, False]

    def test_a_drop_does_not_count_a_gap_flag_without_a_decoder_reset_need(self) -> None:
        pipeline = make()
        feed(pipeline, frame(1) + frame(2))
        before = [pipeline.store.frame(i) for i in range(2)]
        pipeline.note_drop()
        assert [pipeline.store.frame(i) for i in range(2)] == before  # kept frames are untouched


# ---- retention and rebuild ------------------------------------------------------------


class TestRetentionAndRebuild:
    def test_retention_stays_bounded_oldest_first(self) -> None:
        pipeline = make(retained_bytes=16)  # about two frames plus noise
        for number in range(30):
            feed(pipeline, frame(number), ts=number)
        assert 0 < pipeline.retained_bytes <= 16
        kept = pipeline.rebuild(SPEC)
        assert 0 < len(kept) < 30
        assert kept[-1].data == frame(29)[2:]  # the newest frame is kept

    def test_a_rebuild_renumbers_the_frames_and_keeps_their_chunk_times(self) -> None:
        pipeline = make()
        feed(pipeline, frame(1) + frame(2), ts=1_000)
        assert pipeline.store.total == 2
        kept = pipeline.rebuild(SPEC)
        assert [item.index for item in kept] == [0, 1]  # numbered from 0 again
        assert kept[0].timestamp_ns == 1_000  # the original chunk time
        assert pipeline.store.total == 2
        assert [pipeline.store.frame(i).data for i in range(2)] == [
            frame(1)[2:],
            frame(2)[2:],
        ]

    def test_a_rebuild_of_a_running_stream_waits_for_the_look_ahead_again(self) -> None:
        pipeline = make()
        feed(pipeline, frame(1))  # the first frame of a headered stream is held back
        assert pipeline.rebuild(SPEC) == []  # the rebuilt stream holds it once more
        assert pipeline.store.total == 0
        assert pipeline.holds_pending_output is True
        assert len(pipeline.flush()) == 1
        assert pipeline.store.total == 1

    def test_a_rebuild_of_a_finished_stream_ends_the_same_way(self) -> None:
        pipeline = make()
        feed(pipeline, frame(1))
        assert pipeline.finish() != []
        assert pipeline.rebuild(SPEC) != []
        assert pipeline.store.total == 1

    def test_a_rebuild_reads_the_same_bytes_by_another_spec(self) -> None:
        pipeline = make()
        feed(pipeline, frame(1, 2, 3, 4) + frame(5, 6, 7, 8))
        assert pipeline.layout.cell_format == "B"
        kept = pipeline.rebuild(SPEC_U16)
        assert len(kept) == 2
        assert pipeline.spec is SPEC_U16
        assert pipeline.layout.cell_format == "H"
        cells = decode_cells(kept[1].data, pipeline.layout)
        assert list(cells) == list(struct.unpack("<2H", b"\x05\x06\x07\x08"))

    def test_a_rebuild_with_a_bad_spec_leaves_everything_untouched(self) -> None:
        pipeline = make()
        feed(pipeline, frame(1) + frame(2))
        pipeline.note_drop()
        feed(pipeline, frame(3))
        before = (
            pipeline.store.total,
            pipeline.store.frame(0),
            pipeline.stats,
            pipeline.spec,
            pipeline.retained_bytes,
            pipeline.holds_pending_output,
        )
        with pytest.raises(FrameSpecError):
            pipeline.rebuild(FrameSpec(header_hex="AA 55", rows=2, cols=2, frame_length=3))
        assert (
            pipeline.store.total,
            pipeline.store.frame(0),
            pipeline.stats,
            pipeline.spec,
            pipeline.retained_bytes,
            pipeline.holds_pending_output,
        ) == before

    def test_a_rebuild_reproduces_the_holes(self) -> None:
        pipeline = make()
        feed(pipeline, frame(1) + frame(2))
        pipeline.note_drop()
        feed(pipeline, frame(3) + frame(4))  # after a drop the stream re-syncs
        assert [pipeline.store.frame(i).after_gap for i in range(4)] == [False, False, True, False]
        kept = pipeline.rebuild(SPEC)
        # Without its marker the rebuild would stitch the two sides of the hole
        # into one stream; with it, frame 3 carries the flag again - and the gap
        # is counted again, by the marker.
        assert [item.after_gap for item in kept] == [False, False, True, False]
        assert pipeline.stats.gaps == 1

    def test_a_rebuild_reproduces_a_hole_before_the_first_frame(self) -> None:
        pipeline = make()
        pipeline.note_drop()  # bytes lost before anything was decoded
        feed(pipeline, b"\x00" + frame(1) + frame(2), ts=5)
        assert pipeline.store.frame(0).after_gap is True
        kept = pipeline.rebuild(SPEC)
        assert [item.after_gap for item in kept] == [True, False]
        assert pipeline.stats.gaps == 1
        assert pipeline.stats.skipped_bytes == 1  # the noise byte, counted again

    def test_a_rebuild_does_not_grow_the_retention(self) -> None:
        pipeline = make(retained_bytes=16)
        for number in range(20):
            feed(pipeline, frame(number))
        used = pipeline.retained_bytes
        pipeline.rebuild(SPEC)
        assert pipeline.retained_bytes == used


# ---- start_over / reset_partial_state ---------------------------------------------------


class TestStartOver:
    def test_a_new_source_starts_from_nothing(self) -> None:
        pipeline = make()
        feed(pipeline, frame(1))
        pipeline.note_drop()
        feed(pipeline, frame(2) + frame(3))
        pipeline.start_over()
        assert pipeline.store.total == 0
        stats = pipeline.stats
        assert (stats.frames, stats.skipped_bytes, stats.gaps) == (0, 0, 0)
        assert pipeline.retained_bytes == 0
        appended = feed(pipeline, frame(7) + frame(8))
        assert [item.index for item in appended] == [0, 1]
        assert appended[0].after_gap is False  # no hole of the old stream follows it

    def test_start_over_installs_another_spec(self) -> None:
        pipeline = make()
        feed(pipeline, frame(1))
        pipeline.start_over(SPEC_PLAIN)
        assert pipeline.spec is SPEC_PLAIN
        feed(pipeline, b"\x01\x02\x03\x04")
        assert pipeline.store.total == 1

    def test_start_over_with_a_bad_spec_leaves_everything_untouched(self) -> None:
        pipeline = make()
        feed(pipeline, frame(1) + frame(2))
        with pytest.raises(FrameSpecError):
            pipeline.start_over(FrameSpec(header_hex="zz"))
        assert pipeline.store.total == 2
        assert pipeline.spec is SPEC


class TestResetPartialState:
    def test_nothing_half_decoded_survives_it(self) -> None:
        pipeline = make()
        feed(pipeline, frame(1))
        assert pipeline.holds_pending_output is True
        pipeline.reset_partial_state()
        assert pipeline.holds_pending_output is False
        appended = feed(pipeline, frame(2) + frame(3))
        assert [item.data for item in appended] == [frame(2)[2:], frame(3)[2:]]
        assert appended[0].after_gap is False  # bug containment is not a stream hole
        assert pipeline.stats.gaps == 0


# ---- constants --------------------------------------------------------------------------


def test_retained_bytes_default_is_four_mebibytes() -> None:
    assert RETAINED_BYTES == 4 << 20
    assert FramePipeline(SPEC).retained_bytes == 0
