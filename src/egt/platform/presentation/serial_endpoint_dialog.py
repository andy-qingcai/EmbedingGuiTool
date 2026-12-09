"""The reusable "open a serial endpoint" dialog of the workbench.

Two tools (plot, heatmap) used to carry a near-identical copy of this dialog.
It contains no tool logic: it collects an endpoint, a baudrate and an optional
label, enumerates ports on a background thread, and says that opening flips
DTR/RTS. A tool supplies its own settings prefix and wording and never opens
anything from here - the pane asks the facade, which asks the serial service.

The dialog is typed against a tiny protocol (``list_serial_ports`` /
``is_endpoint_busy``); it knows no tool facade, and the platform still imports
no tool.
"""

from __future__ import annotations

import logging
import threading
from typing import Protocol

from PyQt6 import sip
from PyQt6.QtCore import pyqtSignal
from PyQt6.QtWidgets import (
    QComboBox,
    QDialog,
    QDialogButtonBox,
    QFormLayout,
    QHBoxLayout,
    QLabel,
    QLineEdit,
    QPushButton,
    QVBoxLayout,
    QWidget,
)

from egt.platform.application.settings import SettingsError, SettingsService
from egt.shared.sources.model import SourcePort

DEFAULT_BAUDRATE = 115200

#: Offered baudrates; the field stays editable for anything else.
BAUDRATES = (9600, 19200, 38400, 57600, 115200, 230400, 460800, 921600, 1_000_000, 2_000_000)

_LOG = logging.getLogger(__name__)


class SerialEndpointApi(Protocol):
    """What the dialog needs from a tool's facade (both expose it unchanged)."""

    def list_serial_ports(self) -> list[SourcePort]: ...

    def is_endpoint_busy(self, endpoint: str) -> bool: ...


class SerialEndpointDialog(QDialog):
    """Collect an endpoint, a baudrate and a label for a tool's ``open_serial``."""

    #: Port enumeration finished on the worker thread (a list of SourcePort, may be empty).
    ports_loaded = pyqtSignal(object)
    #: Port enumeration failed on the worker thread.
    ports_failed = pyqtSignal(str)

    def __init__(
        self,
        api: SerialEndpointApi,
        settings: SettingsService | None = None,
        *,
        settings_prefix: str,
        title: str,
        endpoint_placeholder: str = "COM3 / /dev/cu.usbserial-1420",
        label_placeholder: str = "可选：数据源栏里显示的名字",
        thread_name: str = "source-port-scan",
        parent: QWidget | None = None,
    ) -> None:
        super().__init__(parent)
        self.setWindowTitle(title)
        self._api = api
        self._settings = settings if settings is not None else SettingsService()
        self._prefix = settings_prefix
        self._thread_name = thread_name
        self._scanning = False
        self._started = False

        # ---- port row ------------------------------------------------------------
        self.port_combo = QComboBox()
        self.port_combo.addItem("（手动输入地址）", None)
        self.port_combo.currentIndexChanged.connect(self._on_port_selected)

        self.refresh_button = QPushButton("刷新")
        self.refresh_button.clicked.connect(self.refresh_ports)

        self.enum_status_label = QLabel("")

        port_row = QHBoxLayout()
        port_row.addWidget(self.port_combo, 1)
        port_row.addWidget(self.refresh_button)

        # ---- fields ---------------------------------------------------------------
        self.endpoint_edit = QLineEdit()
        self.endpoint_edit.setPlaceholderText(endpoint_placeholder)
        self.endpoint_edit.textChanged.connect(self._validate)

        self.baud_combo = QComboBox()
        self.baud_combo.setEditable(True)
        for preset in BAUDRATES:
            self.baud_combo.addItem(str(preset))
        self.baud_combo.setCurrentText(str(DEFAULT_BAUDRATE))
        self.baud_combo.editTextChanged.connect(self._validate)

        self.label_edit = QLineEdit()
        self.label_edit.setPlaceholderText(label_placeholder)
        self.label_edit.textChanged.connect(self._validate)

        self.busy_label = QLabel()
        self.busy_label.setWordWrap(True)

        self.error_label = QLabel()
        self.error_label.setWordWrap(True)
        self.error_label.hide()

        self.note_label = QLabel("打开串口会翻转 DTR / RTS，可能复位接在这个口上的板子。")
        self.note_label.setWordWrap(True)

        form = QFormLayout()
        form.addRow("串口地址", self.endpoint_edit)
        form.addRow("波特率", self.baud_combo)
        form.addRow("名称", self.label_edit)

        self._buttons = QDialogButtonBox(
            QDialogButtonBox.StandardButton.Ok | QDialogButtonBox.StandardButton.Cancel
        )
        self._buttons.button(QDialogButtonBox.StandardButton.Ok).setText("打开")
        self._buttons.button(QDialogButtonBox.StandardButton.Cancel).setText("取消")
        self._buttons.accepted.connect(self.accept)
        self._buttons.rejected.connect(self.reject)

        layout = QVBoxLayout(self)
        layout.addLayout(port_row)
        layout.addWidget(self.enum_status_label)
        layout.addLayout(form)
        layout.addWidget(self.busy_label)
        layout.addWidget(self.note_label)
        layout.addWidget(self.error_label)
        layout.addWidget(self._buttons)

        self.ports_loaded.connect(self._on_ports_loaded)
        self.ports_failed.connect(self._on_ports_failed)
        self._restore()
        self._validate()

    # ---- result -------------------------------------------------------------------

    @property
    def endpoint(self) -> str:
        return self.endpoint_edit.text().strip()

    @property
    def baudrate(self) -> int | None:
        """The typed baudrate, or ``None`` when it is not a positive integer."""
        return self._parse_baudrate(self.baud_combo.currentText())

    @staticmethod
    def _parse_baudrate(text: str) -> int | None:
        """A positive integer within nine digits; the digit limit keeps ``int`` safe.

        Python refuses to convert very long digit strings (3.11+), and the
        conversion used to run inside a Qt slot: a pasted number took the
        whole application down.
        """
        text = text.strip()
        if not text.isdigit() or len(text) > 9:
            return None
        value = int(text)
        return value if value > 0 else None

    @property
    def label(self) -> str | None:
        return self.label_edit.text().strip() or None

    # ---- lifecycle ----------------------------------------------------------------

    def showEvent(self, event) -> None:  # noqa: N802 - Qt override
        super().showEvent(event)
        if not self._started:
            self._started = True
            self.refresh_ports()

    def accept(self) -> None:  # noqa: N802 - Qt override
        self._validate()
        if self.error_label.isVisible():
            return
        self._save()
        super().accept()

    def _restore(self) -> None:
        # A settings file is the user's to edit: a value of the wrong shape is
        # taken as absent, never a reason for the dialog to fail.
        endpoint = self._settings.get(self._prefix + "endpoint", "")
        self.endpoint_edit.setText(endpoint if isinstance(endpoint, str) else "")
        label = self._settings.get(self._prefix + "label", "")
        self.label_edit.setText(label if isinstance(label, str) else "")
        stored = self._settings.get(self._prefix + "baudrate", DEFAULT_BAUDRATE)
        baudrate = (
            self._parse_baudrate(stored)
            if isinstance(stored, str)
            else stored
            if isinstance(stored, int) and not isinstance(stored, bool) and stored > 0
            else None
        )
        self.baud_combo.setCurrentText(str(baudrate or DEFAULT_BAUDRATE))

    def _save(self) -> None:
        """Remember the request; it holds for this run even where it cannot be saved."""
        for key, value in (
            ("endpoint", self.endpoint),
            ("baudrate", self.baudrate or DEFAULT_BAUDRATE),
            ("label", self.label or ""),
        ):
            try:
                self._settings.set(self._prefix + key, value)
            except SettingsError as exc:
                _LOG.error("没有记住上次的串口设置（%s），本次打开不受影响：%s", key, exc)

    # ---- validation ----------------------------------------------------------------

    def _validate(self) -> None:
        problem = ""
        if not self.endpoint:
            problem = "请输入串口地址"
        elif self.baudrate is None:
            problem = "波特率必须是正整数"
        self.error_label.setText(problem)
        self.error_label.setVisible(bool(problem))
        ok = self._buttons.button(QDialogButtonBox.StandardButton.Ok)
        ok.setEnabled(not problem)
        try:
            busy = bool(self.endpoint) and self._api.is_endpoint_busy(self.endpoint)
            self.busy_label.setText("这个端口已被另一个会话占用，打开会失败。" if busy else "")
        except Exception as exc:  # noqa: BLE001 - reported where the user types
            self.busy_label.setText(f"无法确认端口状态：{exc}")

    # ---- port enumeration (background thread -> signals) ----------------------------

    def refresh_ports(self) -> None:
        if self._scanning:
            return
        self._scanning = True
        self.refresh_button.setEnabled(False)
        self.enum_status_label.setText("枚举中…")
        self.port_combo.blockSignals(True)
        self.port_combo.clear()
        self.port_combo.addItem("（手动输入地址）", None)
        self.port_combo.blockSignals(False)

        def work() -> None:
            try:
                ports = self._api.list_serial_ports()
            except Exception as exc:  # noqa: BLE001 - every failure must be visible
                if not sip.isdeleted(self):  # the dialog may be gone by now
                    self.ports_failed.emit(str(exc))
            else:
                if not sip.isdeleted(self):
                    self.ports_loaded.emit(ports)

        threading.Thread(target=work, daemon=True, name=self._thread_name).start()

    def _on_ports_loaded(self, ports: object) -> None:
        self._scanning = False
        self.refresh_button.setEnabled(True)
        self.port_combo.blockSignals(True)
        self.port_combo.clear()
        self.port_combo.addItem("（手动输入地址）", None)
        listed = (
            [port for port in ports if isinstance(port, SourcePort)]
            if isinstance(ports, list)
            else []
        )
        for port in listed:
            self.port_combo.addItem(
                port.device if not port.description else f"{port.device} - {port.description}",
                port.device,
            )
        self.port_combo.blockSignals(False)
        self.enum_status_label.setText(
            f"找到 {len(listed)} 个串口" if listed else "没有找到串口：可以手动输入地址"
        )

    def _on_ports_failed(self, message: str) -> None:
        self._scanning = False
        self.refresh_button.setEnabled(True)
        self.enum_status_label.setText(f"枚举串口失败：{message}（可以手动输入地址）")

    def _on_port_selected(self, index: int) -> None:
        device = self.port_combo.itemData(index)
        if device:
            self.endpoint_edit.setText(str(device))
