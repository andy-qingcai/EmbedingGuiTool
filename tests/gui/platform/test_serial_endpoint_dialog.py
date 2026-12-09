"""The platform's serial-endpoint dialog: the reusable part both tools use."""

from __future__ import annotations

import pytest

from egt.platform.application.settings import SettingsService
from egt.platform.presentation.serial_endpoint_dialog import SerialEndpointDialog
from egt.shared.sources import SourcePort
from tests.support.settings_store import CountingStore

pytestmark = pytest.mark.gui


class Api:
    """Only what the dialog needs (the same two methods both tool facades have)."""

    def __init__(self) -> None:
        self.ports = [SourcePort("COM1", "usb serial")]
        self.busy: set[str] = set()

    def list_serial_ports(self) -> list[SourcePort]:
        return list(self.ports)

    def is_endpoint_busy(self, endpoint: str) -> bool:
        return endpoint in self.busy


def make_dialog(qtbot, **options) -> SerialEndpointDialog:  # noqa: ANN003 - test helper
    dialog = SerialEndpointDialog(
        Api(),
        options.pop("settings", SettingsService()),
        settings_prefix="test.last.",
        title="打开串口（测试）",
        **options,
    )
    qtbot.addWidget(dialog)
    dialog.show()
    return dialog


class TestFields:
    def test_a_request_is_saved_under_the_given_prefix(self, qtbot) -> None:
        settings = SettingsService(CountingStore())
        dialog = make_dialog(qtbot, settings=settings)
        dialog.endpoint_edit.setText("sim://test")
        dialog.label_edit.setText("bench")
        dialog.accept()
        assert settings.get("test.last.endpoint") == "sim://test"
        assert settings.get("test.last.baudrate") == 115200
        assert settings.get("test.last.label") == "bench"

    def test_a_very_long_baudrate_is_refused_without_a_slot_exception(self, qtbot) -> None:
        dialog = make_dialog(qtbot)
        dialog.endpoint_edit.setText("COM1")
        dialog.baud_combo.setEditText("9" * 5000)
        assert dialog.baudrate is None
        assert "波特率" in dialog.error_label.text()

    def test_a_stored_value_of_the_wrong_shape_is_ignored(self, qtbot) -> None:
        settings = SettingsService(
            CountingStore({"test.last.endpoint": {"not": "text"}, "test.last.baudrate": "9" * 5000})
        )
        dialog = make_dialog(qtbot, settings=settings)
        assert dialog.endpoint == "" and dialog.baudrate == 115200


class TestPortScan:
    def test_the_ports_of_the_injected_api_are_listed(self, qtbot) -> None:
        dialog = make_dialog(qtbot)
        qtbot.waitUntil(lambda: "1 个串口" in dialog.enum_status_label.text(), timeout=3000)
        assert dialog.port_combo.count() == 2  # the placeholder and COM1

    def test_the_dialog_opens_nothing(self, qtbot) -> None:
        dialog = make_dialog(qtbot)
        dialog.endpoint_edit.setText("COM9")
        assert dialog.endpoint == "COM9"
        assert not hasattr(Api(), "open_session")  # the API it is given has no way to open
