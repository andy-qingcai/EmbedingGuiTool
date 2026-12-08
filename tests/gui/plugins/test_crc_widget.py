"""GUI tests for the CRC tool: widget behaviour and module lifecycle.

Runs on the offscreen Qt platform (see ``tests/conftest.py``); the real
workbench shell is replaced by :class:`FakeToolHost`, so this suite never
depends on ``MainWindow``.
"""

from __future__ import annotations

import pytest
from PyQt6.QtCore import Qt
from PyQt6.QtWidgets import QApplication
from pytestqt.qtbot import QtBot

from egt.platform.presentation.api import ToolHost
from egt.plugins.crc.domain.crc import compute, format_result, get_model
from egt.plugins.crc.presentation.module import CrcToolModule
from egt.plugins.crc.presentation.widget import CrcWidget
from tests.gui.plugins.fake_host import FakeToolHost

pytestmark = pytest.mark.gui

_MODBUS_FRAME = "01 03 00 00 00 0A"
_EXPECTED_MODBUS_FRAME_CRC = 0xCDC5  # wire tail "C5 CD" (low byte first)


@pytest.fixture
def widget(qtbot: QtBot) -> CrcWidget:
    w = CrcWidget()
    qtbot.addWidget(w)
    return w


class TestCrcWidget:
    def test_modbus_frame_result_and_endianness(self, widget: CrcWidget) -> None:
        widget._model_combo.setCurrentText("CRC-16/MODBUS")
        widget._input_edit.setPlainText(_MODBUS_FRAME)

        assert widget.current_error() == ""
        assert widget.current_result() == format_result(_EXPECTED_MODBUS_FRAME_CRC, 16)
        # Little-endian bytes go at the end of the frame (low byte first).
        assert widget._little_edit.text() == "C5 CD"
        assert widget._big_edit.text() == "CD C5"

    def test_default_algorithm_is_modbus(self, widget: CrcWidget) -> None:
        widget._input_edit.setPlainText(_MODBUS_FRAME)
        assert widget.current_result() == format_result(_EXPECTED_MODBUS_FRAME_CRC, 16)

    def test_invalid_input_shows_error_and_clears_result(self, widget: CrcWidget) -> None:
        widget._input_edit.setPlainText("01 02")
        assert widget.current_result() != ""

        widget._input_edit.setPlainText("GG")
        assert widget.current_error() != ""
        assert widget.current_result() == ""

        widget._input_edit.setPlainText("ABC")  # odd digit count
        assert widget.current_error() != ""
        assert widget.current_result() == ""

        widget._input_edit.setPlainText("0x01")  # recovers
        assert widget.current_error() == ""
        assert widget.current_result() != ""

    def test_ascii_mode_computes_utf8_bytes(self, widget: CrcWidget) -> None:
        widget._ascii_check.setChecked(True)
        widget._input_edit.setPlainText("123456789")
        assert widget.current_result() == "4B37"  # published Modbus check value
        # Non-ASCII text is encoded as UTF-8 before hashing.
        widget._input_edit.setPlainText("温度")
        expected = compute(get_model("CRC-16/MODBUS"), "温度".encode())
        assert widget.current_result() == format_result(expected, 16)

    def test_copy_button_puts_result_on_clipboard(
        self, widget: CrcWidget, qtbot: QtBot
    ) -> None:
        widget._input_edit.setPlainText(_MODBUS_FRAME)
        expected = widget.current_result()
        assert expected

        qtbot.mouseClick(widget._copy_button, Qt.MouseButton.LeftButton)
        assert QApplication.clipboard().text() == expected


class TestCrcToolModule:
    def test_descriptor_values(self) -> None:
        descriptor = CrcToolModule().descriptor
        assert descriptor.id == "crc"
        assert descriptor.name == "CRC 计算"
        assert descriptor.description

    def test_activate_deactivate_lifecycle(self, qtbot: QtBot) -> None:
        module = CrcToolModule()
        host = FakeToolHost(tool_id="crc")
        assert isinstance(host, ToolHost)  # the double satisfies the runtime protocol

        module.activate(host)
        assert host.added == ["crc.main"]
        spec = host.specs["crc.main"]
        assert spec.title == "CRC 计算"
        assert isinstance(spec.widget, CrcWidget)
        qtbot.addWidget(spec.widget)

        module.deactivate()
        assert host.removed == ["crc.main"]
        assert not host.has_pane("crc.main")

        module.deactivate()  # idempotent
        assert host.removed == ["crc.main"]

    def test_deactivate_before_activate_is_safe(self) -> None:
        CrcToolModule().deactivate()

    def test_user_closed_pane_then_deactivate_does_not_remove_twice(self) -> None:
        module = CrcToolModule()
        host = FakeToolHost()
        module.activate(host)

        host.close_pane("crc.main")  # simulate the user closing the pane
        assert host.removed == ["crc.main"]

        module.deactivate()  # shell-side teardown: nothing left to remove
        assert host.removed == ["crc.main"]

    def test_reactivate_after_deactivate_uses_fresh_host(self) -> None:
        module = CrcToolModule()
        first = FakeToolHost()
        module.activate(first)
        module.deactivate()

        second = FakeToolHost()
        module.activate(second)
        assert second.added == ["crc.main"]
        assert isinstance(second.specs["crc.main"].widget, CrcWidget)
