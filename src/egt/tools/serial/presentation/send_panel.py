"""The send panel of one session: text/HEX input, line endings, timed resend.

Encoding comes from the session config via :meth:`SendPanel.set_encoding` -
the panel never owns codec policy, it only uses the domain helpers
(``encode_text``, ``egt.shared.codecs.parse_hex``). Sending itself goes through
the ``send_requested(bytes)`` signal; the session view decides what to call.
"""

from __future__ import annotations

from PyQt6.QtCore import Qt, QTimer, pyqtSignal
from PyQt6.QtGui import QColor, QKeyEvent, QPalette
from PyQt6.QtWidgets import (
    QCheckBox,
    QComboBox,
    QHBoxLayout,
    QLabel,
    QLineEdit,
    QPlainTextEdit,
    QPushButton,
    QSpinBox,
    QVBoxLayout,
    QWidget,
)

from egt.shared.codecs import HexFormatError, parse_hex
from egt.tools.serial.domain.codecs import LineEnding, encode_text

MIN_REPEAT_INTERVAL_MS = 20
MAX_HISTORY = 50
_HEX_MODE = "hex"
_TEXT_MODE = "text"


class _SendTextEdit(QPlainTextEdit):
    """Text editor with serial-console key semantics.

    Enter sends (when the "Enter 发送" box is checked), Ctrl+Enter always sends,
    Shift+Enter inserts a newline.
    """

    enter_send = pyqtSignal()

    def __init__(self, parent: QWidget | None = None) -> None:
        super().__init__(parent)
        self.enter_sends_enabled = True

    def keyPressEvent(self, event: QKeyEvent) -> None:  # noqa: N802 - Qt override
        key = event.key()
        if key in (Qt.Key.Key_Return, Qt.Key.Key_Enter):
            modifiers = event.modifiers()
            if modifiers & Qt.KeyboardModifier.ControlModifier:
                self.enter_send.emit()
                event.accept()
                return
            if modifiers & Qt.KeyboardModifier.ShiftModifier:
                super().keyPressEvent(event)  # a plain newline
                return
            if self.enter_sends_enabled:
                self.enter_send.emit()
                event.accept()
                return
        super().keyPressEvent(event)


class SendPanel(QWidget):
    """Compose and send payloads to one session."""

    #: The payload is ready (bytes, line ending already included for text mode).
    send_requested = pyqtSignal(bytes)

    def __init__(self, parent: QWidget | None = None) -> None:
        super().__init__(parent)
        self._encoding = "utf-8"
        self._can_send = True
        self._history: list[tuple[str, str]] = []
        self._repeat_payload: bytes | None = None
        self._repeat_remaining = 0

        # ---- row 1: format / line ending / enter-send / encoding -------------
        self.format_combo = QComboBox()
        self.format_combo.addItem("文本", _TEXT_MODE)
        self.format_combo.addItem("HEX", _HEX_MODE)
        self.format_combo.setToolTip("文本按会话编码发送；HEX 按十六进制字节发送（不追加行结束符）")

        self.ending_combo = QComboBox()
        for ending in LineEnding:
            label = ending.label or "无"
            self.ending_combo.addItem(label, ending)
        self.ending_combo.setCurrentIndex(1)  # LF, the serial-monitor default

        self.enter_send_checkbox = QCheckBox("Enter 发送")
        self.enter_send_checkbox.setChecked(True)
        self.enter_send_checkbox.toggled.connect(self._on_enter_send_toggled)

        self.encoding_label = QLabel("编码 utf-8")
        self.encoding_label.setToolTip("编码跟随会话配置，可在打开串口时选择")

        top_row = QHBoxLayout()
        top_row.addWidget(self.format_combo)
        top_row.addWidget(QLabel("行结束符"))
        top_row.addWidget(self.ending_combo)
        top_row.addWidget(self.enter_send_checkbox)
        top_row.addStretch(1)
        top_row.addWidget(self.encoding_label)

        # ---- input area -------------------------------------------------------
        self.text_edit = _SendTextEdit()
        self.text_edit.setPlaceholderText("要发送的文本（Ctrl+Enter 总是发送，Shift+Enter 换行）")
        self.text_edit.setFixedHeight(56)
        self.text_edit.enter_send.connect(self._send_from_input)

        self.hex_edit = QLineEdit()
        self.hex_edit.setPlaceholderText("十六进制字节，如 01 A0 FF（可含空格/逗号/0x 前缀）")
        self.hex_edit.textChanged.connect(self._update_hex_status)

        self.hex_status_label = QLabel("")

        # ---- row 3: send / repeat / history -----------------------------------
        self.send_button = QPushButton("发送")
        self.send_button.setDefault(True)
        self.send_button.clicked.connect(self._send_from_input)

        self.interval_spin = QSpinBox()
        self.interval_spin.setRange(MIN_REPEAT_INTERVAL_MS, 3_600_000)
        self.interval_spin.setValue(1000)
        self.interval_spin.setSuffix(" ms")
        self.interval_spin.setToolTip(f"定时重发间隔，下限 {MIN_REPEAT_INTERVAL_MS} ms")
        self.interval_spin.valueChanged.connect(self._on_interval_changed)

        self.count_spin = QSpinBox()
        self.count_spin.setRange(0, 1_000_000)
        self.count_spin.setValue(0)
        self.count_spin.setSpecialValueText("无限")
        self.count_spin.setToolTip("重发次数；0 表示一直重发，直到手动停止")

        self.repeat_button = QPushButton("开始重发")
        self.repeat_button.setCheckable(True)
        self.repeat_button.toggled.connect(self._on_repeat_toggled)

        self.history_combo = QComboBox()
        self.history_combo.setToolTip("发送历史（最近 50 条），选择即回填")
        self.history_combo.setInsertPolicy(QComboBox.InsertPolicy.NoInsert)
        self.history_combo.activated.connect(self._on_history_activated)

        send_row = QHBoxLayout()
        send_row.addWidget(self.send_button)
        send_row.addWidget(QLabel("历史"))
        send_row.addWidget(self.history_combo, 1)

        repeat_row = QHBoxLayout()
        repeat_row.addWidget(QLabel("定时重发"))
        repeat_row.addWidget(self.interval_spin)
        repeat_row.addWidget(QLabel("×"))
        repeat_row.addWidget(self.count_spin)
        repeat_row.addWidget(self.repeat_button)
        repeat_row.addStretch(1)

        layout = QVBoxLayout(self)
        layout.setContentsMargins(0, 0, 0, 0)
        layout.addLayout(top_row)
        layout.addWidget(self.text_edit)
        layout.addWidget(self.hex_edit)
        layout.addWidget(self.hex_status_label)
        layout.addLayout(send_row)
        layout.addLayout(repeat_row)

        self.repeat_timer = QTimer(self)
        self.repeat_timer.timeout.connect(self._on_repeat_tick)

        self.format_combo.currentIndexChanged.connect(self._on_format_changed)
        self.ending_combo.currentIndexChanged.connect(lambda _index: self._update_send_enabled())
        self.text_edit.textChanged.connect(self._update_send_enabled)
        self._on_format_changed(self.format_combo.currentIndex())
        self._update_send_enabled()

    # ---- configuration ---------------------------------------------------------

    def set_encoding(self, encoding: str) -> None:
        """Text payloads are encoded with the session's codec."""
        self._encoding = encoding
        self.encoding_label.setText(f"编码 {encoding}")

    def set_enabled_for_state(self, can_send: bool) -> None:
        """Enable input only while the session can actually send (state OPEN)."""
        self._can_send = can_send
        for widget in (
            self.format_combo,
            self.ending_combo,
            self.text_edit,
            self.hex_edit,
            self.send_button,
            self.interval_spin,
            self.count_spin,
            self.history_combo,
        ):
            widget.setEnabled(can_send)
        if not can_send:
            self.repeat_button.setChecked(False)
        self.repeat_button.setEnabled(can_send)
        self._update_send_enabled()

    # ---- payload ---------------------------------------------------------------

    def current_payload(self) -> bytes | None:
        """Bytes the panel would send now; ``None`` when the input is invalid."""
        if self.format_combo.currentData() == _HEX_MODE:
            try:
                return parse_hex(self.hex_edit.text())
            except HexFormatError:
                return None
        ending = self.ending_combo.currentData()
        return encode_text(self.text_edit.toPlainText(), self._encoding, ending)

    def history_size(self) -> int:
        return len(self._history)

    def clear_history(self) -> None:
        self._history.clear()
        self.history_combo.clear()

    # ---- internals ----------------------------------------------------------------

    def _send_from_input(self) -> None:
        payload = self.current_payload()
        if not payload:
            return
        self.send_requested.emit(payload)
        self._push_history()

    def _push_history(self) -> None:
        if self.format_combo.currentData() == _HEX_MODE:
            entry = (_HEX_MODE, self.hex_edit.text())
            display = f"HEX | {entry[1]}"
        else:
            entry = (_TEXT_MODE, self.text_edit.toPlainText())
            display = entry[1].replace("\n", "\\n")
            display = display if len(display) <= 40 else display[:39] + "…"
        if entry in self._history:
            self._history.remove(entry)
        self._history.append(entry)
        del self._history[:-MAX_HISTORY]
        self.history_combo.blockSignals(True)
        self.history_combo.clear()
        for mode, text in self._history:
            if mode == _HEX_MODE:
                self.history_combo.addItem(f"HEX | {text}")
            else:
                short = text.replace("\n", "\\n")
                self.history_combo.addItem(short if len(short) <= 40 else short[:39] + "…")
        self.history_combo.blockSignals(False)

    def _on_history_activated(self, index: int) -> None:
        if not 0 <= index < len(self._history):
            return
        mode, text = self._history[index]
        if mode == _HEX_MODE:
            self.format_combo.setCurrentIndex(self.format_combo.findData(_HEX_MODE))
            self.hex_edit.setText(text)
        else:
            self.format_combo.setCurrentIndex(self.format_combo.findData(_TEXT_MODE))
            self.text_edit.setPlainText(text)

    def _on_enter_send_toggled(self, checked: bool) -> None:
        self.text_edit.enter_sends_enabled = checked

    def _on_format_changed(self, _index: int) -> None:
        is_hex = self.format_combo.currentData() == _HEX_MODE
        self.text_edit.setVisible(not is_hex)
        self.hex_edit.setVisible(is_hex)
        self.ending_combo.setEnabled(not is_hex and self._can_send)
        if is_hex:
            self._update_hex_status(self.hex_edit.text())
        self._update_send_enabled()

    def _update_hex_status(self, text: str) -> None:
        """Live HEX validation: byte count, or the reason the input is invalid."""
        if self.format_combo.currentData() != _HEX_MODE:
            return
        try:
            data = parse_hex(text)
        except HexFormatError as exc:
            self.hex_status_label.setText(f"HEX 无效：{exc}")
            self._set_label_error(self.hex_status_label, True)
        else:
            self.hex_status_label.setText(f"共 {len(data)} 字节" if data else "")
            self._set_label_error(self.hex_status_label, False)
        self._update_send_enabled()

    def _update_send_enabled(self) -> None:
        payload = self.current_payload() if self._can_send else None
        self.send_button.setEnabled(self._can_send and bool(payload))

    def _set_label_error(self, label: QLabel, is_error: bool) -> None:
        palette = label.palette()
        color = QColor("#cf222e") if is_error else self.palette().windowText().color()
        palette.setColor(QPalette.ColorRole.WindowText, color)
        label.setPalette(palette)

    # ---- timed resend -----------------------------------------------------------

    def _on_repeat_toggled(self, checked: bool) -> None:
        if checked:
            payload = self.current_payload()
            if not payload:
                self.repeat_button.setChecked(False)
                return
            self._repeat_payload = payload
            self._repeat_remaining = self.count_spin.value()
            self.repeat_button.setText("停止重发")
            self.repeat_timer.setInterval(self.interval_spin.value())
            self.repeat_timer.start()
            self.send_button.setEnabled(False)
            self.text_edit.setEnabled(False)
            self.hex_edit.setEnabled(False)
        else:
            self.repeat_timer.stop()
            self._repeat_payload = None
            self.repeat_button.setText("开始重发")
            self.text_edit.setEnabled(self._can_send)
            self.hex_edit.setEnabled(self._can_send)
            self._update_send_enabled()

    def _on_repeat_tick(self) -> None:
        payload = self._repeat_payload
        if payload is None:
            self.repeat_button.setChecked(False)
            return
        self.send_requested.emit(payload)
        if self._repeat_remaining > 0:
            self._repeat_remaining -= 1
            if self._repeat_remaining == 0:
                self.repeat_button.setChecked(False)

    def _on_interval_changed(self, value: int) -> None:
        if self.repeat_timer.isActive():
            self.repeat_timer.setInterval(max(value, MIN_REPEAT_INTERVAL_MS))
