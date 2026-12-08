"""CRC calculator widget: live CRC over hex or UTF-8 text input.

Qt is allowed only in this layer; all computation goes through the pure
domain functions and the shared-kernel hex codec.
"""

from __future__ import annotations

from PyQt6.QtWidgets import (
    QApplication,
    QCheckBox,
    QComboBox,
    QHBoxLayout,
    QLabel,
    QLineEdit,
    QPlainTextEdit,
    QPushButton,
    QVBoxLayout,
    QWidget,
)

from egt.plugins.crc.domain.crc import CATALOG, CrcModel, compute, format_result
from egt.shared.codecs import HexFormatError, format_hex, parse_hex

_ERROR_COLOR = "#c62828"  # red used for validation failures
_DEFAULT_MODEL_NAME = "CRC-16/MODBUS"  # most common for serial-frame work


class CrcWidget(QWidget):
    """Live CRC calculator.

    Input is hex text (tolerant separators / ``0x`` prefixes, parsed by
    :func:`egt.shared.codecs.parse_hex`) or, with the ASCII toggle checked, the
    raw input encoded as UTF-8. Invalid hex shows a red hint and clears the
    results; valid input recomputes on every edit.
    """

    def __init__(self, parent: QWidget | None = None) -> None:
        super().__init__(parent)
        self._models: tuple[CrcModel, ...] = CATALOG

        self._input_label = QLabel("输入数据（十六进制）", self)
        self._input_edit = QPlainTextEdit(self)
        self._input_edit.setPlaceholderText("例：01 03 00 00 00 0A")
        self._ascii_check = QCheckBox("按 ASCII 文本计算", self)
        self._ascii_check.setToolTip("勾选后，输入框内容整体按 UTF-8 编码后参与计算")

        self._model_combo = QComboBox(self)
        self._model_combo.addItems([model.name for model in self._models])
        default_index = self._model_combo.findText(_DEFAULT_MODEL_NAME)
        if default_index >= 0:
            self._model_combo.setCurrentIndex(default_index)

        self._result_edit = QLineEdit(self)
        self._result_edit.setReadOnly(True)
        self._copy_button = QPushButton("复制", self)
        self._copy_button.setToolTip("把计算结果复制到剪贴板")

        self._little_edit = QLineEdit(self)
        self._little_edit.setReadOnly(True)
        self._big_edit = QLineEdit(self)
        self._big_edit.setReadOnly(True)

        self._error_label = QLabel("", self)
        self._error_label.setStyleSheet(f"color: {_ERROR_COLOR};")
        self._error_label.setWordWrap(True)

        model_row = QHBoxLayout()
        model_row.addWidget(QLabel("算法", self))
        model_row.addWidget(self._model_combo, stretch=1)

        result_row = QHBoxLayout()
        result_row.addWidget(QLabel("计算结果", self))
        result_row.addWidget(self._result_edit, stretch=1)
        result_row.addWidget(self._copy_button)

        little_row = QHBoxLayout()
        little_row.addWidget(QLabel("小端（低字节在前）", self))
        little_row.addWidget(self._little_edit, stretch=1)

        big_row = QHBoxLayout()
        big_row.addWidget(QLabel("大端（高字节在前）", self))
        big_row.addWidget(self._big_edit, stretch=1)

        layout = QVBoxLayout(self)
        layout.addWidget(self._input_label)
        layout.addWidget(self._input_edit)
        layout.addWidget(self._ascii_check)
        layout.addLayout(model_row)
        layout.addLayout(result_row)
        layout.addWidget(QLabel("结果大小端预览（可直接追加到帧尾）", self))
        layout.addLayout(little_row)
        layout.addLayout(big_row)
        layout.addWidget(self._error_label)
        layout.addStretch(1)

        self._input_edit.textChanged.connect(self._recalculate)
        self._ascii_check.toggled.connect(self._on_mode_changed)
        self._model_combo.currentIndexChanged.connect(self._recalculate)
        self._copy_button.clicked.connect(self._copy_result)

        self._recalculate()

    def current_result(self) -> str:
        """Current formatted CRC text; empty when the input is empty or invalid."""
        return self._result_edit.text()

    def current_error(self) -> str:
        """Current validation hint shown to the user; empty when input is valid."""
        return self._error_label.text()

    def _recalculate(self) -> None:
        text = self._input_edit.toPlainText()
        error = ""
        if self._ascii_check.isChecked():
            data = text.encode()  # UTF-8, per the toggle's tooltip
        else:
            try:
                data = parse_hex(text)
            except HexFormatError as exc:
                data = b""
                # Shared-kernel error detail is English; the framing is UI copy.
                error = f"无法解析十六进制输入：{exc}"

        self._error_label.setText(error)
        if error or not data:
            self._result_edit.setText("")
            self._little_edit.setText("")
            self._big_edit.setText("")
            return

        model = self._models[self._model_combo.currentIndex()]
        value = compute(model, data)
        size = (model.width + 7) // 8
        self._result_edit.setText(format_result(value, model.width))
        self._little_edit.setText(format_hex(value.to_bytes(size, "little")))
        self._big_edit.setText(format_hex(value.to_bytes(size, "big")))

    def _on_mode_changed(self, checked: bool) -> None:
        self._input_label.setText("输入数据（ASCII 文本）" if checked else "输入数据（十六进制）")
        self._recalculate()

    def _copy_result(self) -> None:
        text = self._result_edit.text()
        if text:
            QApplication.clipboard().setText(text)
