"""Shared-kernel codec tests: hex parsing/formatting and never-failing decoding."""

from __future__ import annotations

import pytest

from egt.shared.codecs import HexFormatError, format_hex, parse_hex, safe_decode


class TestParseHex:
    def test_plain_pairs(self) -> None:
        assert parse_hex("01A0FF") == b"\x01\xa0\xff"

    def test_separators_and_prefixes_are_tolerated(self) -> None:
        assert parse_hex("0x01 0xa0, FF;ab:cd-ef") == b"\x01\xa0\xff\xab\xcd\xef"

    def test_whitespace_and_empty_input_give_no_bytes(self) -> None:
        assert parse_hex("") == b""
        assert parse_hex("  \t\n , ; ") == b""

    @pytest.mark.parametrize("text", ["0", "ABC", "01 2", "0x1"])
    def test_odd_digit_count_is_rejected(self, text: str) -> None:
        with pytest.raises(HexFormatError, match="odd"):
            parse_hex(text)

    @pytest.mark.parametrize("text", ["GG", "01 ZZ", "0x0G"])
    def test_non_hex_characters_are_rejected_and_named(self, text: str) -> None:
        with pytest.raises(HexFormatError, match="invalid hex character"):
            parse_hex(text)


class TestFormatHex:
    def test_default_is_uppercase_space_separated(self) -> None:
        assert format_hex(b"\x01\xa0\xff") == "01 A0 FF"

    def test_lowercase_and_no_separator(self) -> None:
        assert format_hex(b"\x01\xa0", sep="", upper=False) == "01a0"

    def test_empty(self) -> None:
        assert format_hex(b"") == ""


class TestSafeDecode:
    def test_valid_utf8(self) -> None:
        assert safe_decode("温度 25°C\n".encode(), "utf-8") == "温度 25°C\n"

    def test_undecodable_bytes_become_replacement_characters(self) -> None:
        assert safe_decode(b"ab\xff\xfe", "ascii") == "ab\ufffd\ufffd"

    def test_unknown_encoding_falls_back_to_utf8(self) -> None:
        assert safe_decode(b"ok", "no-such-codec") == "ok"
