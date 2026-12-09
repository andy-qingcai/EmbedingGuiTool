"""The "open serial port" dialog.

``api.list_ports()`` may block for seconds, so it runs on a background Python
thread and comes back through a queued Qt signal; meanwhile the dialog shows
"枚举中…". The endpoint field is the source of truth: picking a port fills it,
typing a URL (``loop://``, ``pair://x#a``, ``sim://sensor`` …) works directly.

Settings keys (prefix ``serial.last.``, see ``docs/serial-tool.md``):
``serial.last.endpoint`` ``serial.last.baudrate`` ``serial.last.bytesize``
``serial.last.parity`` ``serial.last.stopbits`` ``serial.last.flow``
``serial.last.encoding`` ``serial.last.label`` ``serial.last.capture``.
"""

from __future__ import annotations

import logging
import threading

from PyQt6.QtCore import pyqtSignal
from PyQt6.QtWidgets import (
    QCheckBox,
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
from egt.tools.serial.application.dtos import PortInfo
from egt.tools.serial.application.facade import SerialToolApi
from egt.tools.serial.domain.config import (
    BAUDRATE_PRESETS,
    BYTESIZES,
    DEFAULT_ENCODINGS,
    MAX_BAUDRATE,
    STOPBITS_CHOICES,
    FlowControl,
    Parity,
    SerialConfig,
)

_LOG = logging.getLogger(__name__)

SETTINGS_PREFIX = "serial.last."
DEFAULT_BAUDRATE = 115200
DEFAULT_ENCODING = "utf-8"

_PARITY_LABELS = (
    (Parity.NONE, "无"),
    (Parity.EVEN, "偶校验"),
    (Parity.ODD, "奇校验"),
    (Parity.MARK, "标记"),
    (Parity.SPACE, "空号"),
)
_FLOW_LABELS = (
    (FlowControl.NONE, "无"),
    (FlowControl.XON_XOFF, "XON/XOFF"),
    (FlowControl.RTS_CTS, "RTS/CTS"),
    (FlowControl.DSR_DTR, "DSR/DTR"),
)


class OpenSessionDialog(QDialog):
    """Collect a :class:`SerialConfig` (and whether to capture) from the user."""

    #: Port enumeration finished on the worker thread (list may be empty).
    ports_loaded = pyqtSignal(object)
    #: Port enumeration failed on the worker thread.
    ports_failed = pyqtSignal(str)

    def __init__(
        self,
        api: SerialToolApi,
        settings: SettingsService,
        parent: QWidget | None = None,
        *,
        force_capture: bool = False,
    ) -> None:
        super().__init__(parent)
        self.setWindowTitle("打开串口")
        self._force_capture = force_capture
        self._api = api
        self._settings = settings
        self._scanning = False

        # ---- endpoint row -----------------------------------------------------
        self.port_combo = QComboBox()
        self.port_combo.addItem("（手动输入端点）", None)
        self.port_combo.currentIndexChanged.connect(self._on_port_selected)

        self.refresh_button = QPushButton("刷新")
        self.refresh_button.clicked.connect(self.refresh_ports)

        self.enum_status_label = QLabel("")

        port_row = QHBoxLayout()
        port_row.addWidget(self.port_combo, 1)
        port_row.addWidget(self.refresh_button)

        # ---- fields -------------------------------------------------------------
        self.endpoint_edit = QLineEdit()
        self.endpoint_edit.setPlaceholderText(
            "COM3 / /dev/cu.usbserial-1420 / loop:// / pair://x#a / sim://sensor"
        )
        self.endpoint_edit.textChanged.connect(self._validate)

        self.baud_combo = QComboBox()
        self.baud_combo.setEditable(True)
        for preset in BAUDRATE_PRESETS:
            self.baud_combo.addItem(str(preset))
        self.baud_combo.setCurrentText(str(DEFAULT_BAUDRATE))
        self.baud_combo.editTextChanged.connect(self._validate)

        self.bytesize_combo = QComboBox()
        for size in BYTESIZES:
            self.bytesize_combo.addItem(str(size), size)

        self.parity_combo = QComboBox()
        for parity, label in _PARITY_LABELS:
            self.parity_combo.addItem(label, parity)

        self.stopbits_combo = QComboBox()
        for stopbits in STOPBITS_CHOICES:
            self.stopbits_combo.addItem(f"{stopbits:g}", stopbits)

        self.flow_combo = QComboBox()
        for flow, label in _FLOW_LABELS:
            self.flow_combo.addItem(label, flow)

        self.encoding_combo = QComboBox()
        for encoding in DEFAULT_ENCODINGS:
            self.encoding_combo.addItem(encoding, encoding)

        self.name_edit = QLineEdit()
        self.name_edit.setPlaceholderText("留空则使用端点名称")
        self.name_edit.textChanged.connect(self._validate)

        self.capture_checkbox = QCheckBox("打开后开始记录")
        if force_capture:
            self.capture_checkbox.setChecked(True)
            self.capture_checkbox.setEnabled(False)
            self.capture_checkbox.setToolTip(
                "设置 serial.auto_capture 为真：串口工具的会话一律落盘"
            )

        form = QFormLayout()
        form.addRow("端口", port_row)
        form.addRow("枚举状态", self.enum_status_label)
        form.addRow("端点", self.endpoint_edit)
        form.addRow("波特率", self.baud_combo)
        form.addRow("数据位", self.bytesize_combo)
        form.addRow("校验", self.parity_combo)
        form.addRow("停止位", self.stopbits_combo)
        form.addRow("流控", self.flow_combo)
        form.addRow("编码", self.encoding_combo)
        form.addRow("会话名", self.name_edit)
        form.addRow("", self.capture_checkbox)

        self.note_label = QLabel("打开串口会翻转 DTR / RTS，可能复位接在这个口上的板子。")
        self.note_label.setWordWrap(True)

        self.button_box = QDialogButtonBox(
            QDialogButtonBox.StandardButton.Ok | QDialogButtonBox.StandardButton.Cancel
        )
        self.button_box.button(QDialogButtonBox.StandardButton.Ok).setText("打开")
        self.button_box.button(QDialogButtonBox.StandardButton.Cancel).setText("取消")
        self.button_box.accepted.connect(self.accept)
        self.button_box.rejected.connect(self.reject)

        layout = QVBoxLayout(self)
        layout.addLayout(form)
        layout.addWidget(self.note_label)
        layout.addWidget(self.button_box)

        self.ports_loaded.connect(self._on_ports_loaded)
        self.ports_failed.connect(self._on_ports_failed)

        self._restore_settings()
        self._validate()
        self.refresh_ports()

    # ---- public API -----------------------------------------------------------------

    def result_config(self) -> SerialConfig:
        """The configured :class:`SerialConfig`; raises ``ConfigError`` when invalid."""
        return SerialConfig(
            endpoint=self.endpoint_edit.text().strip(),
            baudrate=int(self.baud_combo.currentText().strip() or 0),
            bytesize=int(self.bytesize_combo.currentData()),
            parity=self.parity_combo.currentData(),
            stopbits=float(self.stopbits_combo.currentData()),
            flow_control=self.flow_combo.currentData(),
            encoding=str(self.encoding_combo.currentData()),
            label=self.name_edit.text().strip() or None,
        )

    def wants_capture(self) -> bool:
        """Whether the user asked to start recording right after opening."""
        return True if self._force_capture else self.capture_checkbox.isChecked()

    # ---- port enumeration -----------------------------------------------------------

    def refresh_ports(self) -> None:
        """Run ``api.list_ports()`` on a background thread; results arrive via signal."""
        if self._scanning:
            return
        self._scanning = True
        self.refresh_button.setEnabled(False)
        self.enum_status_label.setText("枚举中…")
        thread = threading.Thread(target=self._scan_ports, daemon=True)
        thread.start()

    def _scan_ports(self) -> None:
        try:
            ports = self._api.list_ports()
        except Exception as exc:  # noqa: BLE001 - reported via signal, never raised into Qt
            self.ports_failed.emit(str(exc))
        else:
            self.ports_loaded.emit(ports)

    def _on_ports_loaded(self, ports: list[PortInfo]) -> None:
        self._scanning = False
        self.refresh_button.setEnabled(True)
        current = self.port_combo.currentData()
        self.port_combo.blockSignals(True)
        self.port_combo.clear()
        self.port_combo.addItem("（手动输入端点）", None)
        for port in ports:
            self.port_combo.addItem(port.display_name, port.device)
        if isinstance(current, str):
            index = self.port_combo.findData(current)
            if index >= 0:
                self.port_combo.setCurrentIndex(index)
        self.port_combo.blockSignals(False)
        self.enum_status_label.setText(
            f"找到 {len(ports)} 个端口" if ports else "未发现端口，可手动输入"
        )

    def _on_ports_failed(self, message: str) -> None:
        self._scanning = False
        self.refresh_button.setEnabled(True)
        self.enum_status_label.setText(f"枚举失败：{message}")

    def _on_port_selected(self, _index: int) -> None:
        device = self.port_combo.currentData()
        if isinstance(device, str) and device:
            self.endpoint_edit.setText(device)

    # ---- validation / persistence ------------------------------------------------------

    def _validate(self) -> None:
        ok = bool(self.endpoint_edit.text().strip())
        if ok:
            try:
                baud = int(self.baud_combo.currentText().strip())
            except ValueError:
                ok = False
            else:
                ok = 0 < baud <= MAX_BAUDRATE
        self.button_box.button(QDialogButtonBox.StandardButton.Ok).setEnabled(ok)

    def accept(self) -> None:
        self._save_settings()
        super().accept()

    def _restore_settings(self) -> None:
        self.endpoint_edit.setText(str(self._settings.get(f"{SETTINGS_PREFIX}endpoint", "")))
        self.baud_combo.setCurrentText(
            str(self._settings.get(f"{SETTINGS_PREFIX}baudrate", DEFAULT_BAUDRATE))
        )
        self._select(self.bytesize_combo, self._settings.get(f"{SETTINGS_PREFIX}bytesize", 8))
        self._select(
            self.parity_combo, self._settings.get(f"{SETTINGS_PREFIX}parity", Parity.NONE.value)
        )
        self._select(self.stopbits_combo, self._settings.get(f"{SETTINGS_PREFIX}stopbits", 1.0))
        self._select(
            self.flow_combo, self._settings.get(f"{SETTINGS_PREFIX}flow", FlowControl.NONE.value)
        )
        self._select(
            self.encoding_combo, self._settings.get(f"{SETTINGS_PREFIX}encoding", DEFAULT_ENCODING)
        )
        self.name_edit.setText(str(self._settings.get(f"{SETTINGS_PREFIX}label", "")))
        if not self._force_capture:
            self.capture_checkbox.setChecked(
                bool(self._settings.get(f"{SETTINGS_PREFIX}capture", False))
            )

    def _save_settings(self) -> None:
        """Remember the request; it holds for this run even where it cannot be saved.

        This runs inside ``accept()``, i.e. inside a Qt slot: an exception
        raised here would end the application, so a store that cannot be
        written is logged and the session is opened all the same.
        """
        wanted = {
            "endpoint": self.endpoint_edit.text().strip(),
            "baudrate": int(self.baud_combo.currentText().strip()),
            "bytesize": int(self.bytesize_combo.currentData()),
            "parity": self.parity_combo.currentData().value,
            "stopbits": float(self.stopbits_combo.currentData()),
            "flow": self.flow_combo.currentData().value,
            "encoding": str(self.encoding_combo.currentData()),
            "label": self.name_edit.text().strip(),
            "capture": self.capture_checkbox.isChecked(),
        }
        for key, value in wanted.items():
            try:
                self._settings.set(f"{SETTINGS_PREFIX}{key}", value)
            except SettingsError as exc:
                _LOG.error("没有记住上次的串口设置（%s），本次打开不受影响：%s", key, exc)

    @staticmethod
    def _select(combo: QComboBox, value: object) -> None:
        """Pick the item whose user data equals ``value`` (str-enum aware)."""
        index = combo.findData(value)
        if index < 0:
            for candidate in range(combo.count()):
                if combo.itemData(candidate) == value:
                    index = candidate
                    break
        if index >= 0:
            combo.setCurrentIndex(index)
