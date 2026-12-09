"""Cells: every value type decodes in stream order, either byte order, with NaN for a value the
device did not supply; the range ignores them."""

from __future__ import annotations

import math
import struct
from array import array

import pytest

from egt.tools.heatmap.domain.cells import NATIVE_BYTE_ORDER, cell_range, decode_cells
from egt.tools.heatmap.domain.errors import StoreError
from egt.tools.heatmap.domain.frame_decoder import frame_layout
from egt.tools.heatmap.domain.spec import CELL_FORMATS, FrameSpec

NAN = math.nan


def layout(cell_format: str, count: int, *, byte_order: str = "<") -> object:
    return frame_layout(
        FrameSpec(rows=1, cols=count, cell_format=cell_format, byte_order=byte_order)
    )


class TestDecode:
    @pytest.mark.parametrize(
        ("cell_format", "raw", "expected"),
        [
            ("B", b"\x00\xff\x7f", [0.0, 255.0, 127.0]),
            ("b", b"\x00\xff\x80\x7f", [0.0, -1.0, -128.0, 127.0]),
            ("H", b"\x01\x00\xff\xff", [1.0, 65535.0]),
            ("h", b"\xff\xff\x00\x80", [-1.0, -32768.0]),
            ("I", b"\xff\xff\xff\xff\x01\x00\x00\x00", [4294967295.0, 1.0]),
            ("i", b"\x00\x00\x00\x80\xff\xff\xff\x7f", [-2147483648.0, 2147483647.0]),
            ("f", struct.pack("<fff", 1.5, -2.25, 1e30), [1.5, -2.25, 1e30]),
        ],
    )
    def test_every_cell_type_decodes_little_endian_in_stream_order(
        self, cell_format: str, raw: bytes, expected: list[float]
    ) -> None:
        made = layout(cell_format, len(expected))
        values = decode_cells(raw, made)  # type: ignore[arg-type]
        assert values == pytest.approx(array("d", expected))  # a float32 keeps 7 digits
        assert values.typecode == "d"

    @pytest.mark.parametrize(
        ("cell_format", "raw", "expected"),
        [
            ("H", b"\x00\x01\xff\xff", [1.0, 65535.0]),
            ("h", b"\xff\xff\x80\x00", [-1.0, -32768.0]),
            ("I", b"\x00\x00\x00\x01", [1.0]),
            ("i", b"\x80\x00\x00\x00", [-2147483648.0]),
            ("f", struct.pack(">ff", 0.5, -4.0), [0.5, -4.0]),
        ],
    )
    def test_big_endian_values_are_swapped(
        self, cell_format: str, raw: bytes, expected: list[float]
    ) -> None:
        made = layout(cell_format, len(expected), byte_order=">")
        assert decode_cells(raw, made) == array("d", expected)  # type: ignore[arg-type]

    def test_the_native_order_is_one_of_the_two(self) -> None:
        assert NATIVE_BYTE_ORDER in ("<", ">")

    def test_one_byte_values_need_no_swap(self) -> None:
        # The decoder gives back the bytes as they are; a swap would only matter for wider values.
        little = decode_cells(b"\x01\x02", layout("B", 2))  # type: ignore[arg-type]
        big = decode_cells(b"\x01\x02", layout("B", 2, byte_order=">"))  # type: ignore[arg-type]
        assert little == big == array("d", [1.0, 2.0])

    def test_a_nan_stays_and_an_infinity_becomes_one(self) -> None:
        raw = struct.pack("<ffff", 1.5, NAN, math.inf, -math.inf)
        values = decode_cells(raw, layout("f", 4))  # type: ignore[arg-type]
        assert values[0] == 1.5
        assert all(value != value for value in values[1:])

    def test_integer_values_are_never_nan_or_infinite(self) -> None:
        for cell_format in ("B", "b", "H", "h", "I", "i"):
            size = CELL_FORMATS[cell_format][1]
            values = decode_cells(b"\xff" * (size * 3), layout(cell_format, 3))  # type: ignore[arg-type]
            assert all(math.isfinite(value) for value in values)

    def test_a_grid_keeps_its_row_major_order(self) -> None:
        made = frame_layout(FrameSpec(rows=2, cols=3))
        values = decode_cells(bytes(range(1, 7)), made)
        assert list(values) == [1.0, 2.0, 3.0, 4.0, 5.0, 6.0]  # row 0, then row 1

    @pytest.mark.parametrize("raw", [b"", b"\x01", b"\x01\x02\x03", b"\x01\x02\x03\x04\x05"])
    def test_anything_but_exactly_one_frame_of_values_is_a_contract_violation(
        self, raw: bytes
    ) -> None:
        with pytest.raises(StoreError, match="一帧应有 4 字节"):
            decode_cells(raw, frame_layout(FrameSpec(rows=2, cols=2)))


class TestRange:
    def test_the_smallest_and_the_largest_value(self) -> None:
        assert cell_range(array("d", [3.0, -1.0, 7.5, 0.0])) == (-1.0, 7.5)

    def test_one_value_is_both(self) -> None:
        assert cell_range([4.0]) == (4.0, 4.0)

    def test_a_nan_is_left_out(self) -> None:
        assert cell_range([NAN, 2.0, NAN, 9.0]) == (2.0, 9.0)

    def test_no_finite_value_means_no_range(self) -> None:
        assert cell_range([]) is None
        assert cell_range([NAN, NAN]) is None
        assert cell_range([math.inf, -math.inf, 5.0]) == (5.0, 5.0)

    def test_uint32_values_survive_as_exact_floats(self) -> None:
        values = decode_cells(b"\xff\xff\xff\xff", layout("I", 1))  # type: ignore[arg-type]
        assert cell_range(values) == (4294967295.0, 4294967295.0)
