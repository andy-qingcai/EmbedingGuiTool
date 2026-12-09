"""One session's pane: control strip, receive log, send panel, status bar.

Everything that changes session behaviour goes through the injected
:class:`SerialToolApi` facade - this widget holds no session logic of its own.
Failures raised by ``api.*`` are shown verbatim in Chinese in the status area;
nothing is swallowed. Display-only state (mode, timestamp, pause, scroll) lives
in the :class:`ReceiveView` and survives snapshots.
"""

from __future__ import annotations

from collections.abc import Sequence

from PyQt6.QtCore import Qt, pyqtSignal
from PyQt6.QtGui import QColor, QPalette
from PyQt6.QtWidgets import (
    QCheckBox,
    QComboBox,
    QFileDialog,
    QHBoxLayout,
    QLabel,
    QPushButton,
    QSizePolicy,
    QVBoxLayout,
    QWidget,
)

from egt.tools.serial.application.dtos import SessionSnapshot
from egt.tools.serial.application.facade import SerialToolApi
from egt.tools.serial.domain.stream import FramingMode, StreamRecord
from egt.tools.serial.presentation.formatters import (
    DisplayMode,
    format_rate_bps,
)
from egt.tools.serial.presentation.receive_view import ReceiveView
from egt.tools.serial.presentation.send_panel import SendPanel

_STATE_BADGES = {
    "open": "● 已打开",
    "opening": "打开中…",
    "closing": "关闭中…",
    "closed": "已关闭",
}
_STATE_COLORS = {
    "open": "#1a7f37",
    "opening": "#9a6700",
    "closing": "#9a6700",
    "closed": "#6e7781",
    "error": "#cf222e",
}


class SessionView(QWidget):
    """The dockable pane for one serial session."""

    #: The user asked to close this session (the module performs the api call).
    close_requested = pyqtSignal(str)

    def __init__(
        self,
        snapshot: SessionSnapshot,
        api: SerialToolApi,
        parent: QWidget | None = None,
    ) -> None:
        super().__init__(parent)
        self._api = api
        self._snapshot = snapshot

        # ---- middle / bottom (created first: the strip wires into them) ------------
        self.receive_view = ReceiveView()
        self.send_panel = SendPanel()
        self.send_panel.send_requested.connect(self._on_send_requested)
        self.receive_view.auto_scroll_changed.connect(self._on_auto_scroll_changed)

        # ---- control strip -----------------------------------------------------
        self.status_badge = QLabel()
        self.endpoint_label = QLabel()
        self.endpoint_label.setToolTip(snapshot.config.endpoint)
        # The full endpoint/baud/encoding line is long; it may shrink and is
        # elided in apply_snapshot. The tooltip keeps every character reachable.
        self.endpoint_label.setSizePolicy(
            QSizePolicy.Policy.Ignored, QSizePolicy.Policy.Preferred
        )
        self.endpoint_label.setMinimumWidth(0)

        self.framing_combo = QComboBox()
        self.framing_combo.addItem("分帧：按块", FramingMode.CHUNK)
        self.framing_combo.addItem("分帧：按行", FramingMode.LINE)
        self.framing_combo.currentIndexChanged.connect(self._on_framing_changed)

        self.display_combo = QComboBox()
        self.display_combo.addItem("文本", DisplayMode.TEXT)
        self.display_combo.addItem("HEX", DisplayMode.HEX)
        self.display_combo.addItem("混合", DisplayMode.MIXED)
        self.display_combo.currentIndexChanged.connect(self._on_display_changed)

        self.timestamp_checkbox = QCheckBox("时间戳")
        self.timestamp_checkbox.setChecked(True)
        self.timestamp_checkbox.toggled.connect(self._on_timestamp_toggled)

        self.autoscroll_checkbox = QCheckBox("自动滚动")
        self.autoscroll_checkbox.setChecked(True)
        self.autoscroll_checkbox.toggled.connect(self._on_autoscroll_toggled)

        self.pause_checkbox = QCheckBox("暂停显示")
        self.pause_checkbox.toggled.connect(self._on_pause_toggled)
        self.pause_checkbox.setToolTip("暂停期间数据照常进入缓冲，只是不上屏；恢复时全部补渲染")

        self.clear_button = QPushButton("清屏")
        self.clear_button.clicked.connect(self.receive_view.clear)

        self.export_button = QPushButton("导出…")
        self.export_button.clicked.connect(self._on_export)

        self.capture_checkbox = QCheckBox("落盘")
        self.capture_checkbox.toggled.connect(self._on_capture_toggled)
        self.capture_checkbox.setToolTip("把该会话的原始字节与文本落盘到工作区 sessions 目录")

        self.close_button = QPushButton("关闭串口")
        self.close_button.clicked.connect(self._on_close_clicked)

        # Two short rows instead of one long one: several sessions sit side by
        # side (PanePlacement.SPLIT), and the single row asked for ~1000 px.
        top_info = QHBoxLayout()
        top_info.addWidget(self.status_badge)
        top_info.addWidget(self.endpoint_label)
        top_info.addStretch(1)
        top_info.addWidget(self.pause_checkbox)
        top_info.addWidget(self.clear_button)
        top_info.addWidget(self.close_button)
        top_controls = QHBoxLayout()
        top_controls.addWidget(self.framing_combo)
        top_controls.addWidget(self.display_combo)
        top_controls.addWidget(self.timestamp_checkbox)
        top_controls.addWidget(self.autoscroll_checkbox)
        top_controls.addWidget(self.export_button)
        top_controls.addWidget(self.capture_checkbox)
        top_controls.addStretch(1)
        top = QVBoxLayout()
        top.setContentsMargins(0, 0, 0, 0)
        top.addLayout(top_info)
        top.addLayout(top_controls)

        # ---- status bar -----------------------------------------------------------
        self.state_label = QLabel()
        self.rx_label = QLabel("RX 0 字节（0 B/s）")
        self.tx_label = QLabel("TX 0 字节（0 B/s）")
        self.capture_label = QLabel("记录：未落盘")
        self.drop_label = QLabel("丢弃 0 条")
        self.error_label = QLabel()
        self.error_label.setWordWrap(True)
        self.error_label.hide()
        bottom = QHBoxLayout()
        bottom.addWidget(self.state_label)
        bottom.addWidget(self.rx_label)
        bottom.addWidget(self.tx_label)
        bottom.addWidget(self.capture_label)
        bottom.addWidget(self.drop_label)
        bottom.addStretch(1)

        layout = QVBoxLayout(self)
        layout.addLayout(top)
        layout.addWidget(self.receive_view, 1)
        layout.addWidget(self.send_panel)
        layout.addWidget(self.error_label)
        layout.addLayout(bottom)

        self.apply_snapshot(snapshot)

    # ---- properties ---------------------------------------------------------------

    @property
    def session_id(self) -> str:
        return self._snapshot.session_id

    @property
    def pane_id(self) -> str:
        """Dock pane identity used by the workbench shell."""
        return f"serial.session.{self._snapshot.session_id}"

    @property
    def snapshot(self) -> SessionSnapshot:
        return self._snapshot

    # ---- data in -------------------------------------------------------------------

    def apply_records(self, records: Sequence[StreamRecord]) -> None:
        """Append processed records to the receive log and refresh the drop counter."""
        self.receive_view.append_records(records)
        self.drop_label.setText(f"丢弃 {self.receive_view.dropped_records} 条")

    def apply_snapshot(self, snapshot: SessionSnapshot) -> None:
        """Refresh every state-derived control from ``snapshot``."""
        self._snapshot = snapshot
        config = snapshot.config
        self._set_badge(snapshot)

        full = f"{config.endpoint} · {config.describe()} · {config.encoding}"
        self.endpoint_label.setToolTip(full)
        self.endpoint_label.setText(
            self.endpoint_label.fontMetrics().elidedText(
                full, Qt.TextElideMode.ElideRight, 240
            )
        )

        index = self.framing_combo.findData(snapshot.framing)
        if index >= 0:
            self.framing_combo.blockSignals(True)
            self.framing_combo.setCurrentIndex(index)
            self.framing_combo.blockSignals(False)

        capture_on = snapshot.capture is not None
        self.capture_checkbox.blockSignals(True)
        self.capture_checkbox.setChecked(capture_on)
        self.capture_checkbox.blockSignals(False)
        self._update_capture_label(snapshot)

        can_send = snapshot.state.can_send
        self.send_panel.set_enabled_for_state(can_send)
        self.send_panel.set_encoding(snapshot.encoding)
        session_gone = snapshot.state.value == "closed"
        for widget in (self.framing_combo, self.capture_checkbox, self.close_button):
            widget.setEnabled(not session_gone)

        self.state_label.setText(self._state_text(snapshot))
        self._apply_stats_values(snapshot)

    def apply_stats(self, snapshot: SessionSnapshot) -> None:
        """Refresh the RX/TX counters (a stats-only snapshot push)."""
        self._snapshot = snapshot
        self._apply_stats_values(snapshot)

    # ---- api-backed actions -----------------------------------------------------------

    def _on_framing_changed(self, _index: int) -> None:
        mode = self.framing_combo.currentData()
        try:
            self._api.set_framing(self.session_id, mode)
        except Exception as exc:  # noqa: BLE001 - every api failure must be visible
            self._show_error(f"设置分帧失败：{exc}")
            index = self.framing_combo.findData(self._snapshot.framing)
            if index >= 0:
                self.framing_combo.blockSignals(True)
                self.framing_combo.setCurrentIndex(index)
                self.framing_combo.blockSignals(False)
        else:
            self.error_label.hide()

    def _on_capture_toggled(self, checked: bool) -> None:
        try:
            info = self._api.set_capture(self.session_id, checked)
        except Exception as exc:  # noqa: BLE001
            self._show_error(f"切换落盘失败：{exc}")
            self.capture_checkbox.blockSignals(True)
            self.capture_checkbox.setChecked(not checked)
            self.capture_checkbox.blockSignals(False)
            return
        self.error_label.hide()
        if info is not None:
            self.capture_label.setText(f"记录：{info.text_path.name}")
            self.capture_label.setToolTip(str(info.text_path))
        else:
            self.capture_label.setText("记录：未落盘")
            self.capture_label.setToolTip("")

    def _on_send_requested(self, payload: bytes) -> None:
        try:
            self._api.send(self.session_id, payload)
        except Exception as exc:  # noqa: BLE001
            self._show_error(f"发送失败：{exc}")
        else:
            self.error_label.hide()

    def _on_close_clicked(self) -> None:
        self.close_requested.emit(self.session_id)

    # ---- display-only actions -----------------------------------------------------------

    def set_display_mode(self, mode: DisplayMode) -> None:
        """Select the receive format (text / hex / mixed) as the combo box would."""
        index = self.display_combo.findData(mode)
        if index >= 0 and index != self.display_combo.currentIndex():
            self.display_combo.setCurrentIndex(index)
        elif index >= 0:
            self.receive_view.set_mode(mode)

    def _on_display_changed(self, _index: int) -> None:
        self.receive_view.set_mode(self.display_combo.currentData())

    def _on_timestamp_toggled(self, show: bool) -> None:
        self.receive_view.set_show_timestamp(show)

    def _on_autoscroll_toggled(self, follow: bool) -> None:
        self.receive_view.set_auto_scroll(follow)

    def _on_auto_scroll_changed(self, following: bool) -> None:
        """The log scrolled away from the bottom: reflect it in the checkbox."""
        if self.autoscroll_checkbox.isChecked() == following:
            return
        self.autoscroll_checkbox.blockSignals(True)
        self.autoscroll_checkbox.setChecked(following)
        self.autoscroll_checkbox.blockSignals(False)

    def _on_pause_toggled(self, paused: bool) -> None:
        self.receive_view.set_paused(paused)

    def _on_export(self) -> None:
        path, _filter = QFileDialog.getSaveFileName(
            self, "导出显示内容", "serial_log.txt", "文本文件 (*.txt *.log);;所有文件 (*)"
        )
        if not path:
            return
        try:
            text = self.receive_view.to_text()
            with open(path, "w", encoding="utf-8") as stream:
                stream.write(text)
        except OSError as exc:
            self._show_error(f"导出失败：{exc}")
        else:
            # Inline, deliberately not a modal QMessageBox: exports must never
            # block the GUI thread (and modal dialogs hang offscreen test runs).
            self._show_info(f"✓ 已导出 {text.count(chr(10))} 行到 {path}")

    # ---- helpers ---------------------------------------------------------------------------

    def _set_badge(self, snapshot: SessionSnapshot) -> None:
        state = snapshot.state
        if state.value == "error":
            message = snapshot.error.message if snapshot.error else "未知错误"
            self.status_badge.setText(f"● 错误：{message}")
            self.status_badge.setToolTip(
                f"错误类型：{snapshot.error.kind.value if snapshot.error else '-'}"
            )
        else:
            self.status_badge.setText(_STATE_BADGES[state.value])
            self.status_badge.setToolTip("")
        color = QColor(_STATE_COLORS.get(state.value, "#6e7781"))
        palette = self.status_badge.palette()
        palette.setColor(QPalette.ColorRole.WindowText, color)
        self.status_badge.setPalette(palette)

    def _state_text(self, snapshot: SessionSnapshot) -> str:
        labels = {
            "open": "状态：已打开",
            "opening": "状态：打开中",
            "closing": "状态：关闭中",
            "closed": "状态：已关闭",
            "error": "状态：错误",
        }
        return labels[snapshot.state.value]

    def _apply_stats_values(self, snapshot: SessionSnapshot) -> None:
        stats = snapshot.stats
        self.rx_label.setText(f"RX {stats.rx_bytes} 字节（{format_rate_bps(stats.rx_rate_bps)}）")
        self.tx_label.setText(f"TX {stats.tx_bytes} 字节（{format_rate_bps(stats.tx_rate_bps)}）")

    def _update_capture_label(self, snapshot: SessionSnapshot) -> None:
        if snapshot.capture is not None:
            self.capture_label.setText(f"记录：{snapshot.capture.text_path.name}")
            self.capture_label.setToolTip(str(snapshot.capture.text_path))
        else:
            self.capture_label.setText("记录：未落盘")
            self.capture_label.setToolTip("勾选“落盘”后，原始字节与文本将写入工作区 sessions 目录")

    def _show_error(self, message: str) -> None:
        """Surface an api failure inline (never swallowed, never hidden again silently)."""
        self._set_notice_text(f"⚠ {message}", QColor("#cf222e"))
        self.error_label.show()

    def _show_info(self, message: str) -> None:
        self._set_notice_text(message, self.palette().windowText().color())
        self.error_label.show()

    def _set_notice_text(self, message: str, color: QColor) -> None:
        palette = self.error_label.palette()
        palette.setColor(QPalette.ColorRole.WindowText, color)
        self.error_label.setPalette(palette)
        self.error_label.setText(message)

    # ---- test/error introspection helpers ------------------------------------------------

    def error_text(self) -> str:
        """The current inline error message ('' when none)."""
        return self.error_label.text()

    def error_visible(self) -> bool:
        """Whether an inline error is currently displayed."""
        return not self.error_label.isHidden()
