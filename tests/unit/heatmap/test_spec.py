"""FrameSpec: a usable spec comes back unchanged, a broken one names the field, the dict
round trip is lossless, loading is lenient."""

from __future__ import annotations

import json

import pytest

from egt.tools.heatmap.domain.errors import FrameSpecError
from egt.tools.heatmap.domain.frame_decoder import frame_layout, parse_header_hex
from egt.tools.heatmap.domain.spec import (
    BYTE_ORDERS,
    CELL_FORMATS,
    MAX_CELL_OFFSET,
    MAX_CELLS,
    MAX_FRAME_BYTES,
    MAX_HEADER_BYTES,
    FrameSpec,
)


def layout(**fields: object) -> object:
    return frame_layout(FrameSpec(**fields))  # type: ignore[arg-type]


class TestLayout:
    """What a usable spec describes: checked values, exact offsets, room behind them."""

    def test_the_default_spec_is_a_headerless_8x8_grid_of_uint8(self) -> None:
        spec = FrameSpec()
        assert spec.validated() is spec
        made = frame_layout(spec)
        assert (made.header, made.rows, made.cols, made.cell_format) == (b"", 8, 8, "B")
        assert (made.cell_offset, made.cell_start, made.cell_bytes) == (0, 0, 64)
        assert made.frame_length == 64  # 0 = exactly what the frame must hold
        assert made.trailing_bytes == 0 and not made.is_float

    @pytest.mark.parametrize("cell_format", sorted(CELL_FORMATS))
    def test_every_cell_format_is_accepted_with_its_width(self, cell_format: str) -> None:
        made = layout(rows=3, cols=5, cell_format=cell_format)
        assert made.cell_bytes == 15 * CELL_FORMATS[cell_format][1]
        assert made.is_float == (cell_format == "f")

    @pytest.mark.parametrize("order", BYTE_ORDERS)
    def test_both_byte_orders_are_accepted(self, order: str) -> None:
        assert layout(byte_order=order).byte_order == order

    def test_offset_and_trailer_are_part_of_the_frame_but_not_of_the_values(self) -> None:
        # AA 55 | seq u8 | 2 x 2 uint8 | xor u8: as the simulated matrix device sends it.
        made = layout(header_hex="AA 55", rows=2, cols=2, cell_offset=1, frame_length=8)
        assert (made.header_length, made.cell_offset, made.cell_start) == (2, 1, 3)
        assert (made.cell_bytes, made.frame_length, made.trailing_bytes) == (4, 8, 1)

    def test_a_frame_exactly_as_long_as_needed_needs_no_length(self) -> None:
        explicit = layout(header_hex="AA 55", rows=2, cols=2, cell_offset=1, frame_length=7)
        assert explicit.frame_length == 7 and explicit.trailing_bytes == 0

    @pytest.mark.parametrize("text", ["AA 55", "aa55", "0xAA, 0x55", "aa_55", " Aa 55 "])
    def test_a_header_may_be_written_in_any_of_these_ways(self, text: str) -> None:
        assert parse_header_hex(text) == b"\xAA\x55"

    def test_a_blank_header_means_headerless(self) -> None:
        assert parse_header_hex("   ") == b""

    def test_the_largest_grid_and_the_longest_frame_are_accepted(self) -> None:
        grid = layout(rows=128, cols=128)  # MAX_CELLS values
        assert grid.cells == MAX_CELLS and grid.cell_bytes == MAX_CELLS
        longest = layout(rows=128, cols=128, cell_format="f")
        assert longest.frame_length == MAX_FRAME_BYTES
        # A frame of the maximum length that holds one value and nothing else.
        roomy = layout(rows=1, cols=1, frame_length=MAX_FRAME_BYTES)
        assert roomy.trailing_bytes == MAX_FRAME_BYTES - 1

    def test_the_largest_offset_is_accepted(self) -> None:
        made = layout(cell_offset=MAX_CELL_OFFSET)
        assert made.cell_start == MAX_CELL_OFFSET

    def test_a_header_of_the_maximum_length_is_accepted(self) -> None:
        made = layout(header_hex="00 01 02 03 04 05 06 07 08 09 0A 0B 0C 0D 0E 0F")
        assert made.header_length == MAX_HEADER_BYTES


class TestRejected:
    """A spec that cannot describe frames raises, and the sentence names the field."""

    @pytest.mark.parametrize("header", ["ABC", "G", "AA 5", "AA, 5", "AA 55 0"])
    def test_a_header_must_be_pairs_of_hex_digits(self, header: str) -> None:
        with pytest.raises(FrameSpecError, match="帧头"):
            layout(header_hex=header)

    def test_a_header_may_not_be_longer_than_sixteen_bytes(self) -> None:
        with pytest.raises(FrameSpecError, match="帧头过长"):
            layout(header_hex="00 01 02 03 04 05 06 07 08 09 0A 0B 0C 0D 0E 0F 10")

    def test_a_header_must_be_text(self) -> None:
        with pytest.raises(FrameSpecError, match="帧头"):
            layout(header_hex=b"AA 55")

    @pytest.mark.parametrize("value", [0, -1, True, 2.5, "8", None])
    @pytest.mark.parametrize("field", ["rows", "cols"])
    def test_a_dimension_is_a_positive_integer(self, field: str, value: object) -> None:
        with pytest.raises(FrameSpecError, match="行数|列数"):
            layout(**{field: value})

    def test_a_grid_may_not_hold_more_values_than_the_limit(self) -> None:
        with pytest.raises(FrameSpecError, match="128 × 128"):
            layout(rows=129, cols=128)
        with pytest.raises(FrameSpecError, match="129 × 129"):
            layout(rows=129, cols=129)

    @pytest.mark.parametrize("cell_format", ["d", "Q", "q", "B H", "", "<B", "x", "uint8", None])
    def test_the_cell_format_is_one_of_the_supported_codes(self, cell_format: object) -> None:
        with pytest.raises(FrameSpecError, match="数值类型"):
            layout(cell_format=cell_format)

    @pytest.mark.parametrize("order", ["=", "@", "little", "L", "", None])
    def test_the_byte_order_is_little_or_big_endian(self, order: object) -> None:
        with pytest.raises(FrameSpecError, match="字节序"):
            layout(byte_order=order)

    @pytest.mark.parametrize("offset", [-1, True, 1.5, "1", None])
    def test_the_offset_is_a_non_negative_integer(self, offset: object) -> None:
        with pytest.raises(FrameSpecError, match="跳过"):
            layout(cell_offset=offset)

    def test_the_offset_has_a_limit(self) -> None:
        with pytest.raises(FrameSpecError, match="跳过的字节数过多"):
            layout(cell_offset=MAX_CELL_OFFSET + 1)

    @pytest.mark.parametrize("length", [-1, True, 8.0, "8", None])
    def test_the_frame_length_is_a_non_negative_integer(self, length: object) -> None:
        with pytest.raises(FrameSpecError, match="帧长必须"):
            layout(frame_length=length)

    def test_a_frame_must_hold_its_header_offset_and_values(self) -> None:
        with pytest.raises(
            FrameSpecError, match=r"帧长小于 帧头 2 字节 \+ 跳过 1 字节 \+ 数值 4 字节：6"
        ):
            layout(header_hex="AA 55", rows=2, cols=2, cell_offset=1, frame_length=6)

    def test_a_frame_may_not_be_longer_than_the_limit(self) -> None:
        with pytest.raises(FrameSpecError, match="帧长过大"):
            layout(rows=1, cols=1, frame_length=MAX_FRAME_BYTES + 1)

    def test_replacing_makes_a_copy_and_leaves_the_original_alone(self) -> None:
        spec = FrameSpec()
        other = spec.replacing(rows=16)
        assert other is not spec and other.rows == 16 and spec.rows == FrameSpec().rows


class TestRoundTrip:
    """``to_dict`` -> ``from_dict`` gives an equal spec with JSON-safe values only."""

    @pytest.mark.parametrize(
        "spec",
        [
            FrameSpec(),
            FrameSpec(header_hex="aa55", rows=24, cols=32, cell_offset=1, frame_length=772),
            FrameSpec(rows=1, cols=1, cell_format="f", byte_order=">"),
            FrameSpec(rows=7, cols=1, cell_format="h", frame_length=14),
        ],
    )
    def test_every_field_survives_a_trip_through_json(self, spec: FrameSpec) -> None:
        data = json.loads(json.dumps(spec.to_dict()))
        assert FrameSpec.from_dict(data) == spec

    def test_the_dict_holds_every_field(self) -> None:
        assert sorted(FrameSpec().to_dict()) == [
            "byte_order",
            "cell_format",
            "cell_offset",
            "cols",
            "frame_length",
            "header_hex",
            "rows",
        ]


class TestFromDict:
    """A settings file must never keep the tool from starting: odd values fall back."""

    def test_a_missing_key_falls_back_to_the_default(self) -> None:
        assert FrameSpec.from_dict({}) == FrameSpec()
        assert FrameSpec.from_dict({"rows": 4}).rows == 4

    @pytest.mark.parametrize(
        ("key", "value"),
        [
            ("header_hex", 21),
            ("rows", "8"),
            ("rows", 0),
            ("cols", None),
            ("cell_format", 1),
            ("byte_order", "="),
            ("cell_offset", -1),
            ("cell_offset", True),
            ("frame_length", -5),
            ("frame_length", 1.5),
        ],
    )
    def test_a_value_of_the_wrong_shape_is_taken_as_absent(self, key: str, value: object) -> None:
        spec = FrameSpec.from_dict({key: value})
        assert getattr(spec, key) == getattr(FrameSpec(), key)

    def test_loading_does_not_judge_the_spec(self) -> None:
        # 200 x 200 cannot be a frame: the display finds out when it asks the service.
        assert FrameSpec.from_dict({"rows": 200, "cols": 200}).rows == 200
