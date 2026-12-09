"""MatrixFrameDecoder: frame boundaries in a stream that arrives in arbitrary chunks, with
and without a header; every byte outside a frame is counted; each frame is dated by the
chunk its first byte came in with."""

from __future__ import annotations

import pytest

from egt.tools.heatmap.domain.errors import FrameSpecError
from egt.tools.heatmap.domain.frame_decoder import FrameLayout, build_frame_decoder
from egt.tools.heatmap.domain.spec import FrameSpec

HEADER = b"\xAA\x55"
A = b"\x01\x02\x03\x04"
B = b"\x05\x06\x07\x08"
C = b"\x09\x0A\x0B\x0C"
D = b"\x0D\x0E\x0F\x10"


def framed(cells: bytes, *, seq: int = 0) -> bytes:
    """``AA 55 | seq | 2 x 2 uint8 | xor``: the shape of the simulated matrix device."""
    body = bytes([seq]) + cells
    xor = 0
    for byte in body:
        xor ^= byte
    return HEADER + body + bytes([xor])


#: A 2 x 2 grid of uint8 behind a header, a sequence byte in front and a checksum behind.
SPEC = FrameSpec(header_hex="AA 55", rows=2, cols=2, cell_offset=1, frame_length=8)


def with_header() -> object:
    return build_frame_decoder(SPEC)


def headerless(rows: int = 2, cols: int = 2) -> object:
    return build_frame_decoder(FrameSpec(rows=rows, cols=cols))


def data_of(frames: list) -> list[bytes]:
    return [frame.data for frame in frames]


class TestHeaderless:
    """Nothing to align on: every ``frame_length`` bytes is a frame."""

    def test_every_frame_length_bytes_is_a_frame(self) -> None:
        decoder = headerless(rows=1, cols=2)
        frames = decoder.feed(bytes(range(5)), 10)
        assert data_of(frames) == [b"\x00\x01", b"\x02\x03"]
        assert (decoder.frames, decoder.skipped_bytes, decoder.pending) == (2, 0, 1)

    def test_a_frame_split_across_chunks_is_dated_by_the_earlier_chunk(self) -> None:
        decoder = headerless()
        assert decoder.feed(b"\x01\x02", 10) == []
        frames = decoder.feed(b"\x03\x04", 20)
        assert [(frame.timestamp_ns, frame.data) for frame in frames] == [(10, A)]

    def test_a_short_tail_waits_and_is_counted_at_the_end_of_the_stream(self) -> None:
        decoder = headerless()
        assert decoder.feed(b"\x01\x02\x03", 1) == [] and decoder.pending == 3
        assert decoder.finish() == []
        assert (decoder.skipped_bytes, decoder.pending) == (3, 0)

    def test_a_frame_cut_short_at_the_end_of_the_stream_is_not_a_frame(self) -> None:
        decoder = headerless()
        assert data_of(decoder.feed(A + b"\x05\x06\x07", 1)) == [A]
        assert decoder.pending == 3 and not decoder.holds_frame

    def test_flush_releases_nothing_while_a_frame_is_incomplete(self) -> None:
        decoder = headerless()
        decoder.feed(b"\x01\x02\x03", 1)
        assert decoder.flush() == [] and decoder.pending == 3

    def test_the_stream_goes_on_after_a_flush(self) -> None:
        decoder = headerless()
        decoder.feed(A, 1)
        assert decoder.flush() == []
        assert data_of(decoder.feed(B, 2)) == [B]

    def test_an_empty_chunk_changes_nothing(self) -> None:
        decoder = headerless()
        assert decoder.feed(b"", 5) == [] and decoder.pending == 0

    def test_values_wider_than_one_byte_are_one_value_each(self) -> None:
        decoder = build_frame_decoder(FrameSpec(rows=1, cols=2, cell_format="H"))
        frames = decoder.feed(b"\x01\x00\x00\xff\x02\x00", 1)
        assert data_of(frames) == [b"\x01\x00\x00\xff"]

    def test_a_frame_is_never_held_back_so_nothing_is_pending_once_it_is_whole(self) -> None:
        decoder = headerless()
        decoder.feed(A, 1)
        assert decoder.pending == 0 and not decoder.holds_frame

    def test_the_timestamp_must_be_an_integer(self) -> None:
        decoder = headerless()
        with pytest.raises(TypeError):
            decoder.feed(A, 1.5)  # type: ignore[arg-type]
        with pytest.raises(TypeError):
            decoder.feed(A, True)  # type: ignore[arg-type]


class TestWithHeader:
    """The header says where a frame starts; everything else has to prove it."""

    def test_noise_before_the_first_header_is_skipped_and_counted(self) -> None:
        decoder = with_header()
        assert decoder.feed(b"\x00\x13\x37" + framed(A), 1) == []  # it waits for a look-ahead
        assert data_of(decoder.flush()) == [A]
        assert (decoder.frames, decoder.skipped_bytes, decoder.pending) == (1, 3, 0)

    def test_a_frame_that_cannot_be_confirmed_is_left_altogether(self) -> None:
        # A header, then fewer bytes than a frame: nothing is taken until the rest comes.
        decoder = with_header()
        assert decoder.feed(HEADER + b"\x01\x02", 1) == []
        assert (decoder.skipped_bytes, decoder.pending) == (0, 4)
        assert decoder.holds_frame is False

    def test_the_offset_and_the_trailer_stay_out_of_the_values(self) -> None:
        decoder = with_header()
        # seq=0x7B and the checksum would be the first and the last byte of the frame.
        assert data_of(decoder.feed(framed(A, seq=0x7B) + framed(B, seq=0x2C), 1)) == [A, B]

    def test_the_first_frame_waits_for_the_next_header(self) -> None:
        decoder = with_header()
        assert decoder.feed(framed(A), 1) == []
        assert decoder.holds_frame and decoder.pending == 8
        frames = decoder.feed(framed(B, seq=1), 2)
        assert data_of(frames) == [A, B]  # aligned now: the second came at once
        assert decoder.skipped_bytes == 0

    def test_a_frame_split_at_any_point_is_assembled(self) -> None:
        stream = b"\xEE" + framed(A) + framed(B, seq=1)
        for cut in range(1, len(stream)):
            decoder = with_header()
            frames = decoder.feed(stream[:cut], 1) + decoder.feed(stream[cut:], 2)
            assert data_of(frames) == [A, B], f"cut at {cut}"
            assert decoder.skipped_bytes == 1

    @pytest.mark.parametrize("cut", range(1, 16))
    def test_a_frame_is_dated_by_the_chunk_its_first_byte_came_in(self, cut: int) -> None:
        stream = framed(A) + framed(B, seq=1)  # B begins at byte 8
        decoder = with_header()
        frames = decoder.feed(stream[:cut], 1) + decoder.feed(stream[cut:], 2)
        # B's first byte is in the first chunk whenever the cut lies behind its start.
        second = 1 if cut > 8 else 2
        assert [(frame.data, frame.timestamp_ns) for frame in frames] == [(A, 1), (B, second)]

    def test_noise_in_one_chunk_and_the_frame_in_the_next_dates_the_frame_by_the_latter(
        self,
    ) -> None:
        decoder = with_header()
        assert decoder.feed(b"\x00\x11", 1) == []
        frames = decoder.feed(framed(A) + framed(B, seq=1), 2)
        assert [(frame.data, frame.timestamp_ns) for frame in frames] == [(A, 2), (B, 2)]
        assert decoder.skipped_bytes == 2

    def test_a_header_that_nothing_confirms_is_guessed_again(self) -> None:
        # Joined mid-frame: the tail of a frame carries AA 55, but no header follows
        # it one frame later - so it was not a frame start.
        junk = HEADER + b"\x00" * 9
        decoder = with_header()
        assert decoder.feed(junk + framed(A), 1) == []
        assert (decoder.skipped_bytes, decoder.pending) == (11, 8)
        assert data_of(decoder.feed(framed(B, seq=1), 2)) == [A, B]
        assert decoder.skipped_bytes == 11

    def test_two_header_patterns_one_frame_apart_in_noise_cost_one_wrong_frame(self) -> None:
        # Two headers exactly frame_length apart look exactly like a frame: no decoder
        # can tell. The stream is right again from the next frame on.
        noise = HEADER + b"\x00" * 6
        decoder = with_header()
        frames = decoder.feed(noise + framed(A) + framed(B, seq=1), 1)
        assert data_of(frames) == [b"\x00\x00\x00\x00", A, B]
        assert (decoder.skipped_bytes, decoder.frames) == (0, 3)

    def test_once_aligned_noise_behind_a_frame_cannot_get_it_rejected(self) -> None:
        decoder = with_header()
        assert data_of(decoder.feed(framed(A) + framed(B, seq=1), 1)) == [A, B]
        assert data_of(decoder.feed(framed(C, seq=2) + b"\xFF\x00\xFE", 2)) == [C]

    def test_noise_between_frames_breaks_the_alignment_and_the_stream_resyncs(self) -> None:
        decoder = with_header()
        stream = (
            framed(A) + framed(B, seq=1) + b"\x01\x02\x03" + framed(C, seq=2) + framed(D, seq=3)
        )
        assert data_of(decoder.feed(stream, 1)) == [A, B, C, D]
        assert decoder.skipped_bytes == 3

    def test_lost_bytes_in_the_middle_cost_at_most_one_wrong_frame(self) -> None:
        # The second half of B was lost. Its header is where a frame should start, so
        # the decoder takes what is there (one wrong frame), then finds C's header again.
        decoder = with_header()
        stream = framed(A) + framed(B, seq=1)[:4] + framed(C, seq=2) + framed(D, seq=3)
        frames = decoder.feed(stream, 1) + decoder.flush()
        wrong = framed(B, seq=1)[3:4] + framed(C, seq=2)[:3]
        assert data_of(frames) == [A, wrong, D]
        assert decoder.skipped_bytes == 4  # the rest of C, which held no header
        assert decoder.frames == 3

    def test_a_header_inside_the_values_does_not_derail_a_synced_stream(self) -> None:
        decoder = with_header()
        cells = b"\xAA\x55\x0A\x0B"
        stream = framed(cells) + framed(B, seq=1) + framed(C, seq=2)
        assert data_of(decoder.feed(stream, 1)) == [cells, B, C]
        assert decoder.skipped_bytes == 0

    def test_a_stream_joined_on_a_header_pattern_inside_values_finds_the_next_frame(
        self,
    ) -> None:
        # Joined three bytes into a frame whose first values are AA 55.
        first = framed(b"\xAA\x55\x0A\x0B")
        decoder = with_header()
        frames = decoder.feed(first[3:] + framed(B, seq=1) + framed(C, seq=2), 1)
        assert data_of(frames) == [B, C]
        assert decoder.skipped_bytes == 5  # the tail of the frame we joined in

    def test_an_incomplete_frame_waits_for_the_rest_of_it(self) -> None:
        decoder = with_header()
        assert data_of(decoder.feed(framed(A) + framed(B, seq=1)[:5], 1)) == [A]
        assert decoder.pending == 5 and not decoder.holds_frame
        assert data_of(decoder.feed(framed(B, seq=1)[5:], 2)) == [B]

    def test_finish_releases_the_last_frame(self) -> None:
        decoder = with_header()
        assert decoder.feed(framed(A), 1) == []
        frames = decoder.finish()
        assert data_of(frames) == [A]
        assert (decoder.pending, decoder.skipped_bytes) == (0, 0)

    def test_finish_counts_what_is_left_over(self) -> None:
        decoder = with_header()
        decoder.feed(framed(A), 1)
        decoder.finish()
        assert data_of(decoder.feed(framed(B, seq=1) + b"\x01\x02", 2)) == [B]
        assert decoder.finish() == []
        assert (decoder.skipped_bytes, decoder.pending) == (2, 0)

    def test_flush_releases_the_frame_of_an_idle_stream_and_drops_nothing(self) -> None:
        decoder = with_header()
        assert decoder.feed(framed(A), 1) == []
        assert data_of(decoder.flush()) == [A]
        assert (decoder.pending, decoder.skipped_bytes) == (0, 0)
        # The stream goes on: the next frame needs no new look-ahead.
        assert data_of(decoder.feed(framed(B, seq=1), 2)) == [B]

    def test_the_stream_stays_aligned_after_a_finish(self) -> None:
        decoder = with_header()
        decoder.feed(framed(A), 1)
        decoder.finish()
        assert data_of(decoder.feed(framed(B, seq=1), 2)) == [B]

    def test_values_may_be_wide_and_the_frame_longer_than_its_values(self) -> None:
        spec = FrameSpec(
            header_hex="55 AA FF",
            rows=1,
            cols=2,
            cell_format="h",
            byte_order=">",
            cell_offset=2,
            frame_length=12,
        )
        decoder = build_frame_decoder(spec)
        frame = b"\x55\xAA\xFF" + b"\x00\x01" + b"\xFF\xFF\x00\x01" + b"\xDE\xAD\xBE"
        frames = decoder.feed(frame + frame, 1)
        assert data_of(frames) == [b"\xFF\xFF\x00\x01"] * 2
        assert decoder.layout.trailing_bytes == 3


class TestCounters:
    def test_before_the_first_alignment_a_frame_followed_by_noise_is_not_trusted(self) -> None:
        # A's header is followed by noise, not by the next frame: it looks like a header
        # pattern inside a payload. The stream starts for real at B, which C confirms.
        decoder = with_header()
        stream = framed(A) + b"\x11\x22" + framed(B, seq=1) + framed(C, seq=2)
        decoder.feed(stream[:5], 1)
        decoder.feed(stream[5:], 2)
        assert (decoder.frames, decoder.skipped_bytes) == (2, 10)

    def test_reset_forgets_the_buffer_the_sync_and_every_counter(self) -> None:
        decoder = with_header()
        decoder.feed(b"\x00\x00" + framed(A), 1)
        assert decoder.frames == 0 and decoder.skipped_bytes == 2  # A still waits
        assert data_of(decoder.flush()) == [A]
        assert decoder.frames == 1
        decoder.reset()
        assert (decoder.frames, decoder.skipped_bytes, decoder.pending) == (0, 0, 0)
        # Not aligned any more: the next frame waits for its successor again.
        assert decoder.feed(framed(B, seq=1), 2) == []

    def test_a_reset_headerless_decoder_is_aligned_at_once(self) -> None:
        decoder = headerless(rows=1, cols=1)
        decoder.feed(b"\x01", 1)
        decoder.reset()
        assert data_of(decoder.feed(b"\x02", 2)) == [b"\x02"]


class TestConstruction:
    def test_an_unusable_spec_raises_before_any_byte_is_seen(self) -> None:
        with pytest.raises(FrameSpecError):
            build_frame_decoder(FrameSpec(rows=0, cols=2))

    def test_the_layout_is_the_one_the_spec_describes(self) -> None:
        layout: FrameLayout = with_header().layout  # type: ignore[attr-defined]
        assert (layout.header, layout.cell_start, layout.cell_bytes) == (HEADER, 3, 4)
        assert (layout.frame_length, layout.trailing_bytes, layout.cells) == (8, 1, 4)
