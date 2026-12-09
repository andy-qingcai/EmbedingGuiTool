"""Display stage: the RTT pane - GDB Server, scan, channels, terminal, send line.

Everything that touches data goes through the injected :class:`RttApi`; this
widget never opens a socket, never parses the control block and never touches
infrastructure. ``connect`` / ``scan`` only run from the user's own clicks.

Layout: a connection row (address, port, connect/disconnect), a hint about the
GDB Servers that can expose the target, a scan row (preset, start, size, scan),
a channel table (direction, channel, name, buffer size) and a terminal (text or
hex, optional timestamps, auto-scroll, a display-channel filter, clear) with a
send line underneath (down channel, text/hex, send). A status badge, the
``RX/TX/polls`` counters and an empty-state hint sit between them; failures
are shown verbatim in an inline red label, notices in amber.

The terminal remembers a bounded history of raw up-channel events so switching
the display channel (or the text/hex format) redraws the recent past instead of
starting empty. The history is display-only: counters stay accurate and
nothing here is persisted besides the six ``rtt.*`` settings the user changes.
"""

from __future__ import annotations

import codecs
import logging
from collections import deque
from datetime import datetime
from typing import Any

from PyQt6.QtCore import Qt, QTimer
from PyQt6.QtGui import QColor, QPalette, QTextCursor
from PyQt6.QtWidgets import (
    QAbstractItemView,
    QCheckBox,
    QComboBox,
    QHBoxLayout,
    QHeaderView,
    QLabel,
    QLineEdit,
    QPlainTextEdit,
    QPushButton,
    QSpinBox,
    QSplitter,
    QTableWidget,
    QTableWidgetItem,
    QVBoxLayout,
    QWidget,
)

from egt.platform.application.settings import SettingsError, SettingsService
from egt.shared.codecs import format_hex, parse_hex
from egt.tools.rtt.application.dtos import RttDataEvent, RttLogEvent, RttSnapshot, RttState
from egt.tools.rtt.application.facade import (
    DEFAULT_HOST,
    DEFAULT_PORT,
    DEFAULT_SCAN_SIZE,
    DEFAULT_SCAN_START,
    MAX_SCAN_BYTES,
    RttApi,
)

_LOGGER = logging.getLogger(__name__)

#: Terminal history cap: an RTT stream can be endless, the widget's memory not.
MAX_TERMINAL_BLOCKS = 5000

#: A cap on characters too: one endless line has one block, but still grows.
MAX_TERMINAL_CHARS = 200_000

#: What the terminal redraws from when the display channel changes.
MAX_HISTORY_EVENTS = 5000
MAX_HISTORY_BYTES = 1 << 20

#: How long an info notice stays up.
NOTICE_MS = 5000

#: ``rtt.*`` settings keys; written only when the user changes something.
SETTING_HOST = "rtt.host"
SETTING_PORT = "rtt.port"
SETTING_SCAN_START = "rtt.scan_start"
SETTING_SCAN_SIZE = "rtt.scan_size"
SETTING_SEND_CHANNEL = "rtt.send_channel"
SETTING_DISPLAY_CHANNEL = "rtt.display_channel"

#: Display-channel sentinel: show every up channel.
ALL_CHANNELS = -1

#: Scan-range presets: selecting one fills the fields, it never scans.
SCAN_PRESETS: tuple[tuple[str, int, int], ...] = (
    ("Cortex-M 0x20000000 / 128 KiB", 0x20000000, 0x20000),
    ("0x10000000 / 64 KiB", 0x10000000, 0x10000),
)
CUSTOM_SCAN_LABEL = "自定义"

#: What can sit in front of the target, in one wrapping line (no modal dialog).
SERVER_HINT = (
    "支持 J-Link GDB Server、pyOCD gdbserver、OpenOCD；"
    "DAPLink / CMSIS-DAP 可先用 pyocd gdbserver 暴露，再连接本工具。"
)

_ERROR_COLOR = "#cf222e"
_NOTICE_COLOR = "#9a6700"

_STATE_LABELS = {
    RttState.DISCONNECTED: "未连接",
    RttState.CONNECTING: "连接中…",
    RttState.CONNECTED: "已连接",
    RttState.SCANNING: "扫描中…",
    RttState.STREAMING: "接收中",
    RttState.ERROR: "出错",
}

_STATE_COLORS = {
    RttState.DISCONNECTED: "#6e7781",
    RttState.CONNECTING: "#9a6700",
    RttState.CONNECTED: "#1a7f37",
    RttState.SCANNING: "#9a6700",
    RttState.STREAMING: "#0969da",
    RttState.ERROR: "#cf222e",
}

_TERMINAL_MIN_HEIGHT = 160

#: One buffered up-channel event: (channel, timestamp_ns, raw bytes).
_HistoryEntry = tuple[int, int, bytes]


def _styled(text: str, color: str) -> QLabel:
    label = QLabel(text)
    label.setWordWrap(False)
    palette = label.palette()
    palette.setColor(QPalette.ColorRole.WindowText, QColor(color))
    label.setPalette(palette)
    return label


def _timestamp_prefix(timestamp_ns: int) -> str:
    moment = datetime.fromtimestamp(timestamp_ns / 1_000_000_000)
    return f"[{moment.strftime('%H:%M:%S.%f')[:-3]}] "


def _parse_number(text: str, what: str) -> int:
    stripped = text.strip()
    if not stripped:
        raise ValueError(f"{what}不能为空")
    try:
        value = int(stripped, 0)
    except ValueError as exc:
        raise ValueError(f"{what}必须是十进制或 0x 开头的十六进制整数") from exc
    if value < 0:
        raise ValueError(f"{what}不能为负数")
    return value


def _try_parse_number(text: str) -> int | None:
    """``None`` when the field is not a non-negative integer (values only)."""
    try:
        return _parse_number(text, "")
    except ValueError:
        return None


def _is_int(value: Any) -> bool:
    return isinstance(value, int) and not isinstance(value, bool)


class RttPane(QWidget):
    """The dockable pane of the RTT tool."""

    def __init__(
        self,
        api: RttApi,
        parent: QWidget | None = None,
        *,
        settings: SettingsService | None = None,
    ) -> None:
        super().__init__(parent)
        self._api = api
        self._settings = settings if settings is not None else SettingsService()
        self._snapshot = RttSnapshot()
        self._channels_key: tuple[object, ...] | None = None
        self._decoders: dict[int, codecs.IncrementalDecoder] = {}
        self._at_line_start = True
        self._error_from_snapshot = False
        #: Bounded raw history for redrawing a filtered terminal.
        self._history: deque[_HistoryEntry] = deque()
        self._history_bytes = 0
        self._history_trim_noted = False
        #: Effective filter and the channel the user last asked for.
        self._display_channel = ALL_CHANNELS
        self._desired_display_channel = ALL_CHANNELS
        #: Set while controls are filled programmatically (never persisted).
        self._syncing = False
        self._build_ui()
        self._load_settings()

    # ---- construction -------------------------------------------------------------

    def _build_ui(self) -> None:
        # -- GDB Server and scan -----------------------------------------------------
        self.host_edit = QLineEdit(DEFAULT_HOST)
        self.host_edit.setMinimumWidth(120)
        self.port_spin = QSpinBox()
        self.port_spin.setRange(1, 65535)
        self.port_spin.setValue(DEFAULT_PORT)
        self.connect_button = QPushButton("连接")
        self.connect_button.setToolTip(SERVER_HINT)
        self.connect_button.clicked.connect(self._on_connect_clicked)
        self.disconnect_button = QPushButton("断开")
        self.disconnect_button.clicked.connect(self._on_disconnect_clicked)

        self.scan_start_edit = QLineEdit(f"0x{DEFAULT_SCAN_START:X}")
        self.scan_start_edit.setMinimumWidth(100)
        self.scan_start_edit.textEdited.connect(self._on_scan_range_edited)
        self.scan_size_edit = QLineEdit(f"0x{DEFAULT_SCAN_SIZE:X}")
        self.scan_size_edit.setMinimumWidth(80)
        self.scan_size_edit.textEdited.connect(self._on_scan_range_edited)
        self.scan_size_edit.setToolTip("在目标内存里查找 RTT 控制块的范围（字节数）")
        self.scan_button = QPushButton("扫描")
        self.scan_button.setToolTip("在目标内存里查找 SEGGER RTT 控制块")
        self.scan_button.clicked.connect(self._on_scan_clicked)
        self.stream_button = QPushButton("开始接收")
        self.stream_button.clicked.connect(self._on_stream_clicked)

        self.scan_preset_combo = QComboBox()
        self.scan_preset_combo.setObjectName("rtt-scan-preset")
        self.scan_preset_combo.setToolTip("扫描范围的常见 RAM 预设；只填地址，不自动扫描")
        for label, start, size in SCAN_PRESETS:
            self.scan_preset_combo.addItem(label, (start, size))
        self.scan_preset_combo.addItem(CUSTOM_SCAN_LABEL, None)
        self.scan_preset_combo.activated.connect(self._on_scan_preset_activated)

        connection_row = QHBoxLayout()
        connection_row.addWidget(QLabel("GDB Server"))
        connection_row.addWidget(self.host_edit)
        connection_row.addWidget(QLabel(":"))
        connection_row.addWidget(self.port_spin)
        connection_row.addWidget(self.connect_button)
        connection_row.addWidget(self.disconnect_button)
        connection_row.addSpacing(12)
        connection_row.addWidget(QLabel("范围"))
        connection_row.addWidget(self.scan_preset_combo)
        connection_row.addWidget(QLabel("起始"))
        connection_row.addWidget(self.scan_start_edit)
        connection_row.addWidget(QLabel("大小"))
        connection_row.addWidget(self.scan_size_edit)
        connection_row.addWidget(self.scan_button)
        connection_row.addWidget(self.stream_button)
        connection_row.addStretch(1)

        # An inline, wrapping explanation - never a modal dialog.
        self.server_hint = QLabel(SERVER_HINT)
        self.server_hint.setObjectName("rtt-server-hint")
        self.server_hint.setWordWrap(True)
        self.server_hint.setToolTip(SERVER_HINT)

        # -- status -------------------------------------------------------------------
        self.status_label = QLabel(_STATE_LABELS[RttState.DISCONNECTED])
        self.status_label.setObjectName("rtt-status")
        self.empty_label = QLabel("")
        self.stats_label = QLabel("")
        self.stats_label.setObjectName("rtt-stats")

        status_row = QHBoxLayout()
        status_row.addWidget(self.status_label)
        status_row.addWidget(self.empty_label, 1)
        status_row.addWidget(self.stats_label)

        # -- channels -----------------------------------------------------------------
        self.channel_table = QTableWidget(0, 4)
        self.channel_table.setHorizontalHeaderLabels(["方向", "通道", "名称", "缓冲大小"])
        self.channel_table.setEditTriggers(QAbstractItemView.EditTrigger.NoEditTriggers)
        self.channel_table.setSelectionBehavior(QAbstractItemView.SelectionBehavior.SelectRows)
        self.channel_table.setSelectionMode(QAbstractItemView.SelectionMode.SingleSelection)
        self.channel_table.verticalHeader().setVisible(False)
        header = self.channel_table.horizontalHeader()
        header.setSectionResizeMode(0, QHeaderView.ResizeMode.ResizeToContents)
        header.setSectionResizeMode(1, QHeaderView.ResizeMode.ResizeToContents)
        header.setSectionResizeMode(2, QHeaderView.ResizeMode.Stretch)
        header.setSectionResizeMode(3, QHeaderView.ResizeMode.ResizeToContents)
        self.channel_table.cellClicked.connect(self._on_channel_clicked)

        channel_box = QWidget()
        channel_layout = QVBoxLayout(channel_box)
        channel_layout.setContentsMargins(0, 0, 0, 0)
        channel_layout.addWidget(QLabel("RTT 通道"))
        channel_layout.addWidget(self.channel_table, 1)
        channel_box.setMinimumWidth(300)

        # -- terminal -----------------------------------------------------------------
        self.display_combo = QComboBox()
        self.display_combo.addItem("文本", "text")
        self.display_combo.addItem("HEX", "hex")
        self.display_combo.currentIndexChanged.connect(self._on_display_changed)
        self.channel_filter_combo = QComboBox()
        self.channel_filter_combo.setObjectName("rtt-display-channel")
        self.channel_filter_combo.setToolTip("只显示某个 up 通道；切换会重绘最近收到的数据")
        self.channel_filter_combo.addItem("全部通道", ALL_CHANNELS)
        self.channel_filter_combo.currentIndexChanged.connect(
            self._on_display_channel_changed
        )
        self.timestamp_check = QCheckBox("时间戳")
        self.timestamp_check.toggled.connect(self._on_display_option_changed)
        self.autoscroll_check = QCheckBox("自动滚动")
        self.autoscroll_check.setChecked(True)
        self.clear_button = QPushButton("清屏")
        self.clear_button.clicked.connect(self._on_clear_clicked)

        options_row = QHBoxLayout()
        options_row.addWidget(QLabel("显示"))
        options_row.addWidget(self.display_combo)
        options_row.addWidget(QLabel("通道"))
        options_row.addWidget(self.channel_filter_combo)
        options_row.addWidget(self.timestamp_check)
        options_row.addWidget(self.autoscroll_check)
        options_row.addStretch(1)
        options_row.addWidget(self.clear_button)

        self.terminal = QPlainTextEdit()
        self.terminal.setReadOnly(True)
        self.terminal.setMaximumBlockCount(MAX_TERMINAL_BLOCKS)
        self.terminal.setLineWrapMode(QPlainTextEdit.LineWrapMode.NoWrap)
        self.terminal.setMinimumHeight(_TERMINAL_MIN_HEIGHT)
        self.terminal.setPlaceholderText("收到的 up 通道数据会显示在这里")

        self.send_channel_spin = QSpinBox()
        self.send_channel_spin.setRange(0, 255)
        self.send_channel_spin.setToolTip("down 通道号（控制块里的 Down 通道）")
        self.send_channel_spin.valueChanged.connect(self._on_send_channel_changed)
        self.send_format_combo = QComboBox()
        self.send_format_combo.addItem("文本", "text")
        self.send_format_combo.addItem("HEX", "hex")
        self.send_edit = QLineEdit()
        self.send_edit.setPlaceholderText("要发送的文本，或 HEX（如 01 02 ff）")
        self.send_edit.returnPressed.connect(self._on_send_clicked)
        self.send_button = QPushButton("发送")
        self.send_button.clicked.connect(self._on_send_clicked)

        send_row = QHBoxLayout()
        send_row.addWidget(QLabel("发往通道"))
        send_row.addWidget(self.send_channel_spin)
        send_row.addWidget(self.send_format_combo)
        send_row.addWidget(self.send_edit, 1)
        send_row.addWidget(self.send_button)

        terminal_box = QWidget()
        terminal_layout = QVBoxLayout(terminal_box)
        terminal_layout.setContentsMargins(0, 0, 0, 0)
        terminal_layout.addLayout(options_row)
        terminal_layout.addWidget(self.terminal, 1)
        terminal_layout.addLayout(send_row)

        splitter = QSplitter(Qt.Orientation.Horizontal)
        splitter.addWidget(channel_box)
        splitter.addWidget(terminal_box)
        splitter.setStretchFactor(0, 0)
        splitter.setStretchFactor(1, 1)
        splitter.setSizes([320, 720])

        # -- notices and errors -------------------------------------------------------
        self.notice_label = _styled("", _NOTICE_COLOR)
        self.notice_label.hide()
        self.error_label = _styled("", _ERROR_COLOR)
        self.error_label.hide()
        self._notice_timer = QTimer(self)
        self._notice_timer.setSingleShot(True)
        self._notice_timer.setInterval(NOTICE_MS)
        self._notice_timer.timeout.connect(self.notice_label.hide)

        layout = QVBoxLayout(self)
        layout.addLayout(connection_row)
        layout.addWidget(self.server_hint)
        layout.addLayout(status_row)
        layout.addWidget(splitter, 1)
        layout.addWidget(self.notice_label)
        layout.addWidget(self.error_label)

        self._refresh_controls(self._snapshot)
        self._refresh_empty(self._snapshot)

    # ---- settings -----------------------------------------------------------------

    def _load_settings(self) -> None:
        """Show what was remembered - and write nothing back for it.

        The controls are filled with their signals blocked: setting a value
        from the settings is not the user changing it, and a slot that saves
        would write defaults over a missing key (or raise, from a constructor,
        on a store that cannot be written).
        """
        # A settings file is the user's to edit: a value of the wrong shape is
        # taken as absent - it must never keep the pane from being built.
        host = self._settings.get(SETTING_HOST, DEFAULT_HOST)
        if not isinstance(host, str) or not host.strip():
            host = DEFAULT_HOST
        else:
            host = host.strip()
        port = self._settings.get(SETTING_PORT, DEFAULT_PORT)
        if not _is_int(port) or not 1 <= port <= 65535:
            port = DEFAULT_PORT
        start = self._settings.get(SETTING_SCAN_START, DEFAULT_SCAN_START)
        if not _is_int(start) or start < 0:
            start = DEFAULT_SCAN_START
        size = self._settings.get(SETTING_SCAN_SIZE, DEFAULT_SCAN_SIZE)
        if not _is_int(size) or not 1 <= size <= MAX_SCAN_BYTES:
            size = DEFAULT_SCAN_SIZE
        send_channel = self._settings.get(SETTING_SEND_CHANNEL, 0)
        if not _is_int(send_channel) or not 0 <= send_channel <= 255:
            send_channel = 0
        display_channel = self._settings.get(SETTING_DISPLAY_CHANNEL, ALL_CHANNELS)
        if not _is_int(display_channel) or not ALL_CHANNELS <= display_channel <= 255:
            display_channel = ALL_CHANNELS
        self._desired_display_channel = display_channel
        self._display_channel = ALL_CHANNELS

        self._syncing = True
        try:
            self.host_edit.setText(host)
            self.port_spin.setValue(port)
            self.scan_start_edit.setText(f"0x{start:X}")
            self.scan_size_edit.setText(f"0x{size:X}")
            self.send_channel_spin.setValue(send_channel)
        finally:
            self._syncing = False
        self._sync_scan_preset()

    def _persist(self, key: str, value: Any) -> None:
        """Remember ``value`` for the next run; a store that cannot be written is reported.

        The service keeps the value for this run even when saving it failed, so
        the setting holds until the window closes: the label says that too.
        """
        try:
            self._settings.set(key, value)
        except SettingsError as exc:
            _LOGGER.error("设置 %s 保存失败（本次运行仍然有效，重启后丢失）：%s", key, exc)
            self._show_error(f"设置保存失败：{exc}（本次运行仍然有效，重启后丢失）")

    # ---- public surface for the module and tests ---------------------------------

    def snapshot(self) -> RttSnapshot:
        return self._snapshot

    def rebuild(self) -> None:
        """Read the facade's snapshot and redraw; raises only when the facade does."""
        self.apply_snapshot(self._api.snapshot())

    # ---- slots: connection / scan ------------------------------------------------

    def _on_connect_clicked(self) -> None:
        try:
            host = self.host_edit.text().strip()
            if not host:
                raise ValueError("GDB Server 地址不能为空")
            port = self.port_spin.value()
            self._api.connect(host, port)
        except Exception as exc:  # noqa: BLE001 - a slot must not let it escape
            self._show_error(str(exc))
            return
        self._persist(SETTING_HOST, host)
        self._persist(SETTING_PORT, port)

    def _on_disconnect_clicked(self) -> None:
        try:
            self._api.disconnect()
        except Exception as exc:  # noqa: BLE001 - a slot must not let it escape
            self._show_error(str(exc))

    def _on_scan_clicked(self) -> None:
        try:
            start = _parse_number(self.scan_start_edit.text(), "扫描起始地址")
            size = _parse_number(self.scan_size_edit.text(), "扫描大小")
            if size <= 0:
                raise ValueError("扫描大小必须大于 0")
            self._api.scan(start, size)
        except Exception as exc:  # noqa: BLE001 - a slot must not let it escape
            self._show_error(str(exc))
            return
        self._persist(SETTING_SCAN_START, start)
        self._persist(SETTING_SCAN_SIZE, size)

    def _on_scan_preset_activated(self, index: int) -> None:
        """A preset only fills the fields; the user still presses 「扫描」."""
        data = self.scan_preset_combo.itemData(index)
        if not isinstance(data, tuple) or len(data) != 2:
            return  # 自定义: the fields keep what they hold
        start, size = data
        self._syncing = True
        try:
            self.scan_start_edit.setText(f"0x{start:X}")
            self.scan_size_edit.setText(f"0x{size:X}")
        finally:
            self._syncing = False

    def _on_scan_range_edited(self, _text: str) -> None:
        """Hand-edited values no longer match a preset: show 自定义."""
        start = _try_parse_number(self.scan_start_edit.text())
        size = _try_parse_number(self.scan_size_edit.text())
        index = len(SCAN_PRESETS)
        for candidate, (_label, preset_start, preset_size) in enumerate(SCAN_PRESETS):
            if start == preset_start and size == preset_size:
                index = candidate
                break
        self._syncing = True
        try:
            self.scan_preset_combo.setCurrentIndex(index)
        finally:
            self._syncing = False

    def _sync_scan_preset(self) -> None:
        """Show which preset (if any) the loaded range matches."""
        start = _try_parse_number(self.scan_start_edit.text())
        size = _try_parse_number(self.scan_size_edit.text())
        index = len(SCAN_PRESETS)
        for candidate, (_label, preset_start, preset_size) in enumerate(SCAN_PRESETS):
            if start == preset_start and size == preset_size:
                index = candidate
                break
        self._syncing = True
        try:
            self.scan_preset_combo.setCurrentIndex(index)
        finally:
            self._syncing = False

    def _on_stream_clicked(self) -> None:
        try:
            if self._snapshot.streaming:
                self._api.stop_streaming()
            else:
                self._api.start_streaming()
        except Exception as exc:  # noqa: BLE001 - a slot must not let it escape
            self._show_error(str(exc))

    # ---- slots: terminal / send ---------------------------------------------------

    def _on_display_changed(self, _index: int) -> None:
        # Switching text/hex redraws the same history in the other form.
        self._redraw_terminal()

    def _on_display_option_changed(self, _checked: bool) -> None:
        # Timestamps change how every line looks; redraw from the history.
        self._redraw_terminal()

    def _on_display_channel_changed(self, _index: int) -> None:
        if self._syncing:
            return
        data = self.channel_filter_combo.currentData()
        channel = (
            int(data)
            if _is_int(data) and (data == ALL_CHANNELS or 0 <= data <= 255)
            else ALL_CHANNELS
        )
        self._desired_display_channel = channel
        self._display_channel = channel
        self._persist(SETTING_DISPLAY_CHANNEL, channel)
        self._redraw_terminal()

    def _on_clear_clicked(self) -> None:
        self._history.clear()
        self._history_bytes = 0
        self._history_trim_noted = False
        self._clear_terminal()

    def _on_send_channel_changed(self, value: int) -> None:
        if self._syncing:
            return
        self._persist(SETTING_SEND_CHANNEL, int(value))

    def _on_send_clicked(self) -> None:
        try:
            text = self.send_edit.text()
            if self.send_format_combo.currentData() == "hex":
                data = parse_hex(text)
            else:
                data = text.encode("utf-8")
            if not data:
                raise ValueError("发送内容不能为空")
            self._api.write(self.send_channel_spin.value(), data)
        except Exception as exc:  # noqa: BLE001 - a slot must not let it escape
            self._show_error(f"发送失败：{exc}")

    # ---- bridge events (GUI thread) ------------------------------------------------

    def apply_snapshot(self, snapshot: RttSnapshot) -> None:
        self._snapshot = snapshot
        state = snapshot.state
        self.status_label.setText(_STATE_LABELS.get(state, state.value))
        color = _STATE_COLORS.get(state, "#6e7781")
        self.status_label.setStyleSheet(
            f"QLabel {{ background-color: {color}; color: white; border-radius: 6px;"
            " padding: 2px 8px; }"
        )
        self.stats_label.setText(
            f"接收 {snapshot.rx_bytes} B · 发送 {snapshot.tx_bytes} B · 轮询 {snapshot.polls} 次"
        )
        key = (snapshot.up_channels, snapshot.down_channels)
        if key != self._channels_key:
            self._channels_key = key
            self._rebuild_channel_table(snapshot)
        self._refresh_controls(snapshot)
        self._refresh_empty(snapshot)
        if snapshot.error:
            self._show_error(snapshot.error, from_snapshot=True)
        elif self._error_from_snapshot:
            self.error_label.hide()
            self.error_label.setText("")
            self._error_from_snapshot = False

    def apply_stats(self, snapshot: RttSnapshot) -> None:
        """Counters-only updates still carry the whole snapshot: draw it like one."""
        self.apply_snapshot(snapshot)

    def apply_data(self, event: RttDataEvent) -> None:
        if not event.data:
            return
        self._remember(event)
        if not self._accepts(event.channel):
            return
        self._render_event(event.channel, event.timestamp_ns, event.data, make_room=True)
        self._scroll_to_end()

    def apply_log(self, event: RttLogEvent) -> None:
        if event.level == "error":
            self._show_error(event.message)
        else:
            self._show_notice(event.message)

    def show_overflow(self, dropped: int) -> None:
        self._show_notice(f"界面队列溢出，已丢弃 {dropped} 个显示事件（接收计数仍然准确）")

    # ---- terminal history ---------------------------------------------------------

    def _accepts(self, channel: int) -> bool:
        return self._display_channel == ALL_CHANNELS or channel == self._display_channel

    def _remember(self, event: RttDataEvent) -> None:
        """Keep the newest events for redraws; drop the oldest past the caps."""
        data = bytes(event.data)
        self._history.append((event.channel, event.timestamp_ns, data))
        self._history_bytes += len(data)
        trimmed = False
        while len(self._history) > 1 and (
            len(self._history) > MAX_HISTORY_EVENTS
            or self._history_bytes > MAX_HISTORY_BYTES
        ):
            _channel, _timestamp, old = self._history.popleft()
            self._history_bytes -= len(old)
            trimmed = True
        if trimmed and not self._history_trim_noted:
            self._history_trim_noted = True
            self._show_notice(
                f"显示历史超过上限（{MAX_HISTORY_EVENTS} 条 / "
                f"{MAX_HISTORY_BYTES // 1024} KiB），已丢弃最早的数据"
                "（只影响显示，不影响接收计数）"
            )

    def _redraw_terminal(self) -> None:
        """Clear and replay the tail of the history that fits the display filter."""
        self._clear_terminal()
        entries = [entry for entry in self._history if self._accepts(entry[0])]
        if not entries:
            return
        budget = MAX_TERMINAL_CHARS
        selected: list[_HistoryEntry] = []
        used = 0
        for entry in reversed(entries):
            size = self._rendered_size(entry)
            if selected and used + size > budget:
                break
            selected.append(entry)
            used += size
            if used >= budget:
                break
        for channel, timestamp_ns, data in reversed(selected):
            self._render_event(channel, timestamp_ns, data, make_room=False)
        self._scroll_to_end()

    def _rendered_size(self, entry: _HistoryEntry) -> int:
        _channel, _timestamp_ns, data = entry
        if self.display_combo.currentData() == "hex":
            size = len(data) * 3 + 1
        else:
            size = len(data)
        if self.timestamp_check.isChecked():
            size += 16
        return size

    # ---- terminal helpers ---------------------------------------------------------

    def _make_room(self, incoming: int) -> None:
        """Clear the history rather than let the terminal grow without bound."""
        if self.terminal.document().characterCount() + incoming <= MAX_TERMINAL_CHARS:
            return
        self._clear_terminal()
        self._show_notice("终端内容过多，已清空旧内容（只影响显示，不影响接收计数）")

    def _render_event(
        self, channel: int, timestamp_ns: int, data: bytes, *, make_room: bool
    ) -> None:
        if self.display_combo.currentData() == "hex":
            text = format_hex(data)
            if self.timestamp_check.isChecked():
                text = _timestamp_prefix(timestamp_ns) + text
            if make_room:
                self._make_room(len(text))
            self.terminal.appendPlainText(text)
            self._at_line_start = True
            return
        decoder = self._decoders.get(channel)
        if decoder is None:
            decoder = codecs.getincrementaldecoder("utf-8")(errors="replace")
            self._decoders[channel] = decoder
        text = decoder.decode(data)
        if not text:
            return
        if make_room:
            self._make_room(len(text))
        self._insert_stream_text(text, timestamp_ns)

    def _insert_stream_text(self, text: str, timestamp_ns: int) -> None:
        cursor = self.terminal.textCursor()
        cursor.movePosition(QTextCursor.MoveOperation.End)
        if self._at_line_start and self.timestamp_check.isChecked():
            cursor.insertText(_timestamp_prefix(timestamp_ns))
        cursor.insertText(text)
        self._at_line_start = text.endswith("\n")

    def _scroll_to_end(self) -> None:
        if not self.autoscroll_check.isChecked():
            return
        bar = self.terminal.verticalScrollBar()
        bar.setValue(bar.maximum())

    def _clear_terminal(self) -> None:
        self.terminal.clear()
        self._decoders.clear()
        self._at_line_start = True

    # ---- status / channel table ---------------------------------------------------

    def _refresh_controls(self, snapshot: RttSnapshot) -> None:
        busy = snapshot.state in (RttState.CONNECTING, RttState.SCANNING)
        self.connect_button.setEnabled(not snapshot.connected and not busy)
        self.disconnect_button.setEnabled(snapshot.connected or busy)
        self.scan_button.setEnabled(snapshot.connected and not busy)
        self.stream_button.setEnabled(
            snapshot.streaming or (snapshot.connected and bool(snapshot.up_channels))
        )
        self.stream_button.setText("停止接收" if snapshot.streaming else "开始接收")
        self.send_button.setEnabled(snapshot.connected and bool(snapshot.down_channels))
        self.send_channel_spin.setEnabled(bool(snapshot.down_channels))

    def _refresh_empty(self, snapshot: RttSnapshot) -> None:
        if snapshot.up_channels or snapshot.down_channels:
            self.empty_label.hide()
            return
        if snapshot.connected:
            self.empty_label.setText("已连接，但还没有通道：点「扫描」查找 RTT 控制块。")
        elif snapshot.state is RttState.ERROR:
            self.empty_label.setText("连接或扫描失败，详见下方错误。")
        else:
            self.empty_label.setText("未连接：填写 GDB Server 地址后点「连接」。")
        self.empty_label.show()

    def _rebuild_channel_table(self, snapshot: RttSnapshot) -> None:
        self.channel_table.setRowCount(0)
        for info in snapshot.channels:
            row = self.channel_table.rowCount()
            self.channel_table.insertRow(row)
            direction = "上行" if info.is_up else "下行"
            items = (
                QTableWidgetItem(direction),
                QTableWidgetItem(str(info.index)),
                QTableWidgetItem(info.name or "（未命名）"),
                QTableWidgetItem(str(info.size)),
            )
            items[0].setData(Qt.ItemDataRole.UserRole, (info.direction, info.index))
            items[1].setTextAlignment(
                Qt.AlignmentFlag.AlignRight | Qt.AlignmentFlag.AlignVCenter
            )
            items[3].setTextAlignment(
                Qt.AlignmentFlag.AlignRight | Qt.AlignmentFlag.AlignVCenter
            )
            for column, item in enumerate(items):
                self.channel_table.setItem(row, column, item)
        self._sync_display_channels(snapshot)
        self._syncing = True
        try:
            if not snapshot.down_channels:
                self.send_channel_spin.setValue(0)
            else:
                indices = {info.index for info in snapshot.down_channels}
                if self.send_channel_spin.value() not in indices:
                    self.send_channel_spin.setValue(snapshot.down_channels[0].index)
        finally:
            self._syncing = False

    def _sync_display_channels(self, snapshot: RttSnapshot) -> None:
        """List the current up channels; a vanished selection falls back to 全部."""
        up = snapshot.up_channels
        previous = self._display_channel
        if up:
            if any(info.index == self._desired_display_channel for info in up):
                self._display_channel = self._desired_display_channel
            else:
                # The user's channel is gone from a known channel list: show all.
                self._display_channel = ALL_CHANNELS
                self._desired_display_channel = ALL_CHANNELS
        else:
            # Not scanned / scanning: no evidence the remembered channel is gone.
            self._display_channel = ALL_CHANNELS

        self._syncing = True
        try:
            self.channel_filter_combo.clear()
            self.channel_filter_combo.addItem("全部通道", ALL_CHANNELS)
            for info in up:
                name = info.name or "（未命名）"
                self.channel_filter_combo.addItem(f"通道 {info.index} · {name}", info.index)
            index = self.channel_filter_combo.findData(self._display_channel)
            self.channel_filter_combo.setCurrentIndex(max(0, index))
        finally:
            self._syncing = False
        if self._display_channel != previous:
            self._redraw_terminal()

    def _on_channel_clicked(self, row: int, _column: int) -> None:
        item = self.channel_table.item(row, 0)
        if item is None:
            return
        payload = item.data(Qt.ItemDataRole.UserRole)
        if isinstance(payload, tuple) and len(payload) == 2 and payload[0] == "down":
            self.send_channel_spin.setValue(int(payload[1]))

    # ---- messages -----------------------------------------------------------------

    def _show_error(self, message: str, *, from_snapshot: bool = False) -> None:
        self._error_from_snapshot = from_snapshot
        self.error_label.setText(message)
        self.error_label.setToolTip(message)  # the label is one line; the tooltip is not
        self.error_label.show()

    def _show_notice(self, message: str) -> None:
        self.notice_label.setText(message)
        self.notice_label.setToolTip(message)
        self.notice_label.show()
        self._notice_timer.start()


__all__ = [
    "ALL_CHANNELS",
    "CUSTOM_SCAN_LABEL",
    "MAX_HISTORY_BYTES",
    "MAX_HISTORY_EVENTS",
    "MAX_TERMINAL_BLOCKS",
    "MAX_TERMINAL_CHARS",
    "NOTICE_MS",
    "RttPane",
    "SCAN_PRESETS",
    "SERVER_HINT",
    "SETTING_DISPLAY_CHANNEL",
    "SETTING_HOST",
    "SETTING_PORT",
    "SETTING_SCAN_SIZE",
    "SETTING_SCAN_START",
    "SETTING_SEND_CHANNEL",
]
