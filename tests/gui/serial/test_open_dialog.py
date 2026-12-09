"""OpenSessionDialog tests: result_config, manual URLs, settings, background enumeration."""

from __future__ import annotations

import logging

import pytest
from PyQt6.QtWidgets import QDialog, QDialogButtonBox

from egt.platform.application.settings import SettingsService
from egt.tools.serial.application.dtos import PortInfo
from egt.tools.serial.presentation.open_dialog import OpenSessionDialog
from tests.gui.serial.fake_api import FakeSerialApi
from tests.support.settings_store import CountingStore

pytestmark = pytest.mark.gui


@pytest.fixture
def api() -> FakeSerialApi:
    return FakeSerialApi()


@pytest.fixture
def settings() -> SettingsService:
    return SettingsService()


@pytest.fixture
def dialog(qtbot, api: FakeSerialApi, settings: SettingsService) -> OpenSessionDialog:
    widget = OpenSessionDialog(api, settings)
    qtbot.addWidget(widget)
    return widget


def _wait_enum_done(qtbot, dialog: OpenSessionDialog) -> None:
    qtbot.waitUntil(lambda: not dialog._scanning, timeout=5000)


def _select_data(combo, value: object, label: str) -> None:
    """Select the combo item whose user data equals ``value`` (str-enum aware)."""
    for index in range(combo.count()):
        if combo.itemData(index) == value:
            combo.setCurrentIndex(index)
            return
    raise AssertionError(f"no combo item with data {value!r} in {label}")


class TestResultConfig:
    def test_default_config_from_a_manual_url(self, dialog: OpenSessionDialog) -> None:
        dialog.endpoint_edit.setText("loop://")
        config = dialog.result_config()
        assert config.endpoint == "loop://"
        assert config.is_virtual
        assert config.baudrate == 115200
        assert config.bytesize == 8
        assert config.parity.value == "N"
        assert config.stopbits == 1.0
        assert config.flow_control.value == "none"
        assert config.encoding == "utf-8"
        assert config.label is None

    def test_full_parameter_selection(self, dialog: OpenSessionDialog) -> None:
        dialog.endpoint_edit.setText("pair://lab#a")
        dialog.baud_combo.setCurrentText("9600")
        _select_data(dialog.bytesize_combo, 7, "bytesize")
        _select_data(dialog.parity_combo, "E", "parity")
        _select_data(dialog.stopbits_combo, 2.0, "stopbits")
        _select_data(dialog.flow_combo, "rts_cts", "flow")
        _select_data(dialog.encoding_combo, "gbk", "encoding")
        dialog.name_edit.setText("实验台")

        config = dialog.result_config()
        assert config.baudrate == 9600
        assert config.bytesize == 7
        assert config.parity.value == "E"
        assert config.stopbits == 2.0
        assert config.flow_control.value == "rts_cts"
        assert config.encoding == "gbk"
        assert config.label == "实验台"

    def test_wants_capture_follows_the_checkbox(self, dialog: OpenSessionDialog) -> None:
        assert dialog.wants_capture() is False
        dialog.capture_checkbox.setChecked(True)
        assert dialog.wants_capture() is True


class TestForcedCapture:
    def test_the_policy_shows_as_checked_disabled_and_reported(
        self, qtbot, api: FakeSerialApi, settings: SettingsService
    ) -> None:
        widget = OpenSessionDialog(api, settings, force_capture=True)
        qtbot.addWidget(widget)
        assert widget.capture_checkbox.isChecked()
        assert not widget.capture_checkbox.isEnabled()
        assert "auto_capture" in widget.capture_checkbox.toolTip()
        assert widget.wants_capture() is True


class TestHardwareWarning:
    def test_the_dialog_says_opening_flips_dtr_and_rts(self, dialog: OpenSessionDialog) -> None:
        assert "DTR" in dialog.note_label.text() and "RTS" in dialog.note_label.text()
        assert "复位" in dialog.note_label.text()
        assert dialog.note_label.wordWrap()


class TestValidation:
    def test_valid_input_enables_open(self, dialog: OpenSessionDialog) -> None:
        dialog.endpoint_edit.setText("sim://sensor")
        assert dialog.button_box.button(QDialogButtonBox.StandardButton.Ok).isEnabled() is True

    def test_empty_endpoint_disables_open(self, dialog: OpenSessionDialog) -> None:
        dialog.endpoint_edit.setText("")
        assert not dialog.button_box.button(QDialogButtonBox.StandardButton.Ok).isEnabled()

    def test_non_numeric_baudrate_disables_open(self, dialog: OpenSessionDialog) -> None:
        dialog.endpoint_edit.setText("loop://")
        dialog.baud_combo.setCurrentText("abc")
        assert not dialog.button_box.button(QDialogButtonBox.StandardButton.Ok).isEnabled()

    def test_out_of_range_baudrate_disables_open(self, dialog: OpenSessionDialog) -> None:
        dialog.endpoint_edit.setText("loop://")
        dialog.baud_combo.setCurrentText("99999999999")
        assert not dialog.button_box.button(QDialogButtonBox.StandardButton.Ok).isEnabled()


class TestSettings:
    def test_accept_remembers_the_parameters(
        self, qtbot, api, dialog: OpenSessionDialog, settings: SettingsService
    ) -> None:
        dialog.endpoint_edit.setText("pair://x#a")
        dialog.baud_combo.setCurrentText("9600")
        dialog.name_edit.setText("lab")
        dialog.capture_checkbox.setChecked(True)
        dialog.accept()

        expected = {
            "serial.last.endpoint": "pair://x#a",
            "serial.last.baudrate": 9600,
            "serial.last.bytesize": 8,
            "serial.last.parity": "N",
            "serial.last.stopbits": 1.0,
            "serial.last.flow": "none",
            "serial.last.encoding": "utf-8",
            "serial.last.label": "lab",
            "serial.last.capture": True,
        }
        for key, value in expected.items():
            assert settings.get(key) == value, key

    def test_a_settings_store_that_cannot_be_written_does_not_stop_the_open(
        self, qtbot, api, caplog
    ) -> None:
        # ``accept()`` runs inside a Qt slot in the application, where an
        # exception ends the process: the user's "open" must not depend on a
        # setting being remembered.
        settings = SettingsService(CountingStore(refuse=True))
        dialog = OpenSessionDialog(api, settings)
        qtbot.addWidget(dialog)
        dialog.endpoint_edit.setText("pair://x#a")
        with caplog.at_level(logging.ERROR):
            dialog.accept()
        assert dialog.result() == QDialog.DialogCode.Accepted
        assert "没有记住上次的串口设置" in caplog.text
        assert settings.get("serial.last.endpoint") == "pair://x#a"  # for this run

    def test_a_new_dialog_restores_the_last_parameters(self, qtbot, api, settings) -> None:
        first = OpenSessionDialog(api, settings)
        qtbot.addWidget(first)
        _wait_enum_done(qtbot, first)
        first.endpoint_edit.setText("/dev/cu.usbserial-1420")
        first.baud_combo.setCurrentText("230400")
        _select_data(first.parity_combo, "E", "parity")
        first.capture_checkbox.setChecked(True)
        first.accept()

        second = OpenSessionDialog(api, settings)
        qtbot.addWidget(second)
        _wait_enum_done(qtbot, second)
        assert second.endpoint_edit.text() == "/dev/cu.usbserial-1420"
        assert second.baud_combo.currentText() == "230400"
        assert second.parity_combo.currentData().value == "E"
        assert second.wants_capture() is True


class TestPortEnumeration:
    def test_ports_are_enumerated_on_a_background_thread(
        self, qtbot, api: FakeSerialApi, settings
    ) -> None:
        api.list_ports_delay_s = 0.2
        api.ports = [PortInfo(device="/dev/cu.A", description="USB Serial")]
        dialog = OpenSessionDialog(api, settings)
        qtbot.addWidget(dialog)

        assert dialog.enum_status_label.text() == "枚举中…"  # dialog init already started it
        assert not dialog.refresh_button.isEnabled()
        qtbot.waitUntil(lambda: "找到 1 个端口" in dialog.enum_status_label.text(), timeout=5000)
        assert dialog.refresh_button.isEnabled()

        index = dialog.port_combo.findData("/dev/cu.A")
        assert index >= 0
        dialog.port_combo.setCurrentIndex(index)
        assert dialog.endpoint_edit.text() == "/dev/cu.A"

    def test_refresh_button_re_enumerates(self, qtbot, dialog: OpenSessionDialog, api) -> None:
        _wait_enum_done(qtbot, dialog)
        api.ports = [PortInfo(device="COM3", description="")]
        dialog.refresh_button.click()
        qtbot.waitUntil(lambda: dialog.port_combo.findData("COM3") >= 0, timeout=5000)
        assert "找到 1 个端口" in dialog.enum_status_label.text()

    def test_enumeration_failure_is_shown(self, qtbot, api: FakeSerialApi, settings) -> None:
        api.list_ports_error = RuntimeError("扫描线程炸了")
        dialog = OpenSessionDialog(api, settings)
        qtbot.addWidget(dialog)
        qtbot.waitUntil(lambda: "枚举失败" in dialog.enum_status_label.text(), timeout=5000)
        assert "扫描线程炸了" in dialog.enum_status_label.text()
        assert dialog.refresh_button.isEnabled()
