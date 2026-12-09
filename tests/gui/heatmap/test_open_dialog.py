"""OpenSerialDialog tests: what it collects, what it refuses, the port scan."""

from __future__ import annotations

import logging
import threading

import pytest
from PyQt6.QtWidgets import QDialog

from egt.platform.application.settings import SettingsService
from egt.tools.heatmap.application.dtos import SourcePort
from egt.tools.heatmap.application.ports import SourceError
from egt.tools.heatmap.presentation.open_dialog import SETTINGS_PREFIX, OpenSerialDialog
from tests.gui.heatmap.fake_api import FakeHeatmapApi
from tests.support.settings_store import CountingStore

pytestmark = pytest.mark.gui


def make_dialog(qtbot, *, settings: SettingsService | None = None, api=None) -> OpenSerialDialog:
    dialog = OpenSerialDialog(api or FakeHeatmapApi(), settings)
    qtbot.addWidget(dialog)
    dialog.show()  # showing starts the port scan, like in the application
    return dialog


def settled(qtbot, dialog: OpenSerialDialog) -> None:
    qtbot.waitUntil(lambda: "枚举中" not in dialog.enum_status_label.text(), timeout=3000)


class TestFields:
    def test_the_last_request_is_restored_from_the_settings(self, qtbot) -> None:
        settings = SettingsService(
            defaults={
                SETTINGS_PREFIX + "endpoint": "COM7",
                SETTINGS_PREFIX + "baudrate": 230400,
                SETTINGS_PREFIX + "label": "gps",
            }
        )
        dialog = make_dialog(qtbot, settings=settings)
        assert dialog.endpoint == "COM7"
        assert dialog.baudrate == 230400
        assert dialog.label == "gps"

    def test_defaults_without_settings(self, qtbot) -> None:
        dialog = make_dialog(qtbot)
        assert dialog.endpoint == ""
        assert dialog.baudrate == 115200
        assert dialog.label is None

    def test_whitespace_is_stripped_and_an_empty_label_is_none(self, qtbot) -> None:
        dialog = make_dialog(qtbot)
        dialog.endpoint_edit.setText("  COM3\t")
        dialog.label_edit.setText("   ")
        assert dialog.endpoint == "COM3"
        assert dialog.label is None

    def test_a_very_long_baudrate_is_refused_without_a_slot_exception(self, qtbot) -> None:
        # 3.11+ refuses to convert very long digit strings; the conversion used
        # to run inside a Qt slot, where that exception aborts the process.
        dialog = make_dialog(qtbot)
        dialog.endpoint_edit.setText("COM3")
        dialog.baud_combo.setEditText("9" * 5000)
        assert dialog.baudrate is None
        assert "波特率" in dialog.error_label.text()

    def test_a_stored_baudrate_of_the_wrong_shape_is_ignored(self, qtbot) -> None:
        settings = SettingsService(
            CountingStore(
                {
                    SETTINGS_PREFIX + "endpoint": {"not": "text"},
                    SETTINGS_PREFIX + "baudrate": "9" * 5000,
                    SETTINGS_PREFIX + "label": 5,
                }
            )
        )
        dialog = make_dialog(qtbot, settings=settings)
        assert dialog.endpoint == ""
        assert dialog.label is None
        assert dialog.baudrate == 115200  # the default, not a 5000-digit number

    def test_a_baudrate_must_be_a_positive_integer(self, qtbot) -> None:
        dialog = make_dialog(qtbot)
        dialog.endpoint_edit.setText("COM3")
        for text, expected in (("9600", 9600), (" 115200 ", 115200), ("abc", None), ("0", None)):
            dialog.baud_combo.setEditText(text)
            assert dialog.baudrate == expected, text


class TestAccept:
    def test_an_empty_endpoint_cannot_be_accepted(self, qtbot) -> None:
        settings = SettingsService()
        dialog = make_dialog(qtbot, settings=settings)
        dialog.endpoint_edit.setText("")
        assert dialog.error_label.text() == "请输入串口地址"
        assert dialog.error_label.isVisible()
        dialog.accept()
        assert dialog.result() != QDialog.DialogCode.Accepted
        assert settings.get(SETTINGS_PREFIX + "endpoint") is None  # nothing was saved

    def test_a_bad_baudrate_cannot_be_accepted(self, qtbot) -> None:
        dialog = make_dialog(qtbot)
        dialog.endpoint_edit.setText("COM3")
        dialog.baud_combo.setEditText("fast")
        assert dialog.error_label.text() == "波特率必须是正整数"
        dialog.accept()
        assert dialog.result() != QDialog.DialogCode.Accepted

    def test_a_valid_request_is_accepted_and_remembered(self, qtbot) -> None:
        settings = SettingsService()
        dialog = make_dialog(qtbot, settings=settings)
        dialog.endpoint_edit.setText("sim://matrix")
        dialog.baud_combo.setEditText("115200")
        dialog.label_edit.setText("bench")
        assert dialog.error_label.isHidden()
        dialog.accept()
        assert dialog.result() == QDialog.DialogCode.Accepted
        assert settings.get(SETTINGS_PREFIX + "endpoint") == "sim://matrix"
        assert settings.get(SETTINGS_PREFIX + "baudrate") == 115200
        assert settings.get(SETTINGS_PREFIX + "label") == "bench"

    def test_a_settings_store_that_cannot_be_written_does_not_stop_the_open(
        self, qtbot, caplog
    ) -> None:
        # ``accept()`` runs inside a Qt slot in the application, where an
        # exception ends the process: the user's "open" must not depend on a
        # setting being remembered.
        settings = SettingsService(CountingStore(refuse=True))
        dialog = make_dialog(qtbot, settings=settings)
        dialog.endpoint_edit.setText("sim://matrix")
        with caplog.at_level(logging.ERROR):
            dialog.accept()
        assert dialog.result() == QDialog.DialogCode.Accepted
        assert "没有记住上次的串口设置" in caplog.text
        assert settings.get(SETTINGS_PREFIX + "endpoint") == "sim://matrix"  # for this run

    def test_the_dialog_opens_nothing_itself(self, qtbot) -> None:
        api = FakeHeatmapApi()
        make_dialog(qtbot, api=api)
        assert api.opened == []
        assert api.requests.count("list_serial_ports") <= 1


class TestPortScan:
    def test_ports_are_listed_once_the_scan_finishes(self, qtbot) -> None:
        api = FakeHeatmapApi()
        api.ports = [SourcePort("COM3", "usb serial"), SourcePort("COM7")]
        dialog = make_dialog(qtbot, api=api)
        settled(qtbot, dialog)
        combo = dialog.port_combo
        assert combo.count() == 3  # the manual item plus the two ports
        assert combo.itemText(1) == "COM3 - usb serial"
        assert combo.itemText(2) == "COM7"
        assert combo.itemData(1) == "COM3"
        assert "找到 2 个串口" in dialog.enum_status_label.text()
        assert dialog.refresh_button.isEnabled()

    def test_no_ports_is_said_and_typing_still_works(self, qtbot) -> None:
        dialog = make_dialog(qtbot)
        settled(qtbot, dialog)
        assert "没有找到串口" in dialog.enum_status_label.text()
        dialog.endpoint_edit.setText("loop://")
        assert dialog.error_label.isHidden()

    def test_a_failed_scan_is_reported_and_typing_still_works(self, qtbot) -> None:
        api = FakeHeatmapApi()
        api.list_ports_error = SourceError("枚举串口失败：permission denied")
        dialog = make_dialog(qtbot, api=api)
        settled(qtbot, dialog)
        assert "枚举串口失败：permission denied" in dialog.enum_status_label.text()
        dialog.endpoint_edit.setText("COM3")
        dialog.accept()
        assert dialog.result() == QDialog.DialogCode.Accepted

    def test_picking_a_port_fills_the_endpoint(self, qtbot) -> None:
        api = FakeHeatmapApi()
        api.ports = [SourcePort("COM3", "usb serial")]
        dialog = make_dialog(qtbot, api=api)
        settled(qtbot, dialog)
        dialog.port_combo.setCurrentIndex(1)
        assert dialog.endpoint == "COM3"

    def test_a_refresh_is_ignored_while_a_scan_is_running(self, qtbot) -> None:
        gate = threading.Event()
        started = threading.Event()

        class Gated(FakeHeatmapApi):
            def list_serial_ports(self) -> list[SourcePort]:
                started.set()
                gate.wait(3)
                return super().list_serial_ports()

        api = Gated()
        dialog = make_dialog(qtbot, api=api)
        assert started.wait(2)
        dialog.refresh_ports()
        dialog.refresh_ports()
        gate.set()
        settled(qtbot, dialog)
        assert api.requests.count("list_serial_ports") == 1  # the two extra asks were ignored
        assert "没有找到串口" in dialog.enum_status_label.text()

    def test_a_busy_port_is_pointed_out(self, qtbot) -> None:
        api = FakeHeatmapApi()
        api.busy = {"COM3"}
        dialog = make_dialog(qtbot, api=api)
        dialog.endpoint_edit.setText("COM3")
        assert "已被另一个会话占用" in dialog.busy_label.text()
        assert dialog.error_label.isHidden()  # a warning, not a refusal
        dialog.endpoint_edit.setText("COM9")
        assert dialog.busy_label.text() == ""

    def test_the_dtr_rts_warning_is_shown(self, qtbot) -> None:
        dialog = make_dialog(qtbot)
        assert "DTR / RTS" in dialog.note_label.text()
