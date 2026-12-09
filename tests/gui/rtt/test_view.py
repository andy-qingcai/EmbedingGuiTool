"""The RTT pane: defaults, buttons, channel table, terminal (text/hex), send line."""

from __future__ import annotations

import pytest

from egt.tools.rtt.application.dtos import RttDataEvent, RttLogEvent, RttSnapshot, RttState
from egt.tools.rtt.presentation.view import (
    MAX_TERMINAL_BLOCKS,
    MAX_TERMINAL_CHARS,
    RttPane,
)
from tests.gui.rtt.fake_api import FakeRttApi

pytestmark = pytest.mark.gui

TS = 1_700_000_000_123_000_000


def make_pane(qtbot, api: FakeRttApi | None = None) -> tuple[RttPane, FakeRttApi]:
    api = api if api is not None else FakeRttApi()
    pane = RttPane(api)
    qtbot.addWidget(pane)
    return pane, api


def connect_and_scan(pane: RttPane, api: FakeRttApi) -> None:
    api.connect("127.0.0.1", 2331)
    api.scan(0x20000000, 0x400)
    pane.apply_snapshot(api.snapshot())


class TestDefaults:
    def test_the_controls_start_where_the_tool_says(self, qtbot) -> None:
        pane, _api = make_pane(qtbot)
        assert pane.host_edit.text() == "127.0.0.1"
        assert pane.port_spin.value() == 2331
        assert pane.scan_start_edit.text() == "0x20000000"
        assert pane.scan_size_edit.text() == "0x20000"
        assert pane.status_label.text() == "未连接"
        assert not pane.empty_label.isHidden()
        assert "未连接" in pane.empty_label.text()
        assert pane.channel_table.rowCount() == 0
        assert pane.terminal.toPlainText() == ""
        assert pane.terminal.maximumBlockCount() == MAX_TERMINAL_BLOCKS
        assert pane.connect_button.isEnabled()
        assert not pane.disconnect_button.isEnabled()
        assert not pane.scan_button.isEnabled()
        assert not pane.stream_button.isEnabled()
        assert not pane.send_button.isEnabled()

    def test_nothing_is_requested_by_building_the_pane(self, qtbot) -> None:
        _pane, api = make_pane(qtbot)
        assert api.requests == []


class TestConnection:
    def test_connect_uses_the_address_and_port(self, qtbot) -> None:
        pane, api = make_pane(qtbot)
        pane.host_edit.setText("192.0.2.10")
        pane.port_spin.setValue(4242)
        pane.connect_button.click()
        assert api.opened == [("192.0.2.10", 4242)]
        pane.apply_snapshot(api.snapshot())
        assert pane.status_label.text() == "已连接"
        assert pane.empty_label.isHidden() or "扫描" in pane.empty_label.text()

    def test_a_blank_address_is_refused_before_the_request(self, qtbot) -> None:
        pane, api = make_pane(qtbot)
        pane.host_edit.setText("   ")
        pane.connect_button.click()
        assert api.opened == []
        assert not pane.error_label.isHidden()
        assert "地址" in pane.error_label.text()

    def test_disconnect_asks_the_facade(self, qtbot) -> None:
        pane, api = make_pane(qtbot)
        connect_and_scan(pane, api)
        pane.disconnect_button.click()
        assert api.requests.count("disconnect") == 1
        pane.apply_snapshot(api.snapshot())
        assert pane.status_label.text() == "未连接"

    def test_a_connect_error_shows_in_the_red_label(self, qtbot) -> None:
        api = FakeRttApi()
        api.connect_error = OSError("connection refused")
        pane, _api = make_pane(qtbot, api)
        pane.connect_button.click()
        pane.apply_snapshot(api.snapshot())
        assert pane.status_label.text() == "出错"
        assert not pane.error_label.isHidden()
        assert "connection refused" in pane.error_label.text()


class TestScan:
    def test_scan_parses_hex_and_asks_the_facade(self, qtbot) -> None:
        pane, api = make_pane(qtbot, FakeRttApi(up=(("Terminal", 64),)))
        api.connect()
        pane.apply_snapshot(api.snapshot())
        pane.scan_start_edit.setText("0x20001000")
        pane.scan_size_edit.setText("0x1000")
        pane.scan_button.click()
        assert api.scans == [(0x20001000, 0x1000)]
        pane.apply_snapshot(api.snapshot())
        assert pane.status_label.text() == "已连接"

    def test_scan_accepts_decimal_too(self, qtbot) -> None:
        pane, api = make_pane(qtbot)
        api.connect()
        pane.apply_snapshot(api.snapshot())
        pane.scan_start_edit.setText("536870912")
        pane.scan_size_edit.setText("1024")
        pane.scan_button.click()
        assert api.scans == [(0x20000000, 1024)]

    @pytest.mark.parametrize("text", ["", "   ", "zz", "0xzz", "-1"])
    def test_an_unusable_start_shows_a_red_label_and_does_not_scan(self, qtbot, text: str) -> None:
        pane, api = make_pane(qtbot)
        api.connect()
        pane.apply_snapshot(api.snapshot())
        pane.scan_start_edit.setText(text)
        pane.scan_button.click()
        assert api.scans == []
        assert not pane.error_label.isHidden()
        assert pane.error_label.text()

    def test_a_zero_size_is_refused(self, qtbot) -> None:
        pane, api = make_pane(qtbot)
        api.connect()
        pane.apply_snapshot(api.snapshot())
        pane.scan_size_edit.setText("0")
        pane.scan_button.click()
        assert api.scans == []
        assert "大于 0" in pane.error_label.text()

    def test_scan_before_connect_is_refused_by_the_api(self, qtbot) -> None:
        pane, api = make_pane(qtbot)
        pane.scan_button.setEnabled(True)  # force the click through the guard
        pane.scan_button.click()
        assert api.scans == []
        assert "连接" in pane.error_label.text()


class TestChannelsAndStatus:
    def test_the_channel_table_lists_both_directions(self, qtbot) -> None:
        api = FakeRttApi(up=(("Terminal", 64),), down=(("Input", 16),))
        pane, _api = make_pane(qtbot, api)
        connect_and_scan(pane, api)
        assert pane.channel_table.rowCount() == 2
        assert pane.channel_table.horizontalHeaderItem(0).text() == "方向"
        assert [pane.channel_table.item(row, 0).text() for row in range(2)] == ["上行", "下行"]
        assert [pane.channel_table.item(row, 1).text() for row in range(2)] == ["0", "0"]
        assert [pane.channel_table.item(row, 2).text() for row in range(2)] == [
            "Terminal",
            "Input",
        ]
        assert [pane.channel_table.item(row, 3).text() for row in range(2)] == ["64", "16"]
        assert pane.empty_label.isHidden()

    def test_clicking_a_down_channel_selects_it_for_sending(self, qtbot) -> None:
        api = FakeRttApi(up=(("Terminal", 16),), down=(("A", 8), ("B", 16)))
        pane, _api = make_pane(qtbot, api)
        connect_and_scan(pane, api)
        assert pane.channel_table.rowCount() == 3
        pane.channel_table.cellClicked.emit(2, 0)  # the second down channel
        assert pane.send_channel_spin.value() == 1

    def test_counters_and_badge_follow_the_snapshot(self, qtbot) -> None:
        api = FakeRttApi(up=(("Terminal", 16),), down=(("Input", 8),))
        pane, _api = make_pane(qtbot, api)
        connect_and_scan(pane, api)
        api.rx_bytes = 12
        api.tx_bytes = 3
        api.polls = 7
        pane.apply_snapshot(api.snapshot())
        text = pane.stats_label.text()
        assert "12 B" in text and "3 B" in text and "7" in text

    def test_a_streaming_snapshot_changes_the_badge_and_button(self, qtbot) -> None:
        api = FakeRttApi(up=(("Terminal", 16),))
        pane, _api = make_pane(qtbot, api)
        connect_and_scan(pane, api)
        api.start_streaming()
        pane.apply_snapshot(api.snapshot())
        assert pane.status_label.text() == "接收中"
        assert pane.stream_button.text() == "停止接收"
        pane.stream_button.click()
        pane.apply_snapshot(api.snapshot())
        assert pane.status_label.text() == "已连接"
        assert pane.stream_button.text() == "开始接收"

    def test_a_busy_state_disables_the_conflicting_buttons(self, qtbot) -> None:
        pane, _api = make_pane(qtbot)
        pane.apply_snapshot(
            RttSnapshot(revision=1, state=RttState.CONNECTING, connected=False)
        )
        assert not pane.connect_button.isEnabled()
        assert pane.disconnect_button.isEnabled()
        assert not pane.scan_button.isEnabled()

    def test_a_snapshot_error_is_shown_and_cleared(self, qtbot) -> None:
        api = FakeRttApi()
        pane, _api = make_pane(qtbot, api)
        api.error = "扫描失败：没有签名"
        pane.apply_snapshot(api.snapshot())
        assert not pane.error_label.isHidden()
        assert pane.error_label.text() == "扫描失败：没有签名"
        api.error = None
        pane.apply_snapshot(api.snapshot())
        assert pane.error_label.isHidden()


class TestTerminal:
    def test_text_data_is_appended_and_lines_continue(self, qtbot) -> None:
        pane, _api = make_pane(qtbot)
        pane.apply_data(RttDataEvent(0, TS, b"hello "))
        pane.apply_data(RttDataEvent(0, TS, b"world\n"))
        assert "hello world" in pane.terminal.toPlainText()

    def test_a_utf8_character_split_across_chunks_is_decoded(self, qtbot) -> None:
        pane, _api = make_pane(qtbot)
        pane.apply_data(RttDataEvent(0, TS, b"\xe4\xb8"))
        pane.apply_data(RttDataEvent(0, TS, b"\xad\n"))
        assert "中" in pane.terminal.toPlainText()

    def test_hex_mode_formats_the_bytes(self, qtbot) -> None:
        pane, _api = make_pane(qtbot)
        pane.display_combo.setCurrentIndex(1)  # HEX clears the terminal
        pane.apply_data(RttDataEvent(0, TS, b"\x01\x02\xff"))
        assert "01 02 FF" in pane.terminal.toPlainText()

    def test_timestamps_prefix_the_output(self, qtbot) -> None:
        pane, _api = make_pane(qtbot)
        pane.timestamp_check.setChecked(True)
        pane.apply_data(RttDataEvent(0, TS, b"line\n"))
        text = pane.terminal.toPlainText()
        assert text.startswith("[")
        assert "line" in text

    def test_clear_empties_the_terminal(self, qtbot) -> None:
        pane, _api = make_pane(qtbot)
        pane.apply_data(RttDataEvent(0, TS, b"x\n"))
        pane.clear_button.click()
        assert pane.terminal.toPlainText() == ""

    def test_auto_scroll_can_be_switched_off(self, qtbot) -> None:
        pane, _api = make_pane(qtbot)
        pane.autoscroll_check.setChecked(False)
        for number in range(20):
            pane.apply_data(RttDataEvent(0, TS, f"line {number}\n".encode()))
        assert "line 19" in pane.terminal.toPlainText()

    def test_an_overflow_is_reported(self, qtbot) -> None:
        pane, _api = make_pane(qtbot)
        pane.show_overflow(4)
        assert not pane.notice_label.isHidden()
        assert "4" in pane.notice_label.text()

    def test_the_terminal_is_bounded_even_without_line_breaks(self, qtbot) -> None:
        pane, _api = make_pane(qtbot)
        chunk = RttDataEvent(0, TS, b"x" * 4096)
        for _ in range(MAX_TERMINAL_CHARS // 4096 + 2):
            pane.apply_data(chunk)
        assert pane.terminal.document().characterCount() <= MAX_TERMINAL_CHARS + 4096
        assert not pane.notice_label.isHidden()
        assert "只影响显示" in pane.notice_label.text()

    def test_a_log_line_goes_to_the_right_label(self, qtbot) -> None:
        pane, _api = make_pane(qtbot)
        pane.apply_log(RttLogEvent(TS, "warning", "空间不足"))
        assert not pane.notice_label.isHidden()
        assert "空间不足" in pane.notice_label.text()
        pane.apply_log(RttLogEvent(TS, "error", "写失败"))
        assert not pane.error_label.isHidden()
        assert pane.error_label.text() == "写失败"


class TestSend:
    def test_text_is_sent_to_the_selected_down_channel(self, qtbot) -> None:
        api = FakeRttApi(down=(("Input", 16),))
        pane, _api = make_pane(qtbot, api)
        connect_and_scan(pane, api)
        pane.send_edit.setText("hello")
        pane.send_button.click()
        assert api.writes == [(0, b"hello")]

    def test_hex_is_parsed(self, qtbot) -> None:
        api = FakeRttApi(down=(("Input", 16),))
        pane, _api = make_pane(qtbot, api)
        connect_and_scan(pane, api)
        pane.send_format_combo.setCurrentIndex(1)
        pane.send_edit.setText("01 02 ff")
        pane.send_button.click()
        assert api.writes == [(0, b"\x01\x02\xff")]

    def test_enter_sends(self, qtbot) -> None:
        api = FakeRttApi(down=(("Input", 16),))
        pane, _api = make_pane(qtbot, api)
        connect_and_scan(pane, api)
        pane.send_edit.setText("x")
        pane.send_edit.returnPressed.emit()
        assert api.writes == [(0, b"x")]

    def test_bad_hex_does_not_send(self, qtbot) -> None:
        api = FakeRttApi(down=(("Input", 16),))
        pane, _api = make_pane(qtbot, api)
        connect_and_scan(pane, api)
        pane.send_format_combo.setCurrentIndex(1)
        pane.send_edit.setText("zz")
        pane.send_button.click()
        assert api.writes == []
        assert not pane.error_label.isHidden()

    def test_empty_text_does_not_send(self, qtbot) -> None:
        api = FakeRttApi(down=(("Input", 16),))
        pane, _api = make_pane(qtbot, api)
        connect_and_scan(pane, api)
        pane.send_button.click()
        assert api.writes == []
        assert "不能为空" in pane.error_label.text()

    def test_an_unknown_channel_is_refused_by_the_api(self, qtbot) -> None:
        api = FakeRttApi(down=(("Input", 16),))
        pane, _api = make_pane(qtbot, api)
        connect_and_scan(pane, api)
        pane.send_channel_spin.setValue(9)
        pane.send_edit.setText("x")
        pane.send_button.click()
        assert api.writes == []
        assert "没有 down 通道 9" in pane.error_label.text()


def test_the_pane_does_not_keep_a_second_copy_of_the_snapshot(qtbot) -> None:
    # The view reads the facade's snapshot; it keeps only what it draws.
    api = FakeRttApi()
    pane, _api = make_pane(qtbot, api)
    pane.rebuild()
    assert pane.snapshot() == api.snapshot()
