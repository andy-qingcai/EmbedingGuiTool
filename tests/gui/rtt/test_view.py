"""The RTT pane: defaults, buttons, channel table, terminal (text/hex), send line."""

from __future__ import annotations

import logging

import pytest

from egt.platform.application.settings import SettingsService
from egt.tools.rtt.application.dtos import RttDataEvent, RttLogEvent, RttSnapshot, RttState
from egt.tools.rtt.application.facade import (
    DEFAULT_HOST,
    DEFAULT_PORT,
    DEFAULT_SCAN_SIZE,
    DEFAULT_SCAN_START,
    MAX_SCAN_BYTES,
)
from egt.tools.rtt.presentation import view as view_module
from egt.tools.rtt.presentation.view import (
    ALL_CHANNELS,
    CUSTOM_SCAN_LABEL,
    MAX_TERMINAL_BLOCKS,
    MAX_TERMINAL_CHARS,
    SCAN_PRESETS,
    SETTING_DISPLAY_CHANNEL,
    SETTING_HOST,
    SETTING_PORT,
    SETTING_SCAN_SIZE,
    SETTING_SCAN_START,
    SETTING_SEND_CHANNEL,
    RttPane,
)
from tests.gui.rtt.fake_api import FakeRttApi
from tests.support.settings_store import CountingStore

pytestmark = pytest.mark.gui

TS = 1_700_000_000_123_000_000

ALL_SETTINGS_KEYS = (
    SETTING_HOST,
    SETTING_PORT,
    SETTING_SCAN_START,
    SETTING_SCAN_SIZE,
    SETTING_SEND_CHANNEL,
    SETTING_DISPLAY_CHANNEL,
)


def make_pane(
    qtbot,
    api: FakeRttApi | None = None,
    *,
    settings: SettingsService | None = None,
) -> tuple[RttPane, FakeRttApi]:
    api = api if api is not None else FakeRttApi()
    pane = RttPane(api, settings=settings)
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


class TestServerHint:
    def test_the_hint_names_the_supported_servers(self, qtbot) -> None:
        pane, _api = make_pane(qtbot)
        text = pane.server_hint.text()
        for needle in ("J-Link GDB Server", "pyOCD", "OpenOCD", "DAPLink", "CMSIS-DAP"):
            assert needle in text, needle
        assert pane.server_hint.wordWrap()
        assert not pane.server_hint.isHidden()

    def test_the_same_explanation_is_a_tooltip(self, qtbot) -> None:
        pane, _api = make_pane(qtbot)
        assert "pyOCD" in pane.server_hint.toolTip()
        assert "pyOCD" in pane.connect_button.toolTip()

    def test_showing_the_hint_opens_nothing(self, qtbot) -> None:
        # No modal dialog and no automatic connection: building the pane is inert.
        _pane, api = make_pane(qtbot)
        assert api.requests == []
        assert api.opened == [] and api.scans == []


class TestScanPresets:
    def test_the_combo_lists_the_presets_and_custom(self, qtbot) -> None:
        pane, _api = make_pane(qtbot)
        labels = [
            pane.scan_preset_combo.itemText(index)
            for index in range(pane.scan_preset_combo.count())
        ]
        assert labels[: len(SCAN_PRESETS)] == [label for label, _start, _size in SCAN_PRESETS]
        assert labels[-1] == CUSTOM_SCAN_LABEL
        # The defaults are the first preset, shown as such and not written anywhere.
        assert pane.scan_preset_combo.currentIndex() == 0

    def test_a_preset_fills_the_fields_without_scanning(self, qtbot) -> None:
        pane, api = make_pane(qtbot)
        pane.scan_preset_combo.activated.emit(1)
        assert pane.scan_start_edit.text() == "0x10000000"
        assert pane.scan_size_edit.text() == "0x10000"
        assert api.requests == []
        assert api.scans == []

    def test_custom_keeps_what_the_fields_hold(self, qtbot) -> None:
        pane, api = make_pane(qtbot)
        pane.scan_start_edit.setText("0x30000000")
        pane.scan_size_edit.setText("0x800")
        pane.scan_preset_combo.activated.emit(len(SCAN_PRESETS))
        assert pane.scan_start_edit.text() == "0x30000000"
        assert pane.scan_size_edit.text() == "0x800"
        assert api.scans == []

    def test_the_preset_still_needs_the_scan_click(self, qtbot) -> None:
        api = FakeRttApi()
        pane, _api = make_pane(qtbot, api)
        api.connect()
        pane.apply_snapshot(api.snapshot())
        pane.scan_preset_combo.activated.emit(1)
        assert api.scans == []
        pane.scan_button.click()
        assert api.scans == [(0x10000000, 0x10000)]

    def test_a_remembered_custom_range_selects_custom(self, qtbot) -> None:
        settings = SettingsService(
            CountingStore({SETTING_SCAN_START: 0x30000000, SETTING_SCAN_SIZE: 0x800})
        )
        pane, _api = make_pane(qtbot, settings=settings)
        assert pane.scan_preset_combo.currentText() == CUSTOM_SCAN_LABEL
        assert pane.scan_start_edit.text() == "0x30000000"

    def test_a_remembered_preset_range_selects_that_preset(self, qtbot) -> None:
        settings = SettingsService(
            CountingStore({SETTING_SCAN_START: 0x10000000, SETTING_SCAN_SIZE: 0x10000})
        )
        pane, _api = make_pane(qtbot, settings=settings)
        assert pane.scan_preset_combo.currentIndex() == 1

    def test_editing_the_fields_leaves_the_preset(self, qtbot) -> None:
        pane, _api = make_pane(qtbot)
        pane.scan_start_edit.setText("0x30000000")
        pane.scan_start_edit.textEdited.emit("0x30000000")
        assert pane.scan_preset_combo.currentText() == CUSTOM_SCAN_LABEL


class TestDisplayChannelFilter:
    def _scanned_pane(
        self, qtbot, *, settings: SettingsService | None = None
    ) -> tuple[RttPane, FakeRttApi]:
        api = FakeRttApi(up=(("Console", 64), ("Log", 64)), down=(("Input", 16), ("Out", 16)))
        pane, api = make_pane(qtbot, api, settings=settings)
        connect_and_scan(pane, api)
        return pane, api

    def test_the_combo_lists_all_plus_every_up_channel(self, qtbot) -> None:
        pane, _api = self._scanned_pane(qtbot)
        combo = pane.channel_filter_combo
        assert combo.count() == 3
        assert [combo.itemData(index) for index in range(3)] == [
            ALL_CHANNELS,
            0,
            1,
        ]
        assert combo.itemText(0) == "全部通道"
        assert "Console" in combo.itemText(1) and "0" in combo.itemText(1)
        assert "Log" in combo.itemText(2) and "1" in combo.itemText(2)

    def test_down_channels_are_not_offered_for_display(self, qtbot) -> None:
        api = FakeRttApi(up=(("Console", 64),), down=(("Input", 16),))
        pane, _api = make_pane(qtbot, api)
        connect_and_scan(pane, api)
        assert pane.channel_filter_combo.count() == 2
        assert [
            pane.channel_filter_combo.itemData(index)
            for index in range(pane.channel_filter_combo.count())
        ] == [ALL_CHANNELS, 0]

    def test_switching_shows_only_that_channel_and_redraws_history(self, qtbot) -> None:
        pane, _api = self._scanned_pane(qtbot)
        pane.apply_data(RttDataEvent(0, TS, b"console-line\n"))
        pane.apply_data(RttDataEvent(1, TS, b"log-line\n"))
        assert "console-line" in pane.terminal.toPlainText()
        assert "log-line" in pane.terminal.toPlainText()

        pane.channel_filter_combo.setCurrentIndex(1)  # up channel 0
        text = pane.terminal.toPlainText()
        assert "console-line" in text and "log-line" not in text

        pane.channel_filter_combo.setCurrentIndex(2)  # up channel 1
        text = pane.terminal.toPlainText()
        assert "log-line" in text and "console-line" not in text

        pane.channel_filter_combo.setCurrentIndex(0)  # 全部, from the buffer
        text = pane.terminal.toPlainText()
        assert "console-line" in text and "log-line" in text

    def test_data_of_another_channel_is_kept_for_later(self, qtbot) -> None:
        pane, _api = self._scanned_pane(qtbot)
        pane.channel_filter_combo.setCurrentIndex(1)
        pane.apply_data(RttDataEvent(0, TS, b"visible\n"))
        pane.apply_data(RttDataEvent(1, TS, b"hidden\n"))
        assert "hidden" not in pane.terminal.toPlainText()
        pane.channel_filter_combo.setCurrentIndex(2)
        assert "hidden" in pane.terminal.toPlainText()

    def test_hex_and_timestamps_apply_to_the_redrawn_history(self, qtbot) -> None:
        pane, _api = self._scanned_pane(qtbot)
        pane.apply_data(RttDataEvent(0, TS, b"abc\n"))
        pane.apply_data(RttDataEvent(1, TS, b"def\n"))
        pane.channel_filter_combo.setCurrentIndex(1)
        pane.display_combo.setCurrentIndex(1)  # HEX
        text = pane.terminal.toPlainText()
        assert "61 62 63" in text and "64 65 66" not in text
        pane.timestamp_check.setChecked(True)
        assert pane.terminal.toPlainText().startswith("[")

    def test_clear_forgets_the_history_too(self, qtbot) -> None:
        pane, _api = self._scanned_pane(qtbot)
        pane.apply_data(RttDataEvent(0, TS, b"console-line\n"))
        pane.apply_data(RttDataEvent(1, TS, b"log-line\n"))
        pane.clear_button.click()
        pane.channel_filter_combo.setCurrentIndex(2)
        assert pane.terminal.toPlainText() == ""

    def test_the_choice_is_remembered(self, qtbot) -> None:
        store = CountingStore()
        pane, _api = self._scanned_pane(qtbot, settings=SettingsService(store))
        pane.channel_filter_combo.setCurrentIndex(2)
        assert store.data[SETTING_DISPLAY_CHANNEL] == 1

    def test_a_remembered_channel_is_selected_once_the_channels_appear(self, qtbot) -> None:
        settings = SettingsService(CountingStore({SETTING_DISPLAY_CHANNEL: 1}))
        api = FakeRttApi(up=(("Console", 64), ("Log", 64)))
        pane, _api = make_pane(qtbot, api, settings=settings)
        assert pane.channel_filter_combo.currentData() == ALL_CHANNELS
        connect_and_scan(pane, api)
        assert pane.channel_filter_combo.currentData() == 1

    def test_a_channel_that_vanishes_falls_back_to_all_without_writing(self, qtbot) -> None:
        store = CountingStore()
        pane, api = self._scanned_pane(qtbot, settings=SettingsService(store))
        pane.channel_filter_combo.setCurrentIndex(2)
        saves = store.saves
        api.disconnect()
        pane.apply_snapshot(api.snapshot())
        assert pane.channel_filter_combo.currentData() == ALL_CHANNELS
        assert store.saves == saves  # falling back is not a user change

    def test_the_down_channel_is_still_usable_while_filtering(self, qtbot) -> None:
        pane, api = self._scanned_pane(qtbot)
        pane.channel_filter_combo.setCurrentIndex(1)
        pane.send_channel_spin.setValue(1)
        pane.send_edit.setText("hello")
        pane.send_button.click()
        assert api.writes == [(1, b"hello")]

    def test_the_history_is_bounded_and_the_notice_is_shown_once(
        self, qtbot, monkeypatch
    ) -> None:
        pane, _api = make_pane(qtbot)
        notices: list[str] = []
        monkeypatch.setattr(view_module, "MAX_HISTORY_EVENTS", 3)
        monkeypatch.setattr(view_module, "MAX_HISTORY_BYTES", 64)
        monkeypatch.setattr(pane, "_show_notice", notices.append)
        for _ in range(10):
            pane.apply_data(RttDataEvent(0, TS, b"x"))
        assert len(pane._history) == 3  # noqa: SLF001 - the bound is the point
        dropped = [message for message in notices if "丢弃最早" in message]
        assert len(dropped) == 1
        assert "只影响显示" in dropped[0]

    def test_the_history_is_bounded_by_bytes_too(self, qtbot, monkeypatch) -> None:
        pane, _api = make_pane(qtbot)
        monkeypatch.setattr(view_module, "MAX_HISTORY_BYTES", 10)
        monkeypatch.setattr(view_module, "MAX_HISTORY_EVENTS", 5000)
        for _ in range(3):
            pane.apply_data(RttDataEvent(0, TS, b"abcd"))
        assert pane._history_bytes <= 10  # noqa: SLF001 - the bound is the point
        assert len(pane._history) == 2  # noqa: SLF001


class TestSettings:
    def test_the_controls_show_what_was_remembered(self, qtbot) -> None:
        store = CountingStore(
            {
                SETTING_HOST: "192.0.2.7",
                SETTING_PORT: 4242,
                SETTING_SCAN_START: 0x10000000,
                SETTING_SCAN_SIZE: 0x10000,
                SETTING_SEND_CHANNEL: 1,
                SETTING_DISPLAY_CHANNEL: 1,
            }
        )
        api = FakeRttApi(up=(("A", 8), ("B", 16)), down=(("In", 16), ("Out", 16)))
        api.connect()
        api.scan()
        pane, _api = make_pane(qtbot, api, settings=SettingsService(store))
        pane.rebuild()
        assert pane.host_edit.text() == "192.0.2.7"
        assert pane.port_spin.value() == 4242
        assert pane.scan_start_edit.text() == "0x10000000"
        assert pane.scan_size_edit.text() == "0x10000"
        assert pane.send_channel_spin.value() == 1
        assert pane.channel_filter_combo.currentData() == 1

    def test_building_the_pane_writes_nothing(self, qtbot) -> None:
        store = CountingStore()
        settings = SettingsService(store)
        make_pane(qtbot, settings=settings)
        assert store.saves == 0
        for key in ALL_SETTINGS_KEYS:
            assert not settings.has(key), key

    def test_connect_remembers_the_address(self, qtbot) -> None:
        store = CountingStore()
        settings = SettingsService(store)
        pane, _api = make_pane(qtbot, settings=settings)
        pane.host_edit.setText("192.0.2.9")
        pane.port_spin.setValue(4444)
        pane.connect_button.click()
        assert settings.get(SETTING_HOST) == "192.0.2.9"
        assert settings.get(SETTING_PORT) == 4444

    def test_scan_remembers_the_range(self, qtbot) -> None:
        settings = SettingsService(CountingStore())
        api = FakeRttApi()
        pane, _api = make_pane(qtbot, api, settings=settings)
        api.connect()
        pane.apply_snapshot(api.snapshot())
        pane.scan_start_edit.setText("0x20001000")
        pane.scan_size_edit.setText("0x1000")
        pane.scan_button.click()
        assert settings.get(SETTING_SCAN_START) == 0x20001000
        assert settings.get(SETTING_SCAN_SIZE) == 0x1000

    def test_a_send_channel_change_is_remembered(self, qtbot) -> None:
        store = CountingStore()
        settings = SettingsService(store)
        api = FakeRttApi(down=(("In", 16), ("Out", 16)))
        pane, _api = make_pane(qtbot, api, settings=settings)
        connect_and_scan(pane, api)
        pane.send_channel_spin.setValue(1)
        assert store.data[SETTING_SEND_CHANNEL] == 1

    def test_a_refusing_store_is_reported_and_the_action_still_happens(self, qtbot) -> None:
        settings = SettingsService(CountingStore(refuse=True))
        pane, api = make_pane(qtbot, settings=settings)
        pane.connect_button.click()
        assert api.opened == [("127.0.0.1", 2331)]
        assert pane.error_label.text().startswith("设置保存失败")
        assert "本次运行仍然有效" in pane.error_label.text()
        assert settings.get(SETTING_HOST) == "127.0.0.1"  # holds for this run

    def test_the_refusal_reaches_the_log_as_a_chinese_sentence(
        self, qtbot, caplog
    ) -> None:
        settings = SettingsService(CountingStore(refuse=True))
        pane, _api = make_pane(qtbot, settings=settings)
        with caplog.at_level(logging.ERROR):
            pane.connect_button.click()
        assert "保存失败" in caplog.text and "本次运行仍然有效" in caplog.text

    def test_every_user_change_reports_a_refusing_store(self, qtbot) -> None:
        settings = SettingsService(CountingStore(refuse=True))
        api = FakeRttApi(up=(("A", 8), ("B", 16)), down=(("In", 16), ("Out", 16)))
        pane, _api = make_pane(qtbot, api, settings=settings)

        def connect() -> None:
            pane.connect_button.click()

        def scan() -> None:
            pane.scan_button.click()

        def send_channel() -> None:
            pane.send_channel_spin.setValue(1)

        def display_channel() -> None:
            pane.channel_filter_combo.setCurrentIndex(2)

        for what, act in (
            ("connect", connect),
            ("scan", scan),
            ("send channel", send_channel),
            ("display channel", display_channel),
        ):
            pane.apply_snapshot(api.snapshot())
            pane.error_label.hide()
            act()
            assert pane.error_label.text().startswith("设置保存失败"), what

    @pytest.mark.parametrize(
        "value", [42, None, "", "   ", b"192.0.2.1"], ids=repr
    )
    def test_a_host_that_is_not_usable_text_falls_back(self, qtbot, value) -> None:
        settings = SettingsService(CountingStore({SETTING_HOST: value}))
        pane, _api = make_pane(qtbot, settings=settings)
        assert pane.host_edit.text() == DEFAULT_HOST

    @pytest.mark.parametrize(
        "value", [0, 65536, "2331", True, 3.5, None], ids=repr
    )
    def test_a_port_that_is_not_a_valid_port_falls_back(self, qtbot, value) -> None:
        settings = SettingsService(CountingStore({SETTING_PORT: value}))
        pane, _api = make_pane(qtbot, settings=settings)
        assert pane.port_spin.value() == DEFAULT_PORT

    @pytest.mark.parametrize(
        "value", [-1, "0x20000000", True, 1.5, None], ids=repr
    )
    def test_a_scan_start_that_is_not_a_non_negative_integer_falls_back(
        self, qtbot, value
    ) -> None:
        settings = SettingsService(CountingStore({SETTING_SCAN_START: value}))
        pane, _api = make_pane(qtbot, settings=settings)
        assert pane.scan_start_edit.text() == f"0x{DEFAULT_SCAN_START:X}"

    @pytest.mark.parametrize(
        "value",
        [0, -1, MAX_SCAN_BYTES + 1, "0x20000", True, None],
        ids=repr,
    )
    def test_a_scan_size_out_of_range_falls_back(self, qtbot, value) -> None:
        settings = SettingsService(CountingStore({SETTING_SCAN_SIZE: value}))
        pane, _api = make_pane(qtbot, settings=settings)
        assert pane.scan_size_edit.text() == f"0x{DEFAULT_SCAN_SIZE:X}"

    @pytest.mark.parametrize(
        "value", [-1, 256, "1", True, None], ids=repr
    )
    def test_a_send_channel_out_of_range_falls_back(self, qtbot, value) -> None:
        settings = SettingsService(CountingStore({SETTING_SEND_CHANNEL: value}))
        pane, _api = make_pane(qtbot, settings=settings)
        assert pane.send_channel_spin.value() == 0

    @pytest.mark.parametrize(
        "value", [-2, 256, "0", True, None], ids=repr
    )
    def test_a_display_channel_out_of_range_falls_back_to_all(self, qtbot, value) -> None:
        settings = SettingsService(CountingStore({SETTING_DISPLAY_CHANNEL: value}))
        pane, _api = make_pane(qtbot, settings=settings)
        assert pane.channel_filter_combo.currentData() == ALL_CHANNELS


def test_the_pane_does_not_keep_a_second_copy_of_the_snapshot(qtbot) -> None:
    # The view reads the facade's snapshot; it keeps only what it draws.
    api = FakeRttApi()
    pane, _api = make_pane(qtbot, api)
    pane.rebuild()
    assert pane.snapshot() == api.snapshot()
