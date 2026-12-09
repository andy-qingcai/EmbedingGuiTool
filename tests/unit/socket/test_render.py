"""Rendering tests: text/hex/mixed lines, timestamps and the bounded buffer."""

from __future__ import annotations

import re

from egt.tools.socket.application.dtos import Direction, NetMessage
from egt.tools.socket.presentation.render import (
    DisplayFormat,
    MessageBuffer,
    format_message,
    format_timestamp,
)

TS = 1_700_000_000_123_456_789


def message(direction: Direction = Direction.RX, data: bytes = b"hi") -> NetMessage:
    return NetMessage(direction, TS, data)


class TestFormatting:
    def test_text_mode_renders_decoded_text(self) -> None:
        line = format_message(message(), DisplayFormat.TEXT, show_timestamp=False)
        assert line == "RX  hi"

    def test_hex_mode_renders_hex_pairs(self) -> None:
        line = format_message(
            message(data=b"\x01\xa0\xff"), DisplayFormat.HEX, show_timestamp=False
        )
        assert line == "RX  01 A0 FF"

    def test_mixed_mode_shows_both(self) -> None:
        line = format_message(message(data=b"AB"), DisplayFormat.MIXED, show_timestamp=False)
        assert "AB" in line and "41 42" in line

    def test_timestamp_prefix_can_be_switched_off(self) -> None:
        with_timestamp = format_message(message(), DisplayFormat.TEXT, show_timestamp=True)
        assert re.match(r"^\[\d\d:\d\d:\d\d\.\d{3}\] RX  hi$", with_timestamp)
        assert "[" not in format_message(message(), show_timestamp=False)

    def test_system_notices_ignore_the_display_format(self) -> None:
        notice = NetMessage.system("已连接", TS)
        line = format_message(notice, DisplayFormat.HEX, show_timestamp=False)
        assert line == "SYS 已连接"

    def test_timestamp_has_millisecond_precision(self) -> None:
        assert re.fullmatch(r"\d\d:\d\d:\d\d\.123", format_timestamp(TS))

    def test_undecodable_bytes_are_replaced_not_raised(self) -> None:
        line = format_message(message(data=b"\xff"), DisplayFormat.TEXT, show_timestamp=False)
        assert "\ufffd" in line


class TestMessageBuffer:
    def test_keeps_messages_in_order(self) -> None:
        buffer = MessageBuffer()
        buffer.append(message(data=b"a"))
        buffer.append(message(data=b"b"))
        assert [item.data for item in buffer.messages] == [b"a", b"b"]
        assert buffer.dropped == 0

    def test_evicts_the_oldest_and_counts_the_loss(self) -> None:
        buffer = MessageBuffer(max_messages=2)
        for payload in (b"a", b"b", b"c"):
            buffer.append(message(data=payload))
        assert [item.data for item in buffer.messages] == [b"b", b"c"]
        assert buffer.dropped == 1
        buffer.append(message(data=b"d"))
        assert buffer.dropped == 2

    def test_clear_resets_the_counter(self) -> None:
        buffer = MessageBuffer(max_messages=1)
        buffer.append(message(data=b"a"))
        buffer.append(message(data=b"b"))
        assert buffer.dropped == 1
        buffer.clear()
        assert buffer.messages == () and buffer.dropped == 0

    def test_rejects_a_zero_bound(self) -> None:
        import pytest

        with pytest.raises(ValueError):
            MessageBuffer(max_messages=0)
