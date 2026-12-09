"""Text line parsers: each kind, its gaps, and the promise that data never raises."""

from __future__ import annotations

import math
import re
import time
from datetime import datetime

import pytest

from egt.tools.plot.domain.errors import ParserSpecError
from egt.tools.plot.domain.parsing import (
    build_line_parser,
    capture_direction,
    is_received_line,
    key_values,
    leading_number,
    split_capture_prefix,
)
from egt.tools.plot.domain.spec import ParseKind, ParserSpec

#: The original pair pattern, kept here as the reference: the one-pass scan
#: replaced it because it is quadratic on a long run of name characters.
_BACKTRACKING_ORIGINAL = re.compile(
    r"(?P<key>[A-Za-z_][A-Za-z0-9_.\-]*)\s*[=:]\s*"
    r"(?P<value>[+-]?(?:\d+(?:\.\d*)?|\.\d+)(?:[eE][+-]?\d+)?)"
)


def parse_all(spec: ParserSpec, lines: list[str]) -> list[tuple[tuple[str, float], ...]]:
    parser = build_line_parser(spec)
    return [parser.parse(line).values for line in lines]


class TestLeadingNumber:
    @pytest.mark.parametrize(
        ("token", "expected"),
        [
            ("25.3", 25.3),
            (" 7 ", 7.0),
            ("-3", -3.0),
            ("+.5", 0.5),
            ("1e3", 1000.0),
            ("5.", 5.0),
            ("25.3C", 25.3),  # the unit after the number is dropped
            ("0x10", 0.0),  # only the decimal part at the start
        ],
    )
    def test_the_number_at_the_start_of_a_token(self, token: str, expected: float) -> None:
        assert leading_number(token) == expected

    @pytest.mark.parametrize(
        "token", ["", "v1", "C25.3", "nan", "inf", "--3", "e5", "1e999", "-1e999"]
    )
    def test_tokens_without_a_leading_number(self, token: str) -> None:
        assert leading_number(token) is None

    def test_an_overflowing_number_leaves_a_gap_in_its_column(self) -> None:
        parser = build_line_parser(ParserSpec(kind=ParseKind.DELIMITED, header=False))
        # Columns are numbered as they first carry a number: the third column is "ch2".
        assert parser.parse("1.5,1e999,2.5").values == (("ch1", 1.5), ("ch2", 2.5))

    def test_a_decimal_point_in_a_word_is_not_a_number(self) -> None:
        # "1.2.3" starts with a valid number (1.2): the tool reads the first one.
        assert leading_number("1.2.3") == 1.2


class TestCapturePrefix:
    def test_a_capture_line_yields_its_time_and_its_text(self) -> None:
        line = "[2026-12-09 01:39:46.123] RX T=25.3,H=61.2,N=1\n"
        stamp, rest = split_capture_prefix(line)
        expected = datetime(2026, 12, 9, 1, 39, 46).timestamp()
        assert stamp == int(expected) * 1_000_000_000 + 123_000_000
        assert rest == "T=25.3,H=61.2,N=1\n"

    def test_a_prefix_without_fraction_and_every_direction(self) -> None:
        for direction in ("RX", "TX", "SYS"):
            stamp, rest = split_capture_prefix(f"[2026-01-02 03:04:05] {direction} hello")
            assert stamp == int(datetime(2026, 1, 2, 3, 4, 5).timestamp()) * 1_000_000_000
            assert rest == "hello"

    @pytest.mark.parametrize(
        ("line", "direction", "received"),
        [
            ("[2026-12-09 01:39:46.123] RX T=25.3", "RX", True),
            ("[2026-12-09 01:39:46] TX ping\n", "TX", False),
            ("[2026-12-09 01:39:46] SYS 已关闭 sim://sensor", "SYS", False),
            ("T=25.3", None, True),
            ("[DBG] 25.3", None, True),
            ("[2026-13-09 01:39:46] RX x", None, True),  # a look-alike: no direction, still a line
        ],
    )
    def test_the_direction_of_a_capture_line(self, line, direction, received) -> None:
        # A capture log holds sent bytes and tool notices next to the data; a
        # source made of that log must show what its session showed live.
        assert capture_direction(line) == direction
        assert is_received_line(line) is received

    @pytest.mark.parametrize(
        "line",
        [
            "T=25.3",
            "[DBG] 25.3",
            "[12:34:56] 25.3",
            "[2026-13-09 01:39:46.123] RX x",  # month 13: not a timestamp
            "x [2026-12-09 01:39:46.123] RX y",  # not at the start
        ],
    )
    def test_anything_else_is_left_alone(self, line: str) -> None:
        assert split_capture_prefix(line) == (None, line)


class TestKeyValue:
    SPEC = ParserSpec(kind=ParseKind.KEY_VALUE)

    def test_pairs_become_series_named_by_their_key(self) -> None:
        parser = build_line_parser(self.SPEC)
        result = parser.parse("T=25.3,H=61.2,N=7")
        assert result.values == (("T", 25.3), ("H", 61.2), ("N", 7.0))
        assert not result.is_header and not result.is_empty
        assert parser.names == ("T", "H", "N")

    def test_a_colon_and_signs_and_exponents_are_numbers_too(self) -> None:
        assert parse_all(self.SPEC, ["temp: -3.5 hum=+2.5e1"]) == [(("temp", -3.5), ("hum", 25.0))]

    def test_digits_do_not_make_a_key(self) -> None:
        assert key_values("12:34:56.789 25.3") == {}
        assert key_values("1=2") == {}

    def test_a_repeated_key_keeps_its_place_and_takes_the_last_value(self) -> None:
        assert key_values("a=1 b=2 a=3") == {"a": 3.0, "b": 2.0}

    def test_a_line_without_pairs_is_empty_and_names_do_not_shrink(self) -> None:
        parser = build_line_parser(self.SPEC)
        parser.parse("a=1")
        assert parser.parse("nothing here").is_empty
        assert parser.parse("").is_empty
        assert parser.names == ("a",)

    def test_a_unit_after_the_value_is_ignored(self) -> None:
        assert key_values("t=12ms v=3.3V") == {"t": 12.0, "v": 3.3}

    def test_a_value_too_large_for_a_float_is_not_a_sample(self) -> None:
        assert key_values("x=1e999,y=2") == {"y": 2.0}


class TestLineCost:
    """Parsing a line takes time proportional to its length, whatever it holds.

    A port may print one line of hex or base64 tens of KiB long; a parser that
    retried every character of it would stall the plot worker for seconds.
    """

    @pytest.mark.parametrize(
        "spec",
        [
            ParserSpec(kind=ParseKind.KEY_VALUE),
            ParserSpec(kind=ParseKind.AUTO),
            ParserSpec(kind=ParseKind.DELIMITED),
        ],
        ids=["key_value", "auto", "delimited"],
    )
    @pytest.mark.parametrize("line", ["a" * 65536, "1a2b3c4d" * 8192, "a " * 32768])
    def test_a_long_line_without_a_pair_is_parsed_at_once(
        self, spec: ParserSpec, line: str
    ) -> None:
        parser = build_line_parser(spec)
        started = time.perf_counter()
        result = parser.parse(line)  # the quadratic original took ~27 s for the first line
        elapsed = time.perf_counter() - started
        # What the line yields is the kind's business (the column kinds read a
        # leading "1"); here only the cost matters.
        assert all(math.isfinite(value) for _, value in result.values)
        assert elapsed < 0.1, f"{len(line)} characters took {elapsed * 1000:.1f} ms"

    def test_pairs_after_a_long_run_are_still_found(self) -> None:
        parser = build_line_parser(ParserSpec(kind=ParseKind.KEY_VALUE))
        result = parser.parse("deadbeef" * 4096 + " T=25.3")
        assert result.values == (("T", 25.3),)

    @pytest.mark.parametrize(
        "spec",
        [ParserSpec(kind=ParseKind.AUTO), ParserSpec(kind=ParseKind.DELIMITED)],
        ids=["auto", "delimited"],
    )
    def test_a_wide_line_is_numbered_in_time_proportional_to_its_columns(self, spec) -> None:
        # Every column is named the first time it carries a number. Walking the
        # list of names again for each new one made a line of n columns cost n
        # squared (8 000 columns: 0.4 s per line, under the service's lock).
        parser = build_line_parser(spec)
        count = 16_000
        line = " ".join(str(index % 10) for index in range(count))  # 32 KiB, one number per column
        started = time.perf_counter()
        result = parser.parse(line)
        elapsed = time.perf_counter() - started
        assert len(result.values) == count
        assert result.values[-1] == (f"ch{count}", float((count - 1) % 10))
        assert elapsed < 0.1, f"{count} columns took {elapsed * 1000:.1f} ms"

    @pytest.mark.parametrize(
        "line",
        [
            "a=1",  # the shortest pair
            "a = 1",  # spaces around the separator
            "ab.cd-ef_1: 2",  # every name character
            "x1 =abc,y=2",  # a key whose value is not a number
            "a=b=3",  # the first key has no value: the second one has
            "12:34:56.789 25.3",  # a time is not three pairs
            "key=1key=2",  # two pairs without a separator between them
            "a\t=\t1",  # tabs around the separator
        ],
    )
    def test_pairs_are_found_by_the_one_pass_scan_exactly_as_before(self, line: str) -> None:
        expected = {
            match.group("key"): float(match.group("value"))
            for match in _BACKTRACKING_ORIGINAL.finditer(line)
        }
        assert key_values(line) == expected, line


class TestDelimited:
    def test_csv_with_a_detected_header_names_the_columns(self) -> None:
        parser = build_line_parser(ParserSpec(kind=ParseKind.DELIMITED))
        header = parser.parse("temp, hum, n")
        assert header.is_header and header.values == ()
        assert parser.parse("25.3,61.2,1").values == (("temp", 25.3), ("hum", 61.2), ("n", 1.0))
        assert parser.names == ("temp", "hum", "n")

    def test_csv_without_a_header_numbers_the_columns(self) -> None:
        parser = build_line_parser(ParserSpec(kind=ParseKind.DELIMITED))
        assert parser.parse("25.3,61.2,1").values == (("ch1", 25.3), ("ch2", 61.2), ("ch3", 1.0))
        assert parser.parse("26.0,60.0,2").values == (("ch1", 26.0), ("ch2", 60.0), ("ch3", 2.0))

    def test_a_text_prefix_leaves_its_columns_empty(self) -> None:
        parser = build_line_parser(ParserSpec(kind=ParseKind.DELIMITED))
        first = parser.parse("[DBG] 25.3 61.2")
        assert first.values == (("ch1", 25.3), ("ch2", 61.2))
        again = parser.parse("[INFO] 26.0 62.0")
        assert again.values == (("ch1", 26.0), ("ch2", 62.0))

    def test_column_names_follow_positions_when_a_prefix_comes_and_goes(self) -> None:
        # Positions decide: a dropped prefix shifts the numbers one column left.
        parser = build_line_parser(ParserSpec(kind=ParseKind.DELIMITED, header=False))
        parser.parse("25.3 61.2")
        assert parser.parse("61.2").values == (("ch1", 61.2),)

    def test_a_unit_in_a_column_still_yields_its_number(self) -> None:
        parser = build_line_parser(ParserSpec(kind=ParseKind.DELIMITED, header=False))
        assert parser.parse("25.3C 50%").values == (("ch1", 25.3), ("ch2", 50.0))

    def test_a_non_numeric_column_is_a_gap_not_an_error(self) -> None:
        parser = build_line_parser(ParserSpec(kind=ParseKind.DELIMITED, delimiter=","))
        parser.parse("a,b,c")
        assert parser.parse("1,skip,3").values == (("a", 1.0), ("c", 3.0))
        assert parser.parse("x,y,z").is_empty

    def test_an_explicit_header_is_taken_even_when_it_holds_numbers(self) -> None:
        parser = build_line_parser(ParserSpec(kind=ParseKind.DELIMITED, header=True))
        assert parser.parse("1,2").is_header
        assert parser.parse("3,4").values == (("1", 3.0), ("2", 4.0))

    def test_header_false_never_takes_a_header(self) -> None:
        parser = build_line_parser(ParserSpec(kind=ParseKind.DELIMITED, header=False))
        assert parser.parse("temp hum").is_empty
        assert parser.parse("25.3 61.2").values == (("ch1", 25.3), ("ch2", 61.2))

    def test_blank_header_cells_and_extra_columns_get_fallback_names(self) -> None:
        parser = build_line_parser(ParserSpec(kind=ParseKind.DELIMITED, delimiter=","))
        parser.parse("a,,c")
        assert parser.parse("1,2,3,4").values == (
            ("a", 1.0),
            ("col2", 2.0),
            ("c", 3.0),
            ("col4", 4.0),
        )

    def test_a_tab_delimiter_keeps_empty_columns_in_place(self) -> None:
        parser = build_line_parser(ParserSpec(kind=ParseKind.DELIMITED, delimiter="\t"))
        parser.parse("a\tb\tc")
        assert parser.parse("1\t\t3").values == (("a", 1.0), ("c", 3.0))

    def test_auto_delimiter_uses_commas_only_when_the_line_has_one(self) -> None:
        parser = build_line_parser(ParserSpec(kind=ParseKind.DELIMITED))
        assert parser.parse("1 2 3").values == (("ch1", 1.0), ("ch2", 2.0), ("ch3", 3.0))
        assert parser.parse("4, 5").values == (("ch1", 4.0), ("ch2", 5.0))

    def test_a_literal_delimiter(self) -> None:
        parser = build_line_parser(ParserSpec(kind=ParseKind.DELIMITED, delimiter=";"))
        assert parser.parse("1;2").values == (("ch1", 1.0), ("ch2", 2.0))

    def test_blank_lines_are_skipped_before_the_header_decision(self) -> None:
        parser = build_line_parser(ParserSpec(kind=ParseKind.DELIMITED))
        assert parser.parse("   ").is_empty
        assert parser.parse("temp,hum").is_header  # still the first real line

    def test_the_space_delimiter_splits_on_runs_of_whitespace(self) -> None:
        # Padded numbers keep their column: output lined up with ``%5.1f`` is
        # read right only when a run of spaces is one separator. An exact split
        # counted the padding as empty columns, and a number that grew a digit
        # slid into the next series (three such lines opened seven series).
        parser = build_line_parser(ParserSpec(kind=ParseKind.DELIMITED, delimiter=" "))
        assert parser.parse("  25.3   61.2    7").values == (
            ("ch1", 25.3),
            ("ch2", 61.2),
            ("ch3", 7.0),
        )
        assert parser.parse(" 125.3  161.2   17").values == (
            ("ch1", 125.3),
            ("ch2", 161.2),
            ("ch3", 17.0),
        )
        assert parser.parse("1025.3 1161.2  117").values == (
            ("ch1", 1025.3),
            ("ch2", 1161.2),
            ("ch3", 117.0),
        )
        assert parser.names == ("ch1", "ch2", "ch3")
        assert parser.parse("1   2 3").values == (("ch1", 1.0), ("ch2", 2.0), ("ch3", 3.0))

    def test_the_tab_delimiter_stays_exact(self) -> None:
        # Only the single space means "runs of whitespace": a tab is literal, so
        # an empty column keeps its place (the names are numbered in order of
        # first use; which position they belong to is what matters here).
        parser = build_line_parser(ParserSpec(kind=ParseKind.DELIMITED, delimiter="\t"))
        assert parser.parse("1\t\t3").values == (("ch1", 1.0), ("ch2", 3.0))
        assert parser.parse("4\t5\t6").values == (("ch1", 4.0), ("ch3", 5.0), ("ch2", 6.0))


class TestRegex:
    def test_every_named_group_that_matched_is_a_series(self) -> None:
        spec = ParserSpec(
            kind=ParseKind.REGEX, pattern=r"\[(?P<ms>\d+)\] t=(?P<t>[\d.]+) h=(?P<h>\d+)"
        )
        parser = build_line_parser(spec)
        assert parser.names == ("ms", "t", "h")
        assert parser.parse("[120] t=25.5 h=61").values == (("ms", 120.0), ("t", 25.5), ("h", 61.0))

    def test_an_optional_group_that_did_not_match_is_a_gap(self) -> None:
        spec = ParserSpec(kind=ParseKind.REGEX, pattern=r"t=(?P<t>\d+)(?: v=(?P<v>\d+))?")
        parser = build_line_parser(spec)
        assert parser.parse("t=1 v=2").values == (("t", 1.0), ("v", 2.0))
        assert parser.parse("t=3").values == (("t", 3.0),)

    def test_a_group_whose_text_is_not_a_number_is_skipped(self) -> None:
        spec = ParserSpec(kind=ParseKind.REGEX, pattern=r"(?P<a>\S+) (?P<b>\d+)")
        assert build_line_parser(spec).parse("abc 12").values == (("b", 12.0),)

    def test_a_line_that_does_not_match_is_empty(self) -> None:
        spec = ParserSpec(kind=ParseKind.REGEX, pattern=r"(?P<a>\d+)")
        assert build_line_parser(spec).parse("none").is_empty

    def test_the_spec_is_checked_when_the_parser_is_built(self) -> None:
        with pytest.raises(ParserSpecError):
            build_line_parser(ParserSpec(kind=ParseKind.REGEX, pattern="("))


class TestAuto:
    SPEC = ParserSpec(kind=ParseKind.AUTO)

    def test_key_value_lines_are_read_as_pairs(self) -> None:
        assert parse_all(self.SPEC, ["T=25.3,H=61.2,N=7"]) == [
            (("T", 25.3), ("H", 61.2), ("N", 7.0))
        ]

    def test_number_lines_are_read_as_columns(self) -> None:
        assert parse_all(self.SPEC, ["25.3,61.2", "26.0,60.0"]) == [
            (("ch1", 25.3), ("ch2", 61.2)),
            (("ch1", 26.0), ("ch2", 60.0)),
        ]

    def test_a_csv_header_is_detected_on_the_first_number_line_kind(self) -> None:
        parser = build_line_parser(self.SPEC)
        assert parser.parse("temp,hum").is_header
        assert parser.parse("25.3,61.2").values == (("temp", 25.3), ("hum", 61.2))

    def test_names_of_both_branches_are_reported_in_order(self) -> None:
        parser = build_line_parser(self.SPEC)
        parser.parse("T=1")
        parser.parse("1 2")
        assert parser.names == ("T", "ch1", "ch2")


class TestNeverRaisesOnData:
    """Any line, any text kind: the answer is a LineResult, never an exception."""

    @pytest.mark.parametrize(
        "spec",
        [
            ParserSpec(kind=ParseKind.AUTO),
            ParserSpec(kind=ParseKind.DELIMITED),
            ParserSpec(kind=ParseKind.KEY_VALUE),
            ParserSpec(kind=ParseKind.REGEX, pattern=r"(?P<a>\d+)?(?P<b>.*)"),
        ],
        ids=["auto", "delimited", "key_value", "regex"],
    )
    @pytest.mark.parametrize(
        "line",
        ["", " ", "\x00", "é中文", "-" * 5000, "1,,,", ",,,", "=1", "a=", "a=:b", "[", "\t\t"],
    )
    def test_odd_lines_are_empty_or_partial_results(self, spec: ParserSpec, line: str) -> None:
        result = build_line_parser(spec).parse(line)
        assert all(isinstance(v, float) for _, v in result.values)


def test_the_binary_kind_is_not_a_line_parser() -> None:
    with pytest.raises(ParserSpecError):
        build_line_parser(ParserSpec.binary(frame_length=2, field_format="H"))
