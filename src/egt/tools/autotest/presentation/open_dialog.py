"""The "open a serial port for 产测自动化" dialog: a thin wrapper.

The dialog itself is the platform's reusable
:class:`~egt.platform.presentation.serial_endpoint_dialog.SerialEndpointDialog`;
this module only supplies the tool's settings prefix and wording.
"""

from __future__ import annotations

from PyQt6.QtWidgets import QWidget

from egt.platform.presentation.serial_endpoint_dialog import (
    DEFAULT_BAUDRATE,
    SerialEndpointDialog,
)
from egt.tools.autotest.application.facade import AutotestApi

SETTINGS_PREFIX = "autotest.last."

__all__ = ["DEFAULT_BAUDRATE", "OpenSerialDialog", "SETTINGS_PREFIX"]


class OpenSerialDialog(SerialEndpointDialog):
    """Collect an endpoint, a baudrate and a label for ``AutotestApi.open_serial``."""

    def __init__(
        self,
        api: AutotestApi,
        settings=None,  # noqa: ANN001 - SettingsService
        parent: QWidget | None = None,
    ) -> None:
        super().__init__(
            api,
            settings,
            settings_prefix=SETTINGS_PREFIX,
            title="打开串口（产测自动化）",
            endpoint_placeholder="COM3 / /dev/cu.usbserial-1420 / sim://echo",
            label_placeholder="可选：会话列表里显示的名字",
            thread_name="autotest-port-scan",
            parent=parent,
        )
