"""Display-stage formatting tests: the pure record -> text layer (no Qt)."""

from __future__ import annotations

import re
from dataclasses import FrozenInstanceError

import pytest

from egt.tools.serial.domain.stream import Direction, RecordKind, StreamRecord
from egt.tools.serial.presentation.formatters import (
    TRUNCATED_MARKER,
    DisplayMode,
    FormatOptions,
    MixedFormatter,
    TextFormatter,
    create_formatter,
    format_direction,
    format_rate_bps,
    format_timestamp,
)

# 2023-11-14 22:13:20.123 in some local time zone - the offset never matters,
# only the wall-clock rendering.
FIXED_TS_NS = 1_700_000_000_123_000_000

TS_PATTERN = re.compile(r"^\[\d{2}:\d{2}:\d{2}\.123\]")


def record(
    data: bytes = b"hello",
    *,
    direction: Direction = Direction.RX,
    kind: RecordKind = RecordKind.DATA,
    text: str | None = None,
    ts_ns: int = FIXED_TS_NS,
    seq: int = 1,
    truncated: bool = False,
) -> StreamRecord:
    return StreamRecord(
        seq=seq,
        session_id="s1",
        direction=direction,
        timestamp_ns=ts_ns,
        kind=kind,
        data=data,
        text=text if text is not None else data.decode("utf-8", errors="replace"),
        truncated=truncated,
    )


class TestHelpers:
    def test_format_timestamp_renders_milliseconds(self) -> None:
        # %f would be .123000; the display contract is 3-digit milliseconds.
        assert re.fullmatch(r"\d{2}:\d{2}:\d{2}\.123", format_timestamp(FIXED_TS_NS))

    def test_format_timestamp_custom_format(self) -> None:
        assert re.fullmatch(r"\d{2}:\d{2}", format_timestamp(FIXED_TS_NS, "%M:%S"))

    def test_format_direction(self) -> None:
        assert format_direction(Direction.RX) == "RX"
        assert format_direction(Direction.TX) == "TX"
        assert format_direction(Direction.SYS) == "SYS"

    def test_format_rate_bps(self) -> None:
        assert format_rate_bps(0) == "0 B/s"
        assert format_rate_bps(12.4) == "12 B/s"
        assert format_rate_bps(2048) == "2.0 KB/s"
        assert format_rate_bps(2 * 1024 * 1024) == "2.0 MB/s"

    def test_format_options_is_frozen(self) -> None:
        options = FormatOptions()
        with pytest.raises(FrozenInstanceError):
            options.show_timestamp = False  # type: ignore[misc]

    def test_format_options_rejects_silly_row_width(self) -> None:
        with pytest.raises(ValueError):
            FormatOptions(bytes_per_row=0)


class TestTextFormatter:
    def test_line_with_timestamp_and_direction(self) -> None:
        lines = TextFormatter(FormatOptions()).format(record())
        assert len(lines) == 1
        assert TS_PATTERN.match(lines[0])
        assert lines[0].endswith("] RX hello")

    def test_direction_and_timestamp_can_be_turned_off(self) -> None:
        only_direction = TextFormatter(FormatOptions(show_timestamp=False)).format(record())
        assert only_direction == ["RX hello"]

        only_timestamp = TextFormatter(FormatOptions(show_direction=False)).format(record())
        assert TS_PATTERN.match(only_timestamp[0])
        assert only_timestamp[0].endswith("] hello")

        neither = TextFormatter(FormatOptions(show_timestamp=False, show_direction=False)).format(
            record()
        )
        assert neither == ["hello"]

    def test_multiline_text_produces_a_line_per_newline_piece(self) -> None:
        lines = TextFormatter(FormatOptions()).format(record(data=b"a\nb", text="a\nb"))
        assert len(lines) == 2
        assert lines[0].endswith("RX a")
        assert lines[1].endswith("RX b")

    def test_empty_record_renders_the_bare_prefix(self) -> None:
        lines = TextFormatter(FormatOptions()).format(record(data=b""))
        assert len(lines) == 1
        assert lines[0].endswith("RX")
        assert not lines[0].endswith("RX ")

    def test_chinese_text_is_kept(self) -> None:
        lines = TextFormatter(FormatOptions()).format(record(data="你好".encode(), text="你好"))
        assert lines[0].endswith("RX 你好")

    def test_control_characters_pass_through_unchanged(self) -> None:
        # safe_decode never raises; TEXT mode relies on it and keeps bytes as text.
        lines = TextFormatter(FormatOptions()).format(record(data=b"\x01\x02", text="\x01\x02"))
        assert lines[0].endswith("RX \x01\x02")

    def test_notice_renders_as_one_system_line(self) -> None:
        notice = record(kind=RecordKind.NOTICE, text="⚠ 出错了", direction=Direction.SYS)
        lines = TextFormatter(FormatOptions()).format(notice)
        assert len(lines) == 1
        assert lines[0].endswith("SYS ⚠ 出错了")


class TestHexFormatter:
    def test_rows_of_16_bytes_with_offsets(self) -> None:
        formatter = create_formatter(DisplayMode.HEX, FormatOptions())
        lines = formatter.format(record(data=bytes(range(20))))
        assert len(lines) == 3  # header + 2 rows
        assert lines[0].endswith("RX 20 字节")
        assert TS_PATTERN.match(lines[0])
        assert lines[1].startswith("00000000  00 01 02")
        assert lines[2].startswith("00000010  10 11 12 13")

    def test_bytes_per_row_is_configurable(self) -> None:
        formatter = create_formatter(DisplayMode.HEX, FormatOptions(bytes_per_row=8))
        lines = formatter.format(record(data=bytes(range(9))))
        assert lines[1].startswith("00000000")
        assert lines[2].startswith("00000008  08")

    def test_empty_data_renders_a_zero_byte_header(self) -> None:
        formatter = create_formatter(DisplayMode.HEX, FormatOptions())
        lines = formatter.format(record(data=b""))
        assert len(lines) == 1
        assert lines[0].endswith("RX 0 字节")

    def test_notice_renders_as_one_system_line(self) -> None:
        formatter = create_formatter(DisplayMode.HEX, FormatOptions())
        lines = formatter.format(
            record(kind=RecordKind.NOTICE, text="提示", direction=Direction.SYS)
        )
        assert lines[0].endswith("SYS 提示")

    def test_notice_renders_the_same_with_no_options(self) -> None:
        options = FormatOptions(show_timestamp=False, show_direction=False)
        formatter = create_formatter(DisplayMode.HEX, options)
        lines = formatter.format(record(kind=RecordKind.NOTICE, text="提示"))
        assert lines == ["提示"]


class TestMixedFormatter:
    def test_xxd_like_layout_with_ascii_column(self) -> None:
        formatter = MixedFormatter(FormatOptions(bytes_per_row=16))
        lines = formatter.format(record(data=b"AB\x00C"))
        assert len(lines) == 2
        assert TS_PATTERN.match(lines[0])
        assert lines[0].endswith("RX 4 字节")
        assert lines[1].startswith("00000000  41 42 00 43")
        assert lines[1].endswith("|AB.C|")

    def test_non_printable_bytes_become_dots(self) -> None:
        formatter = MixedFormatter(FormatOptions())
        lines = formatter.format(record(data=b"\x00\xffok"))
        assert lines[1].endswith("|..ok|")

    def test_long_payload_is_split_into_aligned_rows(self) -> None:
        formatter = MixedFormatter(FormatOptions(bytes_per_row=4))
        lines = formatter.format(record(data=b"012345678"))
        assert lines[1].startswith("00000000")
        assert lines[2].startswith("00000004")
        assert lines[3].startswith("00000008  38")
        assert lines[3].endswith("|8|")


class TestCreateFormatter:
    @pytest.mark.parametrize(
        ("mode", "type_name"),
        [
            (DisplayMode.TEXT, "TextFormatter"),
            (DisplayMode.HEX, "HexFormatter"),
            (DisplayMode.MIXED, "MixedFormatter"),
        ],
    )
    def test_returns_the_matching_formatter(self, mode: DisplayMode, type_name: str) -> None:
        assert type(create_formatter(mode, FormatOptions())).__name__ == type_name

    def test_unknown_mode_is_rejected(self) -> None:
        with pytest.raises(ValueError, match="unknown display mode"):
            create_formatter("nope", FormatOptions())  # type: ignore[arg-type]


class TestLineTerminators:
    """A LINE record carries its terminator; whether to show it is the view's call."""

    @pytest.mark.parametrize("terminator", [b"\n", b"\r\n", b"\r"])
    def test_text_view_drops_exactly_one_trailing_terminator(self, terminator: bytes) -> None:
        data = b"hello" + terminator
        lines = TextFormatter(FormatOptions(show_timestamp=False)).format(
            record(data=data, kind=RecordKind.LINE, text=data.decode())
        )
        assert lines == ["RX hello"]

    @pytest.mark.parametrize("mode", [DisplayMode.HEX, DisplayMode.MIXED])
    def test_hex_views_show_the_terminator_and_count_it(self, mode: DisplayMode) -> None:
        # \r\n vs \n vs \r is exactly what a serial user looks for in a hex view.
        data = b"hi\r\n"
        lines = create_formatter(mode, FormatOptions(show_timestamp=False)).format(
            record(data=data, kind=RecordKind.LINE, text=data.decode())
        )
        assert lines[0].endswith("RX 4 字节")
        assert "68 69 0D 0A" in lines[1]

    def test_data_record_with_trailing_newline_opens_no_empty_line(self) -> None:
        lines = TextFormatter(FormatOptions(show_timestamp=False)).format(
            record(data=b"a\nb\n", text="a\nb\n")
        )
        assert lines == ["RX a", "RX b"]  # no dangling bare "RX" line

    def test_data_record_keeps_its_inner_blank_lines(self) -> None:
        lines = TextFormatter(FormatOptions(show_timestamp=False)).format(
            record(data=b"a\n\nb", text="a\n\nb")
        )
        assert lines == ["RX a", "RX", "RX b"]


class TestTruncationMarker:
    """A forced split must never look like a natural record boundary."""

    @pytest.mark.parametrize("mode", list(DisplayMode))
    def test_every_mode_marks_a_truncated_record(self, mode: DisplayMode) -> None:
        cut = record(data=b"x" * 8, kind=RecordKind.DATA, truncated=True)
        lines = create_formatter(mode, FormatOptions(show_timestamp=False)).format(cut)
        assert sum(TRUNCATED_MARKER in line for line in lines) == 1

    def test_truncated_text_record_with_no_prefix_still_shows_the_marker(self) -> None:
        cut = record(data=b"x" * 8, truncated=True)
        lines = TextFormatter(FormatOptions(show_timestamp=False, show_direction=False)).format(
            cut
        )
        assert lines == ["x" * 8 + TRUNCATED_MARKER]

    @pytest.mark.parametrize("mode", list(DisplayMode))
    def test_normal_records_carry_no_marker(self, mode: DisplayMode) -> None:
        lines = create_formatter(mode, FormatOptions()).format(record())
        assert not any(TRUNCATED_MARKER in line for line in lines)
