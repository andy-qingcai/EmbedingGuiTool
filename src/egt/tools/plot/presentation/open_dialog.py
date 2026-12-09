"""The "open a serial port for the 绘图" dialog: a thin wrapper.

The dialog itself is a platform UI utility
(:class:`egt.platform.presentation.serial_endpoint_dialog.SerialEndpointDialog`):
it only collects an endpoint, a baudrate and a label, enumerates ports on a
background thread, and opens nothing. This module supplies the plot tool's
settings prefix and wording, and keeps the long-standing import path.
"""

from __future__ import annotations

from PyQt6.QtWidgets import QWidget

from egt.platform.presentation.serial_endpoint_dialog import (
    DEFAULT_BAUDRATE,
    SerialEndpointDialog,
)
from egt.tools.plot.application.facade import PlotApi

SETTINGS_PREFIX = "plot.last."

__all__ = ["DEFAULT_BAUDRATE", "OpenSerialDialog", "SETTINGS_PREFIX"]


class OpenSerialDialog(SerialEndpointDialog):
    """Collect an endpoint, a baudrate and a label for ``PlotApi.open_serial``."""

    def __init__(
        self,
        api: PlotApi,
        settings=None,  # noqa: ANN001 - SettingsService, kept as the old signature
        parent: QWidget | None = None,
    ) -> None:
        super().__init__(
            api,
            settings,
            settings_prefix=SETTINGS_PREFIX,
            title="打开串口（绘图）",
            endpoint_placeholder="COM3 / /dev/cu.usbserial-1420 / sim://sensor",
            label_placeholder="可选：曲线表与数据源栏里显示的名字",
            thread_name="plot-port-scan",
            parent=parent,
        )
