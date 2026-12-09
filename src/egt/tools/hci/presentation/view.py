"""Display stage, segment 4: the HCI-log pane - table, filter bar, detail.

Everything that touches data goes through the injected
:class:`~egt.tools.hci.application.facade.HciApi`; this widget parses no file
and never touches infrastructure. ``api.snapshot()`` carries the rows of the
current filter (at most 5000), so the pane only formats them; the selected
row's fields come from ``api.record(index)``.

Failures raised by ``api.*`` are shown verbatim in an inline red label, and
every slot contains its own exceptions (an exception escaping a Qt slot ends
the process). The only settings write happens after the user opened a file
(the last directory); a store that cannot be written is reported, not fatal.
"""

from __future__ import annotations

import logging
from collections.abc import Callable
from datetime import datetime
from pathlib import Path

from PyQt6.QtCore import Qt, QTimer
from PyQt6.QtGui import QColor, QPalette
from PyQt6.QtWidgets import (
    QAbstractItemView,
    QCheckBox,
    QComboBox,
    QFileDialog,
    QHBoxLayout,
    QHeaderView,
    QLabel,
    QLineEdit,
    QPlainTextEdit,
    QPushButton,
    QSplitter,
    QTableWidget,
    QTableWidgetItem,
    QVBoxLayout,
    QWidget,
)

from egt.platform.application.settings import SettingsService
from egt.tools.hci.application.dtos import (
    MAX_ROWS,
    HciDetail,
    HciFilter,
    HciRow,
    HciSnapshot,
    HciState,
)
from egt.tools.hci.application.facade import HciApi

SETTINGS_PREFIX = "hci."
SETTING_LAST_DIR = "hci.last.dir"

#: The table never shows more rows than this per snapshot (the service sends that many).
MAX_TABLE_ROWS = MAX_ROWS
#: Text typed in the search box is applied after this pause.
SEARCH_DEBOUNCE_MS = 250

FILE_FILTER = "btsnoop 日志 (*.log *.btsnoop *.cfa);;所有文件 (*)"

_LOG = logging.getLogger(__name__)

_ERROR_COLOR = "#cf222e"
_NOTICE_COLOR = "#9a6700"

COLUMNS = ("序号", "时间", "方向", "类型", "长度", "摘要")
KIND_LABELS = {
    "command": "命令",
    "event": "事件",
    "acl": "ACL",
    "sco": "SCO",
    "iso": "ISO",
    "unknown": "未知",
}
DIRECTION_LABELS = {"sent": "发送", "received": "接收"}
DIRECTION_DETAIL = {"sent": "发送（主机 → 控制器）", "received": "接收（控制器 → 主机）"}
KIND_CHOICES = ("command", "event", "acl", "sco", "iso", "unknown")

FilePicker = Callable[[QWidget], str | None]


def default_file_picker(parent: QWidget) -> str | None:
    """The production file chooser (never used in tests)."""
    path, _chosen_filter = QFileDialog.getOpenFileName(
        parent, "打开 btsnoop 日志", "", FILE_FILTER
    )
    return path or None


def _styled(text: str, color: str) -> QLabel:
    label = QLabel(text)
    label.setWordWrap(False)
    palette = label.palette()
    palette.setColor(QPalette.ColorRole.WindowText, QColor(color))
    label.setPalette(palette)
    return label


def format_time_us(unix_us: int) -> str:
    """A record time for the table: month-day and milliseconds, local time."""
    return datetime.fromtimestamp(unix_us / 1_000_000).strftime("%m-%d %H:%M:%S.%f")[:-3]


def format_datetime_us(unix_us: int) -> str:
    """A record time for the detail view: the full local date and milliseconds."""
    return datetime.fromtimestamp(unix_us / 1_000_000).strftime("%Y-%m-%d %H:%M:%S.%f")[:-3]


def format_hex_block(text: str, *, per_line: int = 16) -> str:
    """Wrap a spaced hex string at ``per_line`` bytes per line."""
    tokens = text.split()
    if not tokens:
        return "（空）"
    return "\n".join(
        " ".join(tokens[start : start + per_line])
        for start in range(0, len(tokens), per_line)
    )


class HciPane(QWidget):
    """The dockable pane of the HCI-log tool (one log, one filter, one table)."""

    def __init__(
        self,
        api: HciApi,
        *,
        settings: SettingsService | None = None,
        max_rows: int = MAX_TABLE_ROWS,
        file_picker: FilePicker | None = None,
        parent: QWidget | None = None,
    ) -> None:
        super().__init__(parent)
        self._api = api
        self._settings = settings if settings is not None else SettingsService()
        self._max_rows = max(int(max_rows), 1)
        self._file_picker: FilePicker = file_picker or default_file_picker
        self._snapshot: HciSnapshot | None = None
        self._shown_rows: tuple[HciRow, ...] = ()
        self._last_dir = ""
        self._updating_table = False
        self._build_ui()
        self._load_settings()

    # ---- UI construction ----------------------------------------------------------

    def _build_ui(self) -> None:
        self.open_button = QPushButton("打开日志…")
        self.open_button.clicked.connect(self._on_open_clicked)
        self.source_label = QLabel("未打开日志")
        self.source_label.setMinimumWidth(120)

        row0 = QHBoxLayout()
        row0.addWidget(self.open_button)
        row0.addWidget(QLabel("来源"))
        row0.addWidget(self.source_label, 1)

        self.format_label = QLabel("")
        self.format_label.setToolTip("btsnoop 文件头：版本、链路类型、文件头时间")
        self.stats_label = QLabel(
            "记录 0 · 命令 0 · 事件 0 · ACL 0 · SCO 0 · ISO 0 · 未知 0 · 丢包 0"
        )
        self.time_label = QLabel("")
        row1 = QHBoxLayout()
        row1.addWidget(self.format_label, 1)
        row1.addWidget(self.time_label)

        # -- filter bar -----------------------------------------------------------
        self._kind_boxes: dict[str, QCheckBox] = {}
        filter_row = QHBoxLayout()
        filter_row.addWidget(QLabel("类型"))
        for kind in KIND_CHOICES:
            box = QCheckBox(KIND_LABELS[kind])
            box.setChecked(True)
            box.toggled.connect(self._on_filter_changed)
            self._kind_boxes[kind] = box
            filter_row.addWidget(box)
        self.direction_combo = QComboBox()
        self.direction_combo.addItem("全部方向", None)
        self.direction_combo.addItem("发送（主机 → 控制器）", "sent")
        self.direction_combo.addItem("接收（控制器 → 主机）", "received")
        self.direction_combo.currentIndexChanged.connect(self._on_filter_changed)
        filter_row.addWidget(QLabel("方向"))
        filter_row.addWidget(self.direction_combo)
        self.search_edit = QLineEdit()
        self.search_edit.setPlaceholderText("筛选：摘要 / 地址 / opcode")
        self.search_edit.setClearButtonEnabled(True)
        self.search_edit.textChanged.connect(self._on_search_changed)
        filter_row.addWidget(self.search_edit, 1)
        self.clear_filter_button = QPushButton("清空筛选")
        self.clear_filter_button.clicked.connect(self._on_clear_filter_clicked)
        filter_row.addWidget(self.clear_filter_button)

        # -- table ----------------------------------------------------------------
        self.table = QTableWidget(0, len(COLUMNS))
        self.table.setHorizontalHeaderLabels(list(COLUMNS))
        self.table.verticalHeader().setVisible(False)
        self.table.setEditTriggers(QAbstractItemView.EditTrigger.NoEditTriggers)
        self.table.setSelectionBehavior(QAbstractItemView.SelectionBehavior.SelectRows)
        self.table.setSelectionMode(QAbstractItemView.SelectionMode.SingleSelection)
        self.table.setAlternatingRowColors(True)
        self.table.setSortingEnabled(False)
        header = self.table.horizontalHeader()
        for column in range(len(COLUMNS) - 1):
            header.setSectionResizeMode(column, QHeaderView.ResizeMode.ResizeToContents)
        header.setSectionResizeMode(len(COLUMNS) - 1, QHeaderView.ResizeMode.Stretch)
        self.table.itemSelectionChanged.connect(self._on_selection_changed)

        # -- detail ---------------------------------------------------------------
        self.detail_view = QPlainTextEdit()
        self.detail_view.setReadOnly(True)
        self.detail_view.setPlaceholderText("选择一行查看字段与原始 hex")
        self.detail_view.setMinimumHeight(80)

        self.message_label = _styled("", _NOTICE_COLOR)

        splitter = QSplitter(Qt.Orientation.Vertical)
        splitter.addWidget(self.table)
        splitter.addWidget(self.detail_view)
        splitter.setStretchFactor(0, 3)
        splitter.setStretchFactor(1, 1)

        layout = QVBoxLayout(self)
        layout.addLayout(row0)
        layout.addLayout(row1)
        layout.addWidget(self.stats_label)
        layout.addLayout(filter_row)
        layout.addWidget(self.message_label)
        layout.addWidget(splitter, 1)

        self._search_timer = QTimer(self)
        self._search_timer.setSingleShot(True)
        self._search_timer.setInterval(SEARCH_DEBOUNCE_MS)
        self._search_timer.timeout.connect(self._on_search_timeout)

        self._show_message("打开 Android btsnoop 日志（btsnoop_hci.log）查看 HCI 命令与事件")

    def _load_settings(self) -> None:
        stored = self._settings.get(SETTING_LAST_DIR)
        self._last_dir = stored if isinstance(stored, str) and stored else ""

    # ---- snapshot application -----------------------------------------------------

    def apply_snapshot(self, snapshot: HciSnapshot) -> None:
        """Show a new state: source, counters, rows and message."""
        self._snapshot = snapshot
        self._sync_source(snapshot)
        self._sync_stats(snapshot)
        self._sync_table(snapshot)
        self._sync_message(snapshot)

    def apply_progress(self, snapshot: HciSnapshot) -> None:
        """Show load progress without rebuilding the table."""
        self._snapshot = snapshot
        self._sync_source(snapshot)
        self._sync_stats(snapshot)
        self._sync_message(snapshot)

    def show_overflow(self, dropped: int) -> None:
        """Say that display updates were lost (the log itself was parsed in full)."""
        self._show_message(
            f"显示更新过快，已丢弃 {dropped} 条刷新（日志解析不受影响）", _NOTICE_COLOR
        )

    # ---- sync helpers -------------------------------------------------------------

    def _sync_source(self, snapshot: HciSnapshot) -> None:
        if snapshot.path:
            self.source_label.setText(Path(snapshot.path).name)
            self.source_label.setToolTip(snapshot.path)
        else:
            self.source_label.setText("未打开日志")
            self.source_label.setToolTip("")
        header = snapshot.header
        if header is None or snapshot.path is None:
            self.format_label.setText("")
            self.format_label.setToolTip("")
            return
        text = f"btsnoop v{header.version} · 链路 {header.datalink_text}"
        if header.iso_timestamp_unix_us is not None:
            text += f" · 文件头时间 {format_datetime_us(header.iso_timestamp_unix_us)}"
        self.format_label.setText(text)
        self.format_label.setToolTip(text)

    def _sync_stats(self, snapshot: HciSnapshot) -> None:
        self.stats_label.setText(
            f"记录 {snapshot.total:,} · 命令 {snapshot.commands:,} · 事件 {snapshot.events:,}"
            f" · ACL {snapshot.acl:,} · SCO {snapshot.sco:,} · ISO {snapshot.iso:,}"
            f" · 未知 {snapshot.unknown:,} · 丢包 {snapshot.drops:,}"
        )
        if snapshot.first_timestamp_us is None or snapshot.last_timestamp_us is None:
            self.time_label.setText("")
            return
        self.time_label.setText(
            f"时间 {format_time_us(snapshot.first_timestamp_us)}"
            f" – {format_time_us(snapshot.last_timestamp_us)}"
        )

    def _sync_table(self, snapshot: HciSnapshot) -> None:
        rows = snapshot.rows[: self._max_rows]
        if rows == self._shown_rows:
            return
        self._shown_rows = rows
        self._updating_table = True
        self.table.setUpdatesEnabled(False)
        self.table.blockSignals(True)
        try:
            self.table.clearContents()
            self.table.setRowCount(len(rows))
            for line, row in enumerate(rows):
                values = (
                    str(row.index),
                    format_time_us(row.unix_timestamp_us),
                    DIRECTION_LABELS.get(row.direction, row.direction),
                    KIND_LABELS.get(row.kind, row.kind),
                    f"{row.length}",
                    row.summary,
                )
                for column, value in enumerate(values):
                    item = QTableWidgetItem(value)
                    if column in (0, 4):
                        item.setTextAlignment(
                            Qt.AlignmentFlag.AlignRight | Qt.AlignmentFlag.AlignVCenter
                        )
                    if column == 5:
                        item.setToolTip(value)
                    self.table.setItem(line, column, item)
        finally:
            self.table.blockSignals(False)
            self.table.setUpdatesEnabled(True)
            self._updating_table = False

    def _sync_message(self, snapshot: HciSnapshot) -> None:
        if snapshot.state == HciState.ERROR:
            self._show_message(snapshot.error or "读取日志失败", _ERROR_COLOR)
            return
        if snapshot.querying:
            self._show_message("正在筛选…", _NOTICE_COLOR)
            return
        if snapshot.state == HciState.LOADING:
            self._show_message(
                f"正在读取日志… 已解析 {snapshot.progress_records:,} 条"
                f"（{snapshot.progress_bytes:,} 字节）",
                _NOTICE_COLOR,
            )
            return
        if snapshot.state == HciState.IDLE and snapshot.path is None:
            self._show_message("打开 Android btsnoop 日志（btsnoop_hci.log）查看 HCI 命令与事件")
            return
        notices: list[str] = []
        if snapshot.truncated:
            notices.append(f"日志在读取中被截断：{snapshot.error or '记录不完整'}")
        rows_truncated = snapshot.rows_truncated or len(snapshot.rows) > self._max_rows
        if rows_truncated:
            shown = min(len(snapshot.rows), self._max_rows)
            if snapshot.filter.is_empty:
                notices.append(
                    f"共 {snapshot.matches:,} 条记录，只显示前 {shown:,} 行（已截断）"
                )
            else:
                notices.append(
                    f"共 {snapshot.matches:,} 条匹配，只显示前 {shown:,} 行（已截断）"
                )
        if notices:
            self._show_message("；".join(notices), _NOTICE_COLOR)
            return
        if snapshot.state == HciState.READY and snapshot.total == 0:
            self._show_message("日志里没有记录", _NOTICE_COLOR)
            return
        if (
            snapshot.state == HciState.READY
            and not snapshot.filter.is_empty
            and snapshot.matches == 0
        ):
            self._show_message("没有匹配的记录", _NOTICE_COLOR)
            return
        self._show_message("")

    def _show_message(self, text: str, color: str = _NOTICE_COLOR) -> None:
        palette = self.message_label.palette()
        palette.setColor(QPalette.ColorRole.WindowText, QColor(color))
        self.message_label.setPalette(palette)
        self.message_label.setText(text)
        self.message_label.setToolTip(text)

    # ---- detail -------------------------------------------------------------------

    def _on_selection_changed(self) -> None:
        if self._updating_table:
            return
        try:
            self._show_selected()
        except Exception:  # noqa: BLE001 - this runs inside a Qt slot
            _LOG.exception("hci pane: showing the selected record failed")
            self._show_message("显示选中记录失败（详见日志）", _ERROR_COLOR)

    def _show_selected(self) -> None:
        line = self.table.currentRow()
        if line < 0 or line >= len(self._shown_rows):
            self.detail_view.clear()
            return
        record_index = self._shown_rows[line].index
        detail = self._api.record(record_index)
        if detail is None:
            self.detail_view.setPlainText("这条记录已不在当前日志里（日志可能已经更换）")
            return
        self.detail_view.setPlainText(describe_detail(detail))

    # ---- user actions -------------------------------------------------------------

    def _on_open_clicked(self) -> None:
        try:
            self._open_log()
        except Exception:  # noqa: BLE001 - this runs inside a Qt slot
            _LOG.exception("hci pane: opening a log failed")
            self._show_message("打开日志失败（详见日志）", _ERROR_COLOR)

    def _open_log(self) -> None:
        path = self._file_picker(self)
        if not path:
            return
        try:
            self._api.load(path)
        except Exception as exc:  # noqa: BLE001 - reported, the pane stays usable
            self._show_message(str(exc), _ERROR_COLOR)
            return
        self._remember_last_dir(path)

    def _remember_last_dir(self, path: str) -> None:
        directory = str(Path(path).parent)
        try:
            self._settings.set(SETTING_LAST_DIR, directory)
        except Exception as exc:  # noqa: BLE001 - a read-only store must not break the open
            self._last_dir = directory
            self._show_message(f"保存最近目录失败：{exc}（本次仍可继续）", _ERROR_COLOR)
            return
        self._last_dir = directory

    def _on_filter_changed(self, *_args: object) -> None:
        try:
            self._apply_filter()
        except Exception:  # noqa: BLE001 - this runs inside a Qt slot
            _LOG.exception("hci pane: applying the filter failed")
            self._show_message("筛选失败（详见日志）", _ERROR_COLOR)

    def _on_search_changed(self, _text: str) -> None:
        self._search_timer.start()

    def _on_search_timeout(self) -> None:
        self._on_filter_changed()

    def _on_clear_filter_clicked(self) -> None:
        try:
            self._search_timer.stop()
            for box in self._kind_boxes.values():
                box.blockSignals(True)
                box.setChecked(True)
                box.blockSignals(False)
            self.direction_combo.blockSignals(True)
            self.direction_combo.setCurrentIndex(0)
            self.direction_combo.blockSignals(False)
            self.search_edit.blockSignals(True)
            self.search_edit.clear()
            self.search_edit.blockSignals(False)
            self._apply_filter()
        except Exception:  # noqa: BLE001 - this runs inside a Qt slot
            _LOG.exception("hci pane: clearing the filter failed")
            self._show_message("清空筛选失败（详见日志）", _ERROR_COLOR)

    def _apply_filter(self) -> None:
        filter = self.filter_from_bar()
        try:
            self._api.set_filter(filter)
        except Exception as exc:  # noqa: BLE001 - reported, the pane stays usable
            self._show_message(f"筛选失败：{exc}", _ERROR_COLOR)

    # ---- introspection ------------------------------------------------------------

    def filter_from_bar(self) -> HciFilter:
        """The filter the controls describe (all kinds checked = no kind restriction)."""
        kinds = frozenset(
            kind for kind, box in self._kind_boxes.items() if box.isChecked()
        )
        if len(kinds) == len(self._kind_boxes):
            kinds = frozenset()
        direction = self.direction_combo.currentData()
        directions = frozenset() if direction is None else frozenset({direction})
        return HciFilter(kinds=kinds, directions=directions, text=self.search_edit.text())

    @property
    def snapshot(self) -> HciSnapshot | None:
        return self._snapshot

    @property
    def shown_rows(self) -> tuple[HciRow, ...]:
        return self._shown_rows

    def message_text(self) -> str:
        return self.message_label.text()

    def detail_text(self) -> str:
        return self.detail_view.toPlainText()


def describe_detail(detail: HciDetail) -> str:
    """The detail view's text: the row, the decoded fields and the raw bytes."""
    row = detail.row
    lines = [
        f"序号: {row.index}",
        f"时间: {format_datetime_us(row.unix_timestamp_us)}（Unix 微秒 {row.unix_timestamp_us}）",
        f"方向: {DIRECTION_DETAIL.get(row.direction, row.direction)}",
        f"类型: {KIND_LABELS.get(row.kind, row.kind)}",
        f"长度: {row.length} 字节",
        f"摘要: {row.summary}",
        "",
    ]
    lines.extend(f"{name}: {value}" for name, value in detail.fields)
    lines.extend(["", "原始 hex:", format_hex_block(detail.hex)])
    return "\n".join(lines)
