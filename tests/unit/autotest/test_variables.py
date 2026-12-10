"""Saving reply values, substituting them, and the numeric/condition checks."""

from __future__ import annotations

import re

import pytest

from egt.tools.autotest.domain.plan import Condition, SaveSpec, parse_plan
from egt.tools.autotest.domain.variables import (
    SavedValue,
    ValueFormatError,
    VariableLookupError,
    check_assertions,
    condition_holds,
    extract_value,
    substitute_hex,
    substitute_text,
)


def _save_hex(offset: int = 2, length: int = 2, fmt: str | None = None) -> SaveSpec:
    return SaveSpec(name="v", hex_offset=offset, hex_length=length, integer_format=fmt)


class TestExtract:
    def test_hex_slice_keeps_raw_bytes_and_number(self) -> None:
        value = extract_value(_save_hex(2, 2, "u16be"), b"\x01\x03\x00\x64\x00", "utf-8")
        assert value.raw == b"\x00\x64"
        assert value.text == "00 64"
        assert value.number == 100

    def test_signed_and_little_endian(self) -> None:
        assert extract_value(_save_hex(0, 2, "s16be"), b"\xff\x9c", "utf-8").number == -100
        assert extract_value(_save_hex(0, 2, "u16le"), b"\x64\x00", "utf-8").number == 100

    def test_regex_group_and_decimal_number(self) -> None:
        save = SaveSpec(name="v", regex=re.compile(r"VER=(\d+)"))
        value = extract_value(save, b"VER=123\r\n", "utf-8")
        assert value.text == "123" and value.raw is None

    def test_regex_with_integer_format_parses_decimal(self) -> None:
        save = SaveSpec(name="v", regex=re.compile(r"(\d+)"), integer_format="u16be")
        assert extract_value(save, b"42", "utf-8").number == 42

    def test_a_short_reply_fails_the_slice(self) -> None:
        with pytest.raises(ValueFormatError, match="取不到"):
            extract_value(_save_hex(3, 4), b"\x01\x02", "utf-8")

    def test_a_missing_regex_match_fails(self) -> None:
        save = SaveSpec(name="v", regex=re.compile(r"OK=(\d+)"))
        with pytest.raises(ValueFormatError, match="没有匹配"):
            extract_value(save, b"nope", "utf-8")


class TestSubstitution:
    def test_text_replaces_every_placeholder(self) -> None:
        variables = {"a": SavedValue("10"), "b": SavedValue("20")}
        assert substitute_text("x={{a}}, y={{ b }}", variables) == "x=10, y=20"

    def test_hex_uses_the_raw_bytes(self) -> None:
        variables = {"v": SavedValue("00 64", raw=b"\x00\x64")}
        assert substitute_hex("01 06 {{v}}", variables) == "01 06 00 64"

    def test_hex_refuses_a_text_only_variable(self) -> None:
        with pytest.raises(VariableLookupError, match="没有原始字节"):
            substitute_hex("01 {{v}}", {"v": SavedValue("abc")})

    def test_a_missing_variable_is_an_error(self) -> None:
        with pytest.raises(VariableLookupError, match="还没有值"):
            substitute_text("{{ghost}}", {})


class TestChecks:
    def test_assertions_pass_inside_the_range(self) -> None:
        check_assertions(_save_hex(fmt="u16be"), SavedValue("100", number=100), 10, 200, None)

    @pytest.mark.parametrize(
        ("minimum", "maximum", "equals", "fragment"),
        [
            (200, None, None, "< min"),
            (None, 50, None, "> max"),
            (None, None, 101, "!="),
        ],
    )
    def test_assertions_fail_outside(self, minimum, maximum, equals, fragment) -> None:
        with pytest.raises(ValueFormatError, match=fragment):
            check_assertions(
                _save_hex(fmt="u16be"), SavedValue("100", number=100), minimum, maximum, equals
            )

    def test_assertions_need_a_number(self) -> None:
        with pytest.raises(ValueFormatError, match="没有数值"):
            check_assertions(_save_hex(), SavedValue("aa bb"), 1, 2, None)

    def test_conditions_numeric_textual_and_existence(self) -> None:
        variables = {"n": SavedValue("100", number=100), "t": SavedValue("OK")}
        assert condition_holds(Condition("n", ">=", 100), variables) is True
        assert condition_holds(Condition("n", "<", 50), variables) is False
        assert condition_holds(Condition("t", "==", "OK"), variables) is True
        assert condition_holds(Condition("t", "!=", "NO"), variables) is True
        assert condition_holds(Condition("ghost", "exists"), variables) is False
        assert condition_holds(Condition("ghost", "not_exists"), variables) is True

    def test_a_missing_variable_is_an_error_for_value_conditions(self) -> None:
        with pytest.raises(VariableLookupError):
            condition_holds(Condition("ghost", "==", 1), {})

    def test_a_textual_variable_cannot_use_numeric_ops(self) -> None:
        with pytest.raises(ValueFormatError, match="没有数值"):
            condition_holds(Condition("t", ">", 1), {"t": SavedValue("OK")})


def test_a_plan_needs_the_variable_before_using_it() -> None:
    from egt.tools.autotest.domain.errors import PlanError

    with pytest.raises(PlanError, match="未定义"):
        parse_plan('{"steps": [{"send": "{{late}}"}]}')
