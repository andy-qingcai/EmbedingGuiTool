"""FrameDecoder: layout validation, chunk-safe sync, look-ahead, honest counters."""

from __future__ import annotations

import math
import random
import struct

import pytest

from egt.tools.plot.domain.errors import ParserSpecError
from egt.tools.plot.domain.frame_decoder import (
    MAX_FRAME_LENGTH,
    FrameDecoder,
    build_frame_decoder,
    frame_layout,
    parse_header_hex,
)
from egt.tools.plot.domain.spec import ParserSpec

HEADER = b"\xaa\x55"


def frame(seq: int, a: int, b: int) -> bytes:
    """``AA 55 | seq | a | b``: the header and three uint8 fields (5 bytes)."""
    return HEADER + bytes([seq & 0xFF, a & 0xFF, b & 0xFF])


def three_bytes() -> ParserSpec:
    return ParserSpec.binary(frame_header_hex="AA 55", frame_length=5, field_format="BBB")


def synced_decoder() -> FrameDecoder:
    """A decoder whose stream started cleanly and whose buffer ends on a frame boundary."""
    decoder = build_frame_decoder(three_bytes())
    assert decoder.feed(frame(0, 0, 0) + frame(0, 0, 0)) == [(0.0, 0.0, 0.0), (0.0, 0.0, 0.0)]
    assert decoder.pending == 0
    return decoder


def frames_of(decoder: FrameDecoder, stream: bytes, sizes: list[int]) -> list[tuple[float, ...]]:
    frames: list[tuple[float, ...]] = []
    position = 0
    for size in sizes:
        frames += decoder.feed(stream[position : position + size])
        position += size
    frames += decoder.feed(stream[position:])
    frames += decoder.flush()
    return frames


class TestHeaderHex:
    @pytest.mark.parametrize("text", ["AA 55", "aa55", "0xAA, 0x55", "aa_55", "  Aa  55 "])
    def test_every_usual_spelling(self, text: str) -> None:
        assert parse_header_hex(text) == HEADER

    def test_blank_means_headerless(self) -> None:
        assert parse_header_hex("") == b"" and parse_header_hex("  ") == b""

    @pytest.mark.parametrize("text", ["A", "AG", "AA 5", "ZZ", "AA 55 G"])
    def test_odd_hex_is_rejected(self, text: str) -> None:
        with pytest.raises(ParserSpecError, match="帧头"):
            parse_header_hex(text)

    def test_an_overlong_header_is_rejected(self) -> None:
        with pytest.raises(ParserSpecError, match="帧头过长"):
            parse_header_hex(" ".join(["11"] * 17))


class TestLayout:
    def test_the_simulated_devices_frames_describe_a_layout(self) -> None:
        # ``sim://binary``: AA 55 | len | seq | 8 payload bytes | xor = 13 bytes.
        layout = frame_layout(
            ParserSpec.binary(frame_header_hex="AA 55", frame_length=13, field_format="BB8sB")
        )
        assert layout.header == HEADER
        assert layout.frame_length == 13
        assert layout.names == ("f1", "f2", "f3")  # the string field is not a series
        assert layout.numeric_positions == (0, 1, 3)
        assert layout.field_count == 3

    def test_names_may_be_given_and_a_leading_byte_order_in_the_format_is_ignored(self) -> None:
        layout = frame_layout(
            ParserSpec.binary(
                frame_length=4, field_format="<HH", byte_order=">", field_names=("a", "b")
            )
        )
        assert layout.names == ("a", "b")
        assert layout.struct_format == ">HH"  # the chosen byte order wins

    def test_trailing_padding_inside_the_frame_is_allowed(self) -> None:
        layout = frame_layout(ParserSpec.binary(frame_length=6, field_format="Hh"))
        assert layout.frame_length == 6  # 4 bytes of fields + 2 bytes of padding

    @pytest.mark.parametrize(
        ("field_format", "reason"),
        [
            ("", "不能为空"),
            ("   ", "不能为空"),
            ("BZ", "不支持的类型码"),
            ("BB3", "缺少类型码"),
            ("Bs", "长度"),
            ("B0H", "不能为 0"),
            ("B<H", "最前面"),
            ("8s", "数值字段"),
            ("xx", "数值字段"),
        ],
    )
    def test_a_field_format_that_is_not_a_layout(self, field_format: str, reason: str) -> None:
        spec = ParserSpec.binary(frame_length=16, field_format=field_format)
        with pytest.raises(ParserSpecError, match=reason):
            frame_layout(spec)

    @pytest.mark.parametrize("length", [0, -1, True, 5.0, "5", None])
    def test_the_frame_length_must_be_a_positive_integer(self, length: object) -> None:
        spec = ParserSpec.binary(frame_header_hex="AA 55", field_format="H")  # type: ignore[arg-type]
        spec = spec.replacing(frame_length=length)
        with pytest.raises(ParserSpecError, match="帧长"):
            frame_layout(spec)

    def test_the_frame_length_is_bounded(self) -> None:
        spec = ParserSpec.binary(frame_length=MAX_FRAME_LENGTH + 1, field_format="B")
        with pytest.raises(ParserSpecError, match="帧长过大"):
            frame_layout(spec)

    def test_the_frame_must_hold_the_header_and_the_fields(self) -> None:
        spec = ParserSpec.binary(frame_header_hex="AA 55", frame_length=4, field_format="HH")
        with pytest.raises(ParserSpecError, match="帧长小于"):
            frame_layout(spec)

    def test_the_byte_order_must_be_one_of_the_two(self) -> None:
        spec = ParserSpec.binary(frame_length=2, field_format="H", byte_order="=")
        with pytest.raises(ParserSpecError, match="字节序"):
            frame_layout(spec)

    @pytest.mark.parametrize(
        ("names", "reason"),
        [
            (("a",), "字段名有"),
            (("a", "b", "c", "d"), "字段名有"),
            (("a", "a", "b"), "重复"),
            (("a", " ", "b"), "空白"),
        ],
    )
    def test_field_names_must_match_the_numeric_fields(
        self, names: tuple[str, ...], reason: str
    ) -> None:
        spec = ParserSpec.binary(frame_length=3, field_format="BBB", field_names=names)
        with pytest.raises(ParserSpecError, match=reason):
            frame_layout(spec)


class TestSync:
    """A stream starts unaligned: the first frame is only trusted with a look-ahead."""

    def test_the_first_frame_waits_for_its_successors_header(self) -> None:
        decoder = build_frame_decoder(three_bytes())
        assert decoder.feed(frame(1, 10, 11)) == []
        assert decoder.pending == 5
        assert decoder.feed(frame(2, 20, 21)) == [(1.0, 10.0, 11.0), (2.0, 20.0, 21.0)]

    def test_a_lone_first_frame_is_released_by_a_flush(self) -> None:
        decoder = build_frame_decoder(three_bytes())
        assert decoder.feed(frame(1, 10, 11)) == []
        assert decoder.flush() == [(1.0, 10.0, 11.0)]
        # Aligned from here on: the next complete frame comes out at once.
        assert decoder.feed(frame(2, 20, 21)) == [(2.0, 20.0, 21.0)]
        assert decoder.flush() == []

    def test_noise_before_the_first_frame_is_skipped_and_counted(self) -> None:
        decoder = build_frame_decoder(three_bytes())
        frames = decoder.feed(b"\x01\x02\x03" + frame(1, 10, 11) + frame(2, 20, 21))
        assert frames == [(1.0, 10.0, 11.0), (2.0, 20.0, 21.0)]
        assert decoder.skipped_bytes == 3

    def test_a_header_pattern_inside_a_frame_body_is_not_a_frame_start(self) -> None:
        # Joined mid-frame: ``AA 55 01`` is the tail of a frame whose body held the pattern.
        decoder = build_frame_decoder(three_bytes())
        assert decoder.feed(HEADER + b"\x01" + frame(5, 6, 7)) == []
        assert decoder.skipped_bytes == 3
        assert decoder.flush() == [(5.0, 6.0, 7.0)]

    @pytest.mark.parametrize("sizes", [[1], [2], [3], [7], [100]])
    def test_frames_survive_any_chunking(self, sizes: list[int]) -> None:
        stream = b"".join(frame(seq, seq * 2, seq * 3) for seq in range(1, 6))
        decoder = build_frame_decoder(three_bytes())
        frames = frames_of(decoder, stream, sizes)
        assert frames == [(float(s), float(s * 2), float(s * 3)) for s in range(1, 6)]
        assert decoder.skipped_bytes == 0 and decoder.frames == 5


class TestAlignedStream:
    """Once aligned, a frame at the expected boundary is taken without look-ahead."""

    def test_noise_between_frames_costs_only_the_noise(self) -> None:
        decoder = synced_decoder()
        stream = frame(1, 10, 11) + b"\x00\x00" + frame(2, 20, 21) + frame(3, 30, 31)
        assert decoder.feed(stream) == [(1.0, 10.0, 11.0), (2.0, 20.0, 21.0), (3.0, 30.0, 31.0)]
        assert decoder.skipped_bytes == 2

    def test_the_end_of_a_stream_drops_and_counts_its_remainder(self) -> None:
        decoder = synced_decoder()
        assert decoder.feed(frame(1, 10, 11) + frame(2, 20, 21)[:3]) == [(1.0, 10.0, 11.0)]
        assert decoder.pending == 3
        assert decoder.finish() == []
        assert decoder.pending == 0
        assert decoder.skipped_bytes == 3  # the three bytes of the unfinished frame

    def test_a_frame_aligned_loss_is_invisible_to_the_decoder(self) -> None:
        # Bytes lost upstream on frame boundaries: nothing to skip, the frames after it decode.
        stream = b"".join(frame(seq, seq, seq) for seq in range(40))
        decoder = synced_decoder()
        frames = decoder.feed(stream[:100] + stream[130:]) + decoder.flush()
        assert [int(f[0]) for f in frames] == [*range(0, 20), *range(26, 40)]
        assert decoder.skipped_bytes == 0

    def test_after_a_mid_frame_loss_one_frame_may_be_wrong_then_the_stream_resyncs(self) -> None:
        # Known limit of "header + fixed length" without a checksum: the frame that
        # straddles the loss is accepted with whatever bytes followed it.
        stream = b"".join(frame(seq, seq + 1, seq + 2) for seq in range(40))
        decoder = synced_decoder()
        frames = decoder.feed(stream[:102] + stream[130:]) + decoder.flush()
        assert frames[:20] == [(float(s), float(s + 1), float(s + 2)) for s in range(20)]
        # Frame 20's surviving header + frame 26's header + its first body byte.
        assert frames[20] == (170.0, 85.0, 26.0)
        assert frames[21:] == [(float(s), float(s + 1), float(s + 2)) for s in range(27, 40)]
        assert decoder.skipped_bytes == 2  # the rest of frame 26

    def test_a_long_stream_in_random_chunks_is_decoded_exactly(self) -> None:
        rng = random.Random(20261209)
        stream = b"".join(frame(seq, seq + 1, seq + 2) for seq in range(600))
        decoder = build_frame_decoder(three_bytes())
        frames: list[tuple[float, ...]] = []
        position = 0
        while position < len(stream):
            size = rng.randint(1, 9)
            frames += decoder.feed(stream[position : position + size])
            position += size
        frames += decoder.flush()
        expected = [
            (float(s & 0xFF), float((s + 1) & 0xFF), float((s + 2) & 0xFF)) for s in range(600)
        ]
        assert frames == expected
        assert decoder.skipped_bytes == 0 and decoder.bad_frames == 0


class TestHeaderlessAndLayouts:
    def test_a_headerless_stream_is_cut_into_fixed_blocks(self) -> None:
        decoder = build_frame_decoder(ParserSpec.binary(frame_length=4, field_format="HH"))
        stream = bytes([1, 0, 2, 0, 3, 0, 4, 0, 5, 0])
        assert decoder.feed(stream) == [(1.0, 2.0), (3.0, 4.0)]
        assert decoder.finish() == []
        assert decoder.skipped_bytes == 2  # the half frame at the end

    @pytest.mark.parametrize(("order", "expected"), [("<", 1.0), (">", 256.0)])
    def test_the_byte_order_decides(self, order: str, expected: float) -> None:
        decoder = build_frame_decoder(
            ParserSpec.binary(frame_length=2, field_format="H", byte_order=order)
        )
        assert decoder.feed(b"\x01\x00") == [(expected,)]

    def test_float_fields_keep_their_nan(self) -> None:
        decoder = build_frame_decoder(ParserSpec.binary(frame_length=4, field_format="f"))
        nan = math.nan
        frames = decoder.feed(struct.pack("<f", nan))
        assert len(frames) == 1 and len(frames[0]) == 1  # a NaN is a gap, never dropped
        assert math.isnan(frames[0][0])

    def test_an_infinite_float_field_is_a_gap(self) -> None:
        # ±inf would poison every minimum and maximum: never a sample.
        decoder = build_frame_decoder(ParserSpec.binary(frame_length=4, field_format="f"))
        frames = decoder.feed(
            struct.pack("<f", math.inf) + struct.pack("<f", -math.inf) + struct.pack("<f", 2.5)
        )
        assert math.isnan(frames[0][0]) and math.isnan(frames[1][0])
        assert frames[2] == (2.5,)

    def test_the_simulated_binary_device_decodes_into_three_series(self) -> None:
        # What ``sim://binary`` sends for seq = 1: len 8, seq 1, payload 1..8, xor.
        body = bytes([8, 1, *range(1, 9)])
        xor = 0
        for byte in body:
            xor ^= byte
        decoder = build_frame_decoder(
            ParserSpec.binary(
                frame_header_hex="AA 55",
                frame_length=13,
                field_format="BB8sB",
                field_names=("len", "seq", "xor"),
            )
        )
        assert decoder.layout.names == ("len", "seq", "xor")
        assert decoder.feed(HEADER + body + bytes([xor])) == []
        assert decoder.flush() == [(8.0, 1.0, float(xor))]

    def test_counters_buffer_and_sync_reset(self) -> None:
        decoder = build_frame_decoder(three_bytes())
        decoder.feed(b"\x99" + frame(1, 1, 1))
        decoder.flush()
        assert (decoder.frames, decoder.skipped_bytes) == (1, 1)
        decoder.reset()
        assert (decoder.frames, decoder.skipped_bytes, decoder.bad_frames, decoder.pending) == (
            0,
            0,
            0,
            0,
        )
        # Unaligned again: a lone frame is held back until a flush.
        assert decoder.feed(frame(2, 2, 2)) == []
        assert decoder.flush() == [(2.0, 2.0, 2.0)]
