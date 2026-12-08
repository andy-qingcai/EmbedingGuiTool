"""Serial-domain codec tests: line endings and text encoding for sending."""

from __future__ import annotations

import pytest

from egt.tools.serial.domain.codecs import LineEnding, encode_text
from egt.tools.serial.domain.errors import ConfigError


class TestLineEnding:
    @pytest.mark.parametrize(
        ("ending", "suffix"),
        [
            (LineEnding.NONE, b""),
            (LineEnding.LF, b"\n"),
            (LineEnding.CRLF, b"\r\n"),
            (LineEnding.CR, b"\r"),
        ],
    )
    def test_suffix_bytes(self, ending: LineEnding, suffix: bytes) -> None:
        assert ending.bytes == suffix

    def test_accepts_raw_values(self) -> None:
        assert LineEnding("crlf").bytes == b"\r\n"


class TestEncodeText:
    def test_utf8_with_crlf(self) -> None:
        assert encode_text("AT+RST", "utf-8", LineEnding.CRLF) == b"AT+RST\r\n"

    def test_gbk_encoding(self) -> None:
        assert encode_text("温度", "gbk", LineEnding.LF) == "\u6e29\u5ea6".encode("gbk") + b"\n"

    def test_ascii_replaces_unencodable_characters(self) -> None:
        assert encode_text("a\u6e29b", "ascii") == b"a?b"

    def test_empty_text_yields_only_the_line_ending(self) -> None:
        assert encode_text("", "utf-8", LineEnding.CRLF) == b"\r\n"

    def test_unknown_encoding_is_rejected(self) -> None:
        with pytest.raises(ConfigError, match="no-such-codec"):
            encode_text("x", "no-such-codec")
