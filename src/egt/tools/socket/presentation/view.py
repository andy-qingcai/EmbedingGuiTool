"""The socket debugger pane: mode/address controls, log, send box, status.

All requests go through the injected :class:`NetApi`; every call that can
raise is wrapped so nothing escapes a Qt slot. The pane never opens a socket
by itself and never reads the network: it composes an endpoint on a button
click and renders the events the module forwards.
"""

from __future__ import annotations

from collections.abc import Callable

from PyQt6.QtCore import Qt
from PyQt6.QtGui import QFontDatabase, QTextCursor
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
from egt.tools.socket.application.dtos import (
    Endpoint,
    NetMessage,
    NetMode,
    NetSnapshot,
    NetState,
)
from egt.tools.socket.application.facade import NetApi
from egt.tools.socket.presentation.render import (
    DisplayFormat,
    MessageBuffer,
    format_message,
)

DEFAULT_HOST = "127.0.0.1"
DEFAULT_PORT = 9000
_MAX_BLOCKS = 20_000

_LOOPBACK_HINT = "服务端监听与 UDP 绑定只允许 127.0.0.1 / localhost / ::1"
_CLIENT_HINT = "可填写主机名或 IP 地址"
_SEND_FORMAT_TEXT = "text"
_SEND_FORMAT_HEX = "hex"
_ENDING_BYTES = {"none": b"", "lf": b"\n", "crlf": b"\r\n"}


class SocketPane(QWidget):
    """One connection's pane: everything the user needs for a quick socket session."""

    def __init__(
        self,
        api: NetApi,
        parent: QWidget | None = None,
        *,
        on_new_connection: Callable[[], None] | None = None,
    ) -> None:
        super().__init__(parent)
        self._api = api
        self._on_new_connection = on_new_connection
        self._buffer = MessageBuffer()
        self._display = DisplayFormat.TEXT
        self._snapshot = NetSnapshot()

        # ---- connection row ---------------------------------------------------
        self.mode_combo = QComboBox()
        for mode in NetMode:
            self.mode_combo.addItem(mode.label, mode)
        self.mode_combo.setToolTip("选择连接方式；服务端与 UDP 绑定只允许本机回环地址")

        self.host_edit = QLineEdit(DEFAULT_HOST)
        self.host_edit.setMinimumWidth(140)
        self.host_edit.setToolTip(_CLIENT_HINT)

        self.port_spin = QSpinBox()
        self.port_spin.setRange(1, 65_535)
        self.port_spin.setValue(DEFAULT_PORT)
        self.port_spin.setToolTip("端口 1–65535")

        self.action_button = QPushButton("连接")
        self.action_button.setDefault(True)
        self.action_button.clicked.connect(self._on_action)

        self.disconnect_button = QPushButton("断开")
        self.disconnect_button.clicked.connect(self._on_disconnect)

        self.badge = QLabel("未连接")
        self.badge.setAlignment(Qt.AlignmentFlag.AlignCenter)
        self.badge.setMinimumWidth(92)

        connection_row = QHBoxLayout()
        connection_row.addWidget(QLabel("模式"))
        connection_row.addWidget(self.mode_combo)
        connection_row.addWidget(QLabel("地址"))
        connection_row.addWidget(self.host_edit, 1)
        connection_row.addWidget(QLabel("端口"))
        connection_row.addWidget(self.port_spin)
        connection_row.addWidget(self.action_button)
        connection_row.addWidget(self.disconnect_button)
        connection_row.addWidget(self.badge)

        # ---- log toolbar ------------------------------------------------------
        self.display_combo = QComboBox()
        for display in DisplayFormat:
            self.display_combo.addItem(display.label, display)
        self.display_combo.setToolTip("接收区的显示格式（切换后重绘已有的行）")

        self.timestamp_checkbox = QCheckBox("时间戳")
        self.timestamp_checkbox.setChecked(True)
        self.timestamp_checkbox.toggled.connect(self._on_render_option_changed)

        self.auto_scroll_checkbox = QCheckBox("自动滚动")
        self.auto_scroll_checkbox.setChecked(True)
        self.auto_scroll_checkbox.toggled.connect(self._on_auto_scroll_toggled)

        self.new_button = QPushButton("新建连接")
        self.new_button.setToolTip("再开一个独立的 TCP/UDP 会话（新面板，同时可见）")
        self.new_button.setEnabled(on_new_connection is not None)
        self.new_button.clicked.connect(self._on_new_connection_clicked)

        self.clear_button = QPushButton("清屏")
        self.clear_button.clicked.connect(self._on_clear)

        log_row = QHBoxLayout()
        log_row.addWidget(QLabel("显示"))
        log_row.addWidget(self.display_combo)
        log_row.addWidget(self.timestamp_checkbox)
        log_row.addWidget(self.auto_scroll_checkbox)
        log_row.addStretch(1)
        log_row.addWidget(self.new_button)
        log_row.addWidget(self.clear_button)

        self.receive_view = QPlainTextEdit()
        self.receive_view.setReadOnly(True)
        self.receive_view.setLineWrapMode(QPlainTextEdit.LineWrapMode.NoWrap)
        self.receive_view.setMaximumBlockCount(_MAX_BLOCKS)
        self.receive_view.setFont(QFontDatabase.systemFont(QFontDatabase.SystemFont.FixedFont))
        self.receive_view.setPlaceholderText("收到的数据、发出的数据和工具提示会显示在这里")

        # ---- send area ---------------------------------------------------------
        self.send_format_combo = QComboBox()
        self.send_format_combo.addItem("文本", _SEND_FORMAT_TEXT)
        self.send_format_combo.addItem("HEX", _SEND_FORMAT_HEX)
        self.send_format_combo.currentIndexChanged.connect(self._on_send_format_changed)

        self.ending_combo = QComboBox()
        for label, key in (("无", "none"), ("LF", "lf"), ("CRLF", "crlf")):
            self.ending_combo.addItem(label, key)
        self.ending_combo.setToolTip("发送文本/HEX 之后追加的行结束符")

        self.send_button = QPushButton("发送")
        self.send_button.clicked.connect(self._on_send)

        send_row = QHBoxLayout()
        send_row.addWidget(QLabel("发送"))
        send_row.addWidget(self.send_format_combo)
        send_row.addWidget(QLabel("行结束符"))
        send_row.addWidget(self.ending_combo)
        send_row.addStretch(1)
        send_row.addWidget(self.send_button)

        self.send_edit = QPlainTextEdit()
        self.send_edit.setFixedHeight(64)
        self.send_edit.setPlaceholderText(
            "要发送的文本；HEX 模式如 01 A0 FF（可含空格/逗号/0x 前缀）"
        )

        # ---- status ------------------------------------------------------------
        self.status_label = QLabel("")
        self.status_label.setWordWrap(True)
        self.error_label = QLabel("")
        self.error_label.setWordWrap(True)
        self.error_label.setStyleSheet("QLabel { color: #cf222e; }")

        layout = QVBoxLayout(self)
        layout.addLayout(connection_row)
        layout.addLayout(log_row)
        layout.addWidget(self.receive_view, 1)
        layout.addLayout(send_row)
        layout.addWidget(self.send_edit)
        layout.addWidget(self.status_label)
        layout.addWidget(self.error_label)

        self.mode_combo.currentIndexChanged.connect(self._on_mode_changed)
        self.display_combo.currentIndexChanged.connect(self._on_display_changed)
        self._on_mode_changed(self.mode_combo.currentIndex())
        self._apply_enabled()
        self._update_status()

    # ---- rendering options ------------------------------------------------------

    def display_format(self) -> DisplayFormat:
        value = self.display_combo.currentData()
        return value if isinstance(value, DisplayFormat) else DisplayFormat.TEXT

    def set_display_format(self, display: DisplayFormat) -> None:
        """Select the receive format and re-render the retained log."""
        index = self.display_combo.findData(display)
        if index >= 0:
            self.display_combo.setCurrentIndex(index)

    def show_timestamp(self) -> bool:
        return self.timestamp_checkbox.isChecked()

    # ---- events from the module (GUI thread) -----------------------------------

    def apply_message(self, message: NetMessage) -> None:
        """Append one log line and render it in the current format."""
        self._buffer.append(message)
        self._append_line(
            format_message(message, self._display, show_timestamp=self.show_timestamp())
        )
        self._update_status()

    def apply_snapshot(self, snapshot: NetSnapshot) -> None:
        """Apply state, endpoint, counters and the last error (idempotent)."""
        self._snapshot = snapshot
        if snapshot.mode is not None:
            index = self.mode_combo.findData(snapshot.mode)
            if index >= 0 and index != self.mode_combo.currentIndex():
                blocked = self.mode_combo.blockSignals(True)
                self.mode_combo.setCurrentIndex(index)
                self.mode_combo.blockSignals(blocked)
        if snapshot.endpoint is not None:
            if self.host_edit.text() != snapshot.endpoint.host:
                self.host_edit.setText(snapshot.endpoint.host)
            if self.port_spin.value() != snapshot.endpoint.port:
                self.port_spin.setValue(snapshot.endpoint.port)
        self._update_badge(snapshot)
        self.error_label.setText(snapshot.error or "")
        self._apply_enabled()
        self._update_status()

    def show_overflow(self, dropped: int) -> None:
        """Say that the display bridge lost events (the data itself was never queued)."""
        if dropped > 0:
            self._append_line(f"SYS 界面队列溢出，丢失 {dropped} 条显示事件")

    def clear_log(self) -> None:
        """Clear the visible log and the buffer (cumulative RX/TX counters stay)."""
        self._buffer.clear()
        self.receive_view.clear()
        self._update_status()

    # ---- snapshot ---------------------------------------------------------------

    def snapshot(self) -> NetSnapshot:
        return self._snapshot

    # ---- slots: connection ------------------------------------------------------

    def _current_mode(self) -> NetMode:
        value = self.mode_combo.currentData()
        return value if isinstance(value, NetMode) else NetMode.TCP_CLIENT

    def _on_mode_changed(self, _index: int) -> None:
        mode = self._current_mode()
        self.action_button.setText(mode.action_label)
        self.host_edit.setToolTip(_LOOPBACK_HINT if mode.binds else _CLIENT_HINT)
        self._show_error("")
        self._apply_enabled()
        self._update_status()

    def _on_action(self) -> None:
        mode = self._current_mode()
        try:
            endpoint = Endpoint(self.host_edit.text(), self.port_spin.value())
        except Exception as exc:  # noqa: BLE001 - a slot must not let it escape
            self._show_error(str(exc))
            return
        try:
            if mode is NetMode.TCP_CLIENT:
                self._api.connect(endpoint)
            elif mode is NetMode.TCP_SERVER:
                self._api.listen(endpoint)
            else:
                self._api.bind(endpoint)
        except Exception as exc:  # noqa: BLE001 - a slot must not let it escape
            self._show_error(str(exc))
            return
        self._show_error("")

    def _on_disconnect(self) -> None:
        try:
            self._api.disconnect()
        except Exception as exc:  # noqa: BLE001 - a slot must not let it escape
            self._show_error(str(exc))

    def _on_new_connection_clicked(self) -> None:
        callback = self._on_new_connection
        if callback is None:
            return
        try:
            callback()
        except Exception as exc:  # noqa: BLE001 - a slot must not let it escape
            self._show_error(f"新建连接失败：{exc}")

    # ---- slots: send ------------------------------------------------------------

    def _payload(self) -> bytes:
        text = self.send_edit.toPlainText()
        if self.send_format_combo.currentData() == _SEND_FORMAT_HEX:
            try:
                data = parse_hex(text)
            except HexFormatError as exc:
                raise ValueError(f"HEX 格式错误：{exc}") from exc
        else:
            data = text.encode("utf-8", errors="replace")
        ending = _ENDING_BYTES.get(self.ending_combo.currentData(), b"")
        return data + ending

    def _on_send(self) -> None:
        try:
            payload = self._payload()
        except Exception as exc:  # noqa: BLE001 - a slot must not let it escape
            self._show_error(str(exc))
            return
        if not payload:
            self._show_error("发送内容为空")
            return
        try:
            self._api.send(payload)
        except Exception as exc:  # noqa: BLE001 - a slot must not let it escape
            self._show_error(str(exc))
            return
        self._show_error("")

    def _on_send_format_changed(self, _index: int) -> None:
        if self.send_format_combo.currentData() == _SEND_FORMAT_HEX:
            self.send_edit.setPlaceholderText("十六进制字节，如 01 A0 FF（可含空格/逗号/0x 前缀）")
        else:
            self.send_edit.setPlaceholderText("要发送的文本（UTF-8 编码）")

    # ---- slots: rendering -------------------------------------------------------

    def _on_display_changed(self, _index: int) -> None:
        self._display = self.display_format()
        self._rerender_all()

    def _on_render_option_changed(self, _checked: bool) -> None:
        self._rerender_all()

    def _on_auto_scroll_toggled(self, checked: bool) -> None:
        if checked:
            scrollbar = self.receive_view.verticalScrollBar()
            scrollbar.setValue(scrollbar.maximum())

    def _on_clear(self) -> None:
        self.clear_log()

    # ---- internals --------------------------------------------------------------

    def _show_error(self, message: str) -> None:
        self.error_label.setText(message)

    def _apply_enabled(self) -> None:
        active = self._snapshot.is_active
        self.mode_combo.setEnabled(not active)
        self.host_edit.setEnabled(not active)
        self.port_spin.setEnabled(not active)
        self.action_button.setEnabled(not active)
        self.action_button.setText(self._current_mode().action_label)
        self.disconnect_button.setEnabled(active)
        self.send_button.setEnabled(self._snapshot.can_send)

    def _update_badge(self, snapshot: NetSnapshot) -> None:
        if snapshot.state is NetState.IDLE:
            text = "失败" if snapshot.error else "未连接"
            color = "#cf222e" if snapshot.error else "#6e7781"
        elif snapshot.state is NetState.CONNECTING:
            text, color = "连接中…", "#bf8700"
        elif snapshot.state is NetState.LISTENING:
            text, color = "监听中", "#0969da"
        elif snapshot.mode is NetMode.UDP:
            text, color = "UDP 已绑定", "#1a7f37"
        else:
            text, color = "已连接", "#1a7f37"
        self.badge.setText(text)
        self.badge.setStyleSheet(
            f"QLabel {{ color: white; background: {color}; "
            "border-radius: 9px; padding: 2px 10px; }"
        )

    def _update_status(self) -> None:
        snapshot = self._snapshot
        parts = [f"RX {snapshot.rx_bytes} B", f"TX {snapshot.tx_bytes} B"]
        if snapshot.peer:
            parts.append(f"对端 {snapshot.peer}")
        if snapshot.mode is not None:
            parts.append(snapshot.mode.label)
        if snapshot.endpoint is not None:
            parts.append(str(snapshot.endpoint))
        if self._buffer.dropped:
            parts.append(f"日志已淘汰 {self._buffer.dropped} 条")
        self.status_label.setText(" · ".join(parts))

    def _append_line(self, text: str) -> None:
        scrollbar = self.receive_view.verticalScrollBar()
        previous = scrollbar.value()
        cursor = QTextCursor(self.receive_view.document())
        cursor.movePosition(QTextCursor.MoveOperation.End)
        cursor.insertText(text + "\n")
        if self.auto_scroll_checkbox.isChecked():
            scrollbar.setValue(scrollbar.maximum())
        else:
            scrollbar.setValue(previous)

    def _rerender_all(self) -> None:
        lines = [
            format_message(message, self._display, show_timestamp=self.show_timestamp())
            for message in self._buffer.messages
        ]
        self.receive_view.setPlainText("\n".join(lines))
        if self.auto_scroll_checkbox.isChecked():
            scrollbar = self.receive_view.verticalScrollBar()
            scrollbar.setValue(scrollbar.maximum())
