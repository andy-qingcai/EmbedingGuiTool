"""SendPanel tests: payloads, HEX validation, keyboard semantics, timed resend, history."""

from __future__ import annotations

import pytest
from PyQt6.QtCore import Qt

from egt.tools.serial.presentation.send_panel import SendPanel

pytestmark = pytest.mark.gui


@pytest.fixture
def panel(qtbot) -> SendPanel:
    widget = SendPanel()
    qtbot.addWidget(widget)
    return widget


@pytest.fixture
def sent(panel: SendPanel) -> list[bytes]:
    received: list[bytes] = []
    panel.send_requested.connect(received.append)
    return received


class TestTextPayloads:
    @pytest.mark.parametrize(
        ("ending_index", "expected"),
        [(0, b"AT"), (1, b"AT\n"), (2, b"AT\r\n"), (3, b"AT\r")],
    )
    def test_line_endings_are_appended(
        self, panel: SendPanel, sent: list[bytes], ending_index: int, expected: bytes
    ) -> None:
        panel.ending_combo.setCurrentIndex(ending_index)
        panel.text_edit.setPlainText("AT")
        panel.send_button.click()
        assert sent == [expected]

    def test_gbk_encoding_is_used_after_set_encoding(
        self, panel: SendPanel, sent: list[bytes]
    ) -> None:
        panel.set_encoding("gbk")
        assert "gbk" in panel.encoding_label.text()
        panel.ending_combo.setCurrentIndex(0)  # 无
        panel.text_edit.setPlainText("温度")
        panel.send_button.click()
        assert sent == ["温度".encode("gbk")]

    def test_empty_text_with_no_ending_disables_send(
        self, panel: SendPanel, sent: list[bytes]
    ) -> None:
        panel.ending_combo.setCurrentIndex(0)  # 无
        panel.text_edit.setPlainText("")
        assert not panel.send_button.isEnabled()
        panel.send_button.click()
        assert sent == []

    def test_crlf_selected_makes_an_empty_text_sendable(
        self, panel: SendPanel, sent: list[bytes]
    ) -> None:
        panel.ending_combo.setCurrentIndex(2)
        panel.text_edit.setPlainText("")
        assert panel.send_button.isEnabled()
        panel.send_button.click()
        assert sent == [b"\r\n"]


class TestHexPayloads:
    def test_valid_hex_is_parsed_with_flexible_input(
        self, panel: SendPanel, sent: list[bytes]
    ) -> None:
        panel.format_combo.setCurrentIndex(1)
        panel.hex_edit.setText("01, a0; 0x FF-")
        assert "共 3 字节" in panel.hex_status_label.text()
        panel.send_button.click()
        assert sent == [b"\x01\xa0\xff"]

    def test_invalid_hex_disables_send_and_explains(
        self, panel: SendPanel, sent: list[bytes]
    ) -> None:
        panel.format_combo.setCurrentIndex(1)
        panel.hex_edit.setText("zz")
        assert not panel.send_button.isEnabled()
        assert "HEX 无效" in panel.hex_status_label.text()
        panel.hex_edit.setText("abc")  # odd digit count is invalid too
        assert not panel.send_button.isEnabled()
        assert "HEX 无效" in panel.hex_status_label.text()

    def test_hex_mode_ignores_line_endings(self, panel: SendPanel, sent: list[bytes]) -> None:
        panel.format_combo.setCurrentIndex(1)
        panel.ending_combo.setCurrentIndex(2)  # CRLF
        panel.hex_edit.setText("7e")
        panel.send_button.click()
        assert sent == [b"\x7e"]


class TestKeyboard:
    def test_enter_sends_when_the_checkbox_is_checked(
        self, qtbot, panel: SendPanel, sent: list[bytes]
    ) -> None:
        panel.ending_combo.setCurrentIndex(0)  # 无: keep the expected payload unambiguous
        panel.text_edit.setPlainText("hi")
        panel.text_edit.setFocus()
        qtbot.keyClick(panel.text_edit, Qt.Key.Key_Return)
        assert sent == [b"hi"]

    def test_enter_does_not_send_when_unchecked(
        self, qtbot, panel: SendPanel, sent: list[bytes]
    ) -> None:
        panel.enter_send_checkbox.setChecked(False)
        panel.text_edit.setPlainText("hi")
        panel.text_edit.setFocus()
        qtbot.keyClick(panel.text_edit, Qt.Key.Key_Return)
        assert sent == []

    def test_ctrl_enter_always_sends(self, qtbot, panel: SendPanel, sent: list[bytes]) -> None:
        panel.enter_send_checkbox.setChecked(False)
        panel.ending_combo.setCurrentIndex(0)
        panel.text_edit.setPlainText("hi")
        panel.text_edit.setFocus()
        qtbot.keyClick(panel.text_edit, Qt.Key.Key_Return, Qt.KeyboardModifier.ControlModifier)
        assert sent == [b"hi"]

    def test_shift_enter_inserts_a_newline_without_sending(
        self, qtbot, panel: SendPanel, sent: list[bytes]
    ) -> None:
        from PyQt6.QtGui import QTextCursor

        panel.text_edit.setPlainText("a")
        panel.text_edit.moveCursor(QTextCursor.MoveOperation.End)
        panel.text_edit.setFocus()
        qtbot.keyClick(panel.text_edit, Qt.Key.Key_Return, Qt.KeyboardModifier.ShiftModifier)
        assert sent == []
        assert panel.text_edit.toPlainText() == "a\n"


class TestTimedResend:
    def test_interval_spinbox_floor_is_20_ms(self, panel: SendPanel) -> None:
        assert panel.interval_spin.minimum() == 20

    def test_resend_until_stopped(self, qtbot, panel: SendPanel, sent: list[bytes]) -> None:
        panel.text_edit.setPlainText("tick")
        panel.interval_spin.setValue(20)
        panel.repeat_button.setChecked(True)
        qtbot.waitUntil(lambda: len(sent) >= 3, timeout=5000)
        panel.repeat_button.setChecked(False)
        assert panel.repeat_button.text() == "开始重发"
        count_after_stop = len(sent)
        qtbot.wait(120)
        assert len(sent) == count_after_stop

    def test_bounded_repeat_stops_after_the_requested_count(
        self, qtbot, panel: SendPanel, sent: list[bytes]
    ) -> None:
        panel.text_edit.setPlainText("n")
        panel.interval_spin.setValue(20)
        panel.count_spin.setValue(2)
        panel.repeat_button.setChecked(True)
        qtbot.waitUntil(lambda: len(sent) >= 2, timeout=5000)
        qtbot.wait(120)
        assert len(sent) == 2
        assert not panel.repeat_button.isChecked()

    def test_starting_with_invalid_input_does_not_arm_the_timer(self, panel: SendPanel) -> None:
        panel.format_combo.setCurrentIndex(1)
        panel.hex_edit.setText("zz")
        panel.repeat_button.setChecked(True)
        assert not panel.repeat_button.isChecked()
        assert not panel.repeat_timer.isActive()

    def test_interval_can_be_changed_while_running(
        self, qtbot, panel: SendPanel, sent: list[bytes]
    ) -> None:
        panel.text_edit.setPlainText("x")
        panel.interval_spin.setValue(20)
        panel.repeat_button.setChecked(True)
        qtbot.waitUntil(lambda: len(sent) >= 1, timeout=5000)
        panel.interval_spin.setValue(50)
        panel.repeat_button.setChecked(False)
        assert not panel.repeat_timer.isActive()


class TestHistory:
    def test_history_is_bounded_to_50_entries(self, panel: SendPanel, sent: list[bytes]) -> None:
        for n in range(60):
            panel.text_edit.setPlainText(f"message-{n}")
            panel.send_button.click()
        assert panel.history_size() == 50
        assert panel.history_combo.count() == 50
        assert panel.history_combo.itemText(49) == "message-59"

    def test_history_restore_swaps_mode_and_input(
        self, panel: SendPanel, sent: list[bytes]
    ) -> None:
        panel.text_edit.setPlainText("text-entry")
        panel.send_button.click()
        panel.format_combo.setCurrentIndex(1)
        panel.hex_edit.setText("aa bb")
        panel.send_button.click()

        assert panel.history_size() == 2
        # history is chronological: index 0 = oldest (text), index 1 = newest (hex)
        panel.history_combo.activated.emit(1)
        assert panel.format_combo.currentData() == "hex"
        assert panel.hex_edit.text() == "aa bb"

        panel.history_combo.activated.emit(0)
        assert panel.format_combo.currentData() == "text"
        assert panel.text_edit.toPlainText() == "text-entry"

    def test_duplicate_entries_move_to_the_top(self, panel: SendPanel) -> None:
        panel.text_edit.setPlainText("same")
        panel.send_button.click()
        panel.text_edit.setPlainText("other")
        panel.send_button.click()
        panel.text_edit.setPlainText("same")
        panel.send_button.click()
        assert panel.history_size() == 2
        assert panel.history_combo.itemText(1) == "same"


class TestEnableForState:
    def test_disabled_state_blocks_input_and_repeat(
        self, panel: SendPanel, sent: list[bytes]
    ) -> None:
        panel.set_enabled_for_state(False)
        assert not panel.send_button.isEnabled()
        assert not panel.text_edit.isEnabled()
        assert not panel.repeat_button.isEnabled()

        panel.text_edit.setPlainText(
            "x"
        )  # setText works programmatically, but clicks must not send
        panel.send_button.click()
        assert sent == []

    def test_reenabling_restores_input(self, panel: SendPanel) -> None:
        panel.set_enabled_for_state(False)
        panel.set_enabled_for_state(True)
        panel.text_edit.setPlainText("ok")
        assert panel.send_button.isEnabled()
