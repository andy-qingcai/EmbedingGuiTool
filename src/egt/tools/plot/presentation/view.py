"""Display stage, segment 4: the plot pane - data source, chart, series table, parser.

Everything that touches data goes through the injected :class:`PlotApi`
facade; this widget holds no parsing logic of its own and never touches
infrastructure. Opening a serial port leaves only from the user's own click
(「打开串口…」 -> dialog -> ``api.open_serial``).

Rows: the pane keeps its own copy of the rows (a display-side
:class:`SeriesStore`) fed by ``RowBatch`` events. When its bridge overflows,
and once when the tool is activated, the copy is rebuilt with
``api.read_rows`` - so a slow display costs pixels for a moment, never data.
Failures raised by ``api.*`` are shown verbatim in an inline red label.

Settings keys (prefix ``plot.``): ``plot.window_mode`` ``plot.window_points``
``plot.series_colors`` ``plot.series_hidden`` ``plot.parser``
``plot.last.encoding``. They are written by the user's own actions only, never
when the pane is built, and a store that cannot be written is reported in the
error label and the log - the setting holds for this run and is lost with it.
"""

from __future__ import annotations

import logging
import math
from collections.abc import Callable, Sequence
from typing import Any

from PyQt6.QtCore import Qt, QTimer
from PyQt6.QtGui import QColor, QPalette
from PyQt6.QtWidgets import (
    QAbstractItemView,
    QCheckBox,
    QColorDialog,
    QComboBox,
    QDialog,
    QFileDialog,
    QFrame,
    QGridLayout,
    QHBoxLayout,
    QHeaderView,
    QLabel,
    QLineEdit,
    QMessageBox,
    QPushButton,
    QScrollArea,
    QScrollBar,
    QSizePolicy,
    QSpinBox,
    QTableWidget,
    QTableWidgetItem,
    QTabWidget,
    QVBoxLayout,
    QWidget,
)

from egt.platform.application.settings import SettingsError, SettingsService
from egt.tools.plot.application.dtos import PlotSnapshot, RowBatch, SourceInfo
from egt.tools.plot.application.facade import PlotApi
from egt.tools.plot.application.ports import SourceError
from egt.tools.plot.domain.errors import ParserSpecError, SourceNotFoundError
from egt.tools.plot.domain.spec import BYTE_ORDERS, ParseKind, ParserSpec, split_field_names
from egt.tools.plot.domain.store import SeriesStore
from egt.tools.plot.presentation.chart import (
    MIN_SPAN,
    LineChart,
    Trace,
    format_value,
    palette_color,
)
from egt.tools.plot.presentation.open_dialog import OpenSerialDialog

SETTINGS_PREFIX = "plot."
SETTING_WINDOW_MODE = "plot.window_mode"
SETTING_WINDOW_POINTS = "plot.window_points"
SETTING_SERIES_COLORS = "plot.series_colors"
SETTING_SERIES_HIDDEN = "plot.series_hidden"
SETTING_PARSER = "plot.parser"
SETTING_LAST_ENCODING = "plot.last.encoding"

DEFAULT_WINDOW_POINTS = 1000
#: Series names remembered in the settings (the oldest are dropped past this).
MAX_REMEMBERED_SERIES = 200
#: Offered text encodings for files (a serial session brings its own).
FILE_ENCODINGS = ("utf-8", "gbk", "gb18030", "latin-1", "ascii")
#: How long an overflow notice stays up.
NOTICE_MS = 5000

_LOG = logging.getLogger(__name__)

_ERROR_COLOR = "#cf222e"
_NOTICE_COLOR = "#9a6700"
_CUSTOM = "custom"  # delimiter combo data for "typed by the user"
_COLUMNS = ("显示", "颜色", "名称", "当前值", "最小", "最大")
_NO_VALUE = (None, None, None)

ColorPicker = Callable[[QColor], QColor | None]
FilePicker = Callable[[QWidget], str | None]
ImagePicker = Callable[[QWidget], str | None]
#: ``(title, message)`` -> whether the user confirmed a destructive display action.
Confirmer = Callable[[str, str], bool]
#: ``(endpoint, baudrate, label)`` the serial picker returns, or ``None`` when cancelled.
SerialRequest = tuple[str, int, str | None]
SerialPicker = Callable[[QWidget, PlotApi, SettingsService], SerialRequest | None]


def default_color_picker(initial: QColor) -> QColor | None:
    """The production colour chooser (never used in tests)."""
    color = QColorDialog.getColor(initial, None, "选择曲线颜色")
    return color if color.isValid() else None


def default_file_picker(parent: QWidget) -> str | None:
    """The production file chooser (never used in tests)."""
    path, _chosen_filter = QFileDialog.getOpenFileName(
        parent, "打开数据文件", "", "数据文件 (*.csv *.txt *.log *.dat *.bin);;所有文件 (*)"
    )
    return path or None


def default_confirmer(title: str, message: str) -> bool:
    """The production confirmation for clearing the view (never used in tests)."""
    answer = QMessageBox.question(
        None,
        title,
        message,
        QMessageBox.StandardButton.Yes | QMessageBox.StandardButton.No,
        QMessageBox.StandardButton.No,
    )
    return answer == QMessageBox.StandardButton.Yes


def default_image_picker(parent: QWidget) -> str | None:
    """The production "save the chart" chooser (never used in tests)."""
    path, _chosen_filter = QFileDialog.getSaveFileName(
        parent, "保存曲线图片", "plot.png", "PNG 图片 (*.png)"
    )
    return path or None


def default_serial_picker(
    parent: QWidget, api: PlotApi, settings: SettingsService
) -> SerialRequest | None:
    """The production port dialog (never used in tests)."""
    dialog = OpenSerialDialog(api, settings, parent)
    if dialog.exec() != QDialog.DialogCode.Accepted:
        return None
    return (dialog.endpoint, dialog.baudrate or 115200, dialog.label)


def _styled(text: str, color: str) -> QLabel:
    label = QLabel(text)
    label.setWordWrap(True)
    palette = label.palette()
    palette.setColor(QPalette.ColorRole.WindowText, QColor(color))
    label.setPalette(palette)
    return label


def _value_text(value: float | None) -> str:
    return "–" if value is None else format_value(value)


class PlotPane(QWidget):
    """The dockable pane of the plot tool (one data source, one chart)."""

    def __init__(
        self,
        api: PlotApi,
        *,
        settings: SettingsService | None = None,
        max_rows: int = 200_000,
        color_picker: ColorPicker | None = None,
        file_picker: FilePicker | None = None,
        serial_picker: SerialPicker | None = None,
        image_picker: ImagePicker | None = None,
        confirmer: Confirmer | None = None,
        parent: QWidget | None = None,
    ) -> None:
        super().__init__(parent)
        self._api = api
        self._settings = settings if settings is not None else SettingsService()
        self._color_picker: ColorPicker = color_picker or default_color_picker
        self._file_picker: FilePicker = file_picker or default_file_picker
        self._serial_picker: SerialPicker = serial_picker or default_serial_picker
        self._image_picker: ImagePicker = image_picker or default_image_picker
        self._confirmer: Confirmer = confirmer or default_confirmer
        self._store = SeriesStore(max_rows=max_rows)
        self._traces: dict[str, Trace] = {}
        self._swatches: dict[str, QPushButton] = {}
        self._series_colors: dict[str, str] = {}
        self._hidden: set[str] = set()
        self._snapshot: PlotSnapshot | None = None
        self._applied_parser: ParserSpec | None = None
        self._bar_base = ParserSpec()
        self._expect_reset = False
        self._rebuilding = False
        self._paused = False
        self._updating_table = False
        self._error_from_snapshot = False
        self._sessions_key: list[tuple[str, str]] = []
        self._sessions_selected: str | None = None  # the entry the combo last showed
        self._palette_next = 0
        self._build_ui()
        self._load_settings()

    # ---- UI construction --------------------------------------------------------

    def _build_ui(self) -> None:
        # -- where the bytes come from -------------------------------------------
        self.session_combo = QComboBox()
        self.session_combo.setMinimumWidth(150)
        self.session_combo.addItem("选择已有串口会话…", None)
        self.session_combo.activated.connect(self._on_session_chosen)

        self.open_serial_button = QPushButton("打开串口…")
        self.open_serial_button.clicked.connect(self._on_open_serial_clicked)
        self.open_file_button = QPushButton("打开文件…")
        self.open_file_button.clicked.connect(self._on_open_file_clicked)

        self.encoding_combo = QComboBox()
        for encoding in FILE_ENCODINGS:
            self.encoding_combo.addItem(encoding)
        self.encoding_combo.setToolTip("读取文件时用的文本编码；串口会话用它自己的编码")

        self.detach_button = QPushButton("断开")
        self.detach_button.clicked.connect(self._on_detach_clicked)
        self.clear_button = QPushButton("清空数据…")
        self.clear_button.clicked.connect(self._on_clear_clicked)

        row0 = QHBoxLayout()
        row0.addWidget(QLabel("数据源"))
        row0.addWidget(self.session_combo)
        row0.addWidget(self.open_serial_button)
        row0.addWidget(self.open_file_button)
        row0.addWidget(QLabel("编码"))
        row0.addWidget(self.encoding_combo)
        row0.addStretch(1)
        row0.addWidget(self.detach_button)
        row0.addWidget(self.clear_button)

        # -- the source and its state ----------------------------------------------
        self.source_label = QLabel("未选择数据源")
        self.state_label = QLabel()

        # -- chart + scroll ----------------------------------------------------------
        self.chart = LineChart()
        self.chart.set_store(self._store)
        self.chart.set_follow_listener(self._on_chart_follow_changed)
        self.chart.set_view_listener(self._sync_scrollbar)
        # One gray line under the chart says how to navigate it; it never
        # widens the pane (Ignored horizontally) and costs a text line of height.
        self.chart_hint = _styled(
            "滚轮缩放 · 双指滑动平移 · 捏合缩放 · 双击复位", "#6e7781"
        )
        self.chart_hint.setSizePolicy(QSizePolicy.Policy.Ignored, QSizePolicy.Policy.Preferred)
        self.chart_hint.setToolTip(self.chart.toolTip())
        self.scrollbar = QScrollBar(Qt.Orientation.Horizontal)
        self.scrollbar.valueChanged.connect(self._on_scrolled)

        # -- series table --------------------------------------------------------------
        # A page of the side panel: its visibility is the tab widget's. With no
        # series it shows its headers alone.
        self.series_table = QTableWidget(0, len(_COLUMNS))
        self.series_table.setHorizontalHeaderLabels(_COLUMNS)
        self.series_table.verticalHeader().setVisible(False)
        self.series_table.setSelectionMode(QAbstractItemView.SelectionMode.NoSelection)
        self.series_table.setEditTriggers(QAbstractItemView.EditTrigger.NoEditTriggers)
        self.series_table.setAlternatingRowColors(True)
        header = self.series_table.horizontalHeader()
        header.setSectionResizeMode(QHeaderView.ResizeMode.ResizeToContents)
        header.setSectionResizeMode(2, QHeaderView.ResizeMode.Stretch)
        self.series_table.itemChanged.connect(self._on_table_item_changed)

        # -- display options ------------------------------------------------------------
        self.window_combo = QComboBox()
        self.window_combo.addItem("滚动窗口", "window")
        self.window_combo.addItem("全部", "all")
        self.window_combo.currentIndexChanged.connect(self._on_window_mode_changed)

        self.window_spin = QSpinBox()
        # The smallest window is the smallest span the chart can hold: a
        # narrower one would be widened by the first drag or zoom.
        self.window_spin.setRange(int(MIN_SPAN), 1_000_000)
        self.window_spin.setSuffix(" 点")
        self.window_spin.valueChanged.connect(self._on_window_points_changed)

        self.follow_check = QCheckBox("跟随最新")
        self.follow_check.setChecked(True)
        self.follow_check.toggled.connect(self.chart.set_follow)

        self.pause_check = QCheckBox("暂停")
        self.pause_check.toggled.connect(self.set_paused)

        self.reset_button = QPushButton("复位缩放")
        self.reset_button.clicked.connect(self.chart.reset_zoom)

        self.save_image_button = QPushButton("保存图片…")
        self.save_image_button.setToolTip("把当前图表保存为 PNG（只含图表，不含右侧表格）")
        self.save_image_button.setEnabled(False)
        self.save_image_button.clicked.connect(self._on_save_image_clicked)

        self.zoom_out_button = QPushButton("缩小")
        self.zoom_out_button.setToolTip("缩小：可见范围放大到 125%（以中心为锚点）")
        self.zoom_out_button.clicked.connect(self._on_zoom_out_clicked)
        self.zoom_in_button = QPushButton("放大")
        self.zoom_in_button.setToolTip("放大：可见范围缩到 80%（以中心为锚点）")
        self.zoom_in_button.clicked.connect(self._on_zoom_in_clicked)

        # -- parser ------------------------------------------------------------------------
        self.kind_combo = QComboBox()
        for label, kind in (
            ("自动", ParseKind.AUTO),
            ("分隔数值", ParseKind.DELIMITED),
            ("key=value", ParseKind.KEY_VALUE),
            ("正则", ParseKind.REGEX),
            ("二进制定长帧", ParseKind.BINARY),
        ):
            self.kind_combo.addItem(label, kind)
        self.kind_combo.currentIndexChanged.connect(self._update_parser_fields)

        self.delimiter_combo = QComboBox()
        self.delimiter_combo.setEditable(True)
        for label, delimiter in (
            ("自动", None),
            ("逗号 ,", ","),
            ("制表符 Tab", "\t"),
            ("空格", " "),
            ("分号 ;", ";"),
            ("自定义…", _CUSTOM),
        ):
            self.delimiter_combo.addItem(label, delimiter)

        self.header_combo = QComboBox()
        for label, has_header in (
            ("表头：自动判断", None),
            ("表头：首行", True),
            ("表头：无", False),
        ):
            self.header_combo.addItem(label, has_header)

        self.pattern_edit = QLineEdit()
        self.pattern_edit.setPlaceholderText(r"例如 (?P<temp>\d+\.?\d*)\s*,\s*(?P<hum>\d+\.?\d*)")

        self.frame_header_edit = QLineEdit()
        self.frame_header_edit.setPlaceholderText("AA 55（可留空）")

        self.frame_length_spin = QSpinBox()
        self.frame_length_spin.setRange(1, 4096)
        self.frame_length_spin.setSuffix(" 字节")

        self.byte_order_combo = QComboBox()
        for order in BYTE_ORDERS:
            self.byte_order_combo.addItem("小端 (<)" if order == "<" else "大端 (>)", order)

        self.field_format_edit = QLineEdit()
        self.field_format_edit.setPlaceholderText("例如 BB8sB")

        self.field_names_edit = QLineEdit()
        self.field_names_edit.setPlaceholderText("数值字段名，留空为 f1 f2 …")

        self.apply_parser_button = QPushButton("应用")
        self.apply_parser_button.clicked.connect(self._on_apply_parser_clicked)

        # -- the side panel: three pages, one visible at a time -----------------------
        # The pane is laid out wide rather than tall (it docks as a strip across
        # the window): the chart on the left, everything that configures it on
        # the right. Stacked below the chart, the controls alone would ask for
        # half the window's height.
        display_page = QWidget()
        display_page.setObjectName("plot-display-page")
        display_grid = QGridLayout(display_page)
        display_grid.setContentsMargins(8, 8, 8, 8)
        display_grid.addWidget(QLabel("范围"), 0, 0)
        display_grid.addWidget(self.window_combo, 0, 1)
        display_grid.addWidget(QLabel("最近"), 0, 2)
        display_grid.addWidget(self.window_spin, 0, 3)
        display_grid.addWidget(self.follow_check, 1, 0, 1, 2)
        display_grid.addWidget(self.pause_check, 1, 2)
        view_buttons = QHBoxLayout()
        view_buttons.setContentsMargins(0, 0, 0, 0)
        view_buttons.addWidget(self.zoom_out_button)
        view_buttons.addWidget(self.zoom_in_button)
        view_buttons.addWidget(self.reset_button)
        view_buttons.addStretch(1)
        display_grid.addLayout(view_buttons, 2, 0, 1, 4)
        display_grid.addWidget(self.save_image_button, 3, 0, 1, 4)
        display_grid.setColumnStretch(1, 1)
        display_grid.setColumnStretch(3, 1)

        parser_page = QWidget()
        parser_page.setObjectName("plot-parser-page")
        parser_layout = QVBoxLayout(parser_page)
        parser_layout.setContentsMargins(8, 8, 8, 8)
        # The pane docks as a strip whose height is the user's, so the fields
        # scroll instead of growing the pane (no parse kind may push the window
        # past the screen). The rows are packed for the strip's smallest height:
        # the text kinds fit it whole; the binary one shows all but its optional
        # names there.
        self.parser_scroll = QScrollArea()
        self.parser_scroll.setWidgetResizable(True)
        self.parser_scroll.setFrameShape(QFrame.Shape.NoFrame)
        self.parser_scroll.setHorizontalScrollBarPolicy(Qt.ScrollBarPolicy.ScrollBarAlwaysOff)
        fields = QWidget()
        fields.setObjectName("plot-parser-fields")
        self.parser_grid = QGridLayout(fields)
        self.parser_grid.setContentsMargins(0, 0, 0, 0)
        self.parser_grid.addWidget(QLabel("解析"), 0, 0)
        self.parser_grid.addWidget(self.kind_combo, 0, 1, 1, 2)
        self.parser_grid.addWidget(
            self.apply_parser_button,
            0,
            3,
            1,
            1,
            Qt.AlignmentFlag.AlignRight | Qt.AlignmentFlag.AlignVCenter,
        )
        self._parser_labels: dict[QWidget, QLabel] = {}
        for row, column, label, widget in (
            (1, 0, "分隔符", self.delimiter_combo),
            (2, 0, "", self.header_combo),
            (1, 0, "帧长", self.frame_length_spin),
            (1, 2, "字节序", self.byte_order_combo),
            (2, 0, "格式", self.field_format_edit),
            (3, 0, "帧头", self.frame_header_edit),
            (4, 0, "字段名", self.field_names_edit),
            (5, 0, "正则", self.pattern_edit),
        ):
            caption = QLabel(label)
            self._parser_labels[widget] = caption
            self.parser_grid.addWidget(caption, row, column)
            self.parser_grid.addWidget(widget, row, column + 1, 1, 1 if column else 3)
        self.parser_grid.setColumnStretch(1, 1)
        self.parser_grid.setColumnStretch(3, 1)
        # A short page stays packed at the top of the scroll area instead of
        # spreading its rows over the height it was given.
        self.parser_grid.setAlignment(Qt.AlignmentFlag.AlignTop)
        self.parser_scroll.setWidget(fields)
        parser_layout.addWidget(self.parser_scroll)

        self.side_tabs = QTabWidget()
        self.side_tabs.addTab(self.series_table, "曲线")
        self.side_tabs.addTab(display_page, "显示")
        self.side_tabs.addTab(parser_page, "解析")
        self.side_tabs.setMinimumWidth(330)

        # -- status -----------------------------------------------------------------------
        self.stats_label = QLabel()
        self.notice_label = _styled("", _NOTICE_COLOR)
        self.notice_label.hide()
        self.error_label = _styled("", _ERROR_COLOR)
        self.error_label.hide()
        self._notice_timer = QTimer(self)
        self._notice_timer.setSingleShot(True)
        self._notice_timer.setInterval(NOTICE_MS)
        self._notice_timer.timeout.connect(self.notice_label.hide)

        layout = QVBoxLayout(self)
        layout.addLayout(row0)
        body = QHBoxLayout()
        chart_column = QVBoxLayout()
        chart_column.addWidget(self.chart, 1)
        chart_column.addWidget(self.chart_hint)
        chart_column.addWidget(self.scrollbar)
        body.addLayout(chart_column, 1)
        body.addWidget(self.side_tabs)
        layout.addLayout(body, 1)
        status_row = QHBoxLayout()
        status_row.addWidget(self.source_label)
        status_row.addWidget(self.state_label)
        status_row.addStretch(1)
        status_row.addWidget(self.stats_label)
        layout.addLayout(status_row)
        layout.addWidget(self.notice_label)
        layout.addWidget(self.error_label)
        self._update_parser_fields()

    # ---- settings ----------------------------------------------------------------

    def _load_settings(self) -> None:
        """Show what was remembered - and write nothing back for it.

        The controls are filled with their signals blocked: setting a value
        from the settings is not the user changing it, and a slot that saves
        would write defaults over a missing key (or raise, from a constructor,
        on a store that cannot be written).
        """
        # A settings file is the user's to edit: a value of the wrong shape is
        # taken as absent - it must never keep the pane from being built.
        stored = self._settings.get(SETTING_SERIES_COLORS)
        self._series_colors = (
            {
                name: text
                for name, text in stored.items()
                if isinstance(name, str) and isinstance(text, str) and QColor(text).isValid()
            }
            if isinstance(stored, dict)
            else {}
        )
        hidden = self._settings.get(SETTING_SERIES_HIDDEN)
        self._hidden = (
            {name for name in hidden if isinstance(name, str)}
            if isinstance(hidden, (list, tuple))
            else set()
        )
        points = self._settings.get(SETTING_WINDOW_POINTS, DEFAULT_WINDOW_POINTS)
        if not isinstance(points, int) or isinstance(points, bool) or points < MIN_SPAN:
            points = DEFAULT_WINDOW_POINTS
        mode = self._settings.get(SETTING_WINDOW_MODE, "window")
        index = self.encoding_combo.findText(
            str(self._settings.get(SETTING_LAST_ENCODING, "utf-8"))
        )
        for control in (self.window_spin, self.window_combo, self.encoding_combo):
            control.blockSignals(True)
        try:
            # Clamped here: PyQt raises OverflowError for a value past the C++ int.
            self.window_spin.setValue(min(max(int(MIN_SPAN), points), self.window_spin.maximum()))
            self.window_combo.setCurrentIndex(1 if mode == "all" else 0)
            self.encoding_combo.setCurrentIndex(index if index >= 0 else 0)
        finally:
            for control in (self.window_spin, self.window_combo, self.encoding_combo):
                control.blockSignals(False)
        # The window size is the chart's even while every row is shown, so
        # leaving "all" shows that many rows again.
        self.chart.show_window(self.window_spin.value())
        if mode == "all":
            self.chart.show_all()
        self.fill_parser_bar(self.stored_parser() or ParserSpec())

    def _save_series_settings(self) -> None:
        colors = dict(self._series_colors)
        for name in list(colors)[: max(0, len(colors) - MAX_REMEMBERED_SERIES)]:
            del colors[name]
        self._series_colors = colors
        self._persist(SETTING_SERIES_COLORS, colors)
        self._persist(SETTING_SERIES_HIDDEN, self._remembered_hidden())

    def _remembered_hidden(self) -> list[str]:
        """The hidden names to remember: at most ``MAX_REMEMBERED_SERIES``, those on show first."""
        shown = [name for name in self._traces if name in self._hidden]
        others = sorted(self._hidden.difference(shown))
        return sorted(shown) + others[: max(0, MAX_REMEMBERED_SERIES - len(shown))]

    def _persist(self, key: str, value: Any) -> None:
        """Remember ``value`` for the next run; a store that cannot be written is reported.

        The service keeps the value for this run even when saving it failed, so
        the setting holds until the window closes: the label says that too.
        """
        try:
            self._settings.set(key, value)
        except SettingsError as exc:
            _LOG.error("设置 %s 保存失败（本次运行仍然有效，重启后丢失）：%s", key, exc)
            self._show_error(f"设置保存失败：{exc}（本次运行仍然有效，重启后丢失）")

    # ---- data in (called by the module's bridge dispatch, GUI thread) --------------------

    def apply_batch(self, batch: RowBatch) -> None:
        """Fold one batch of new rows into the display's copy."""
        if self._append(batch):
            self._rows_changed()

    def apply_snapshot(self, snapshot: PlotSnapshot) -> None:
        """Refresh every state-derived control (a structural change)."""
        reset = self._sync_epoch(snapshot)
        self._snapshot = snapshot
        self._sync_sessions(snapshot.sources)
        self._sync_source(snapshot)
        self._sync_parser_bar(snapshot.parser)
        self._sync_traces([stats.name for stats in snapshot.series])
        self._sync_stats(snapshot)
        if snapshot.error is not None:
            self._show_error(snapshot.error, from_snapshot=True)
        elif self._error_from_snapshot:
            self._hide_error()
        if reset:
            self.chart.reset_zoom()
            self._rows_changed()

    def apply_stats(self, snapshot: PlotSnapshot) -> None:
        """Refresh counters and the series table (a stats-only push)."""
        reset = self._sync_epoch(snapshot)
        self._snapshot = snapshot
        self._sync_traces([stats.name for stats in snapshot.series])
        self._sync_stats(snapshot)
        if reset:
            self.chart.reset_zoom()
            self._rows_changed()

    def show_overflow(self, dropped: int) -> None:
        """The bridge dropped display events: say so and rebuild the copy."""
        try:
            self.rebuild()
        except Exception as exc:  # noqa: BLE001 - the copy is stale: the user must know
            _LOG.error(
                "显示跟不上数据，且按处理侧的数据重建失败：%s", exc, exc_info=True
            )
            self._show_error(
                f"显示跟不上数据：丢弃了 {dropped} 个显示事件，按处理侧的数据重建失败："
                f"{exc}（画面可能不完整，重新打开数据源可恢复）"
            )
            return
        self._show_notice(
            f"显示跟不上数据：丢弃了 {dropped} 个显示事件，曲线已按处理侧的数据重建"
        )

    def rebuild(self) -> None:
        """Re-read the state and every row from the facade (first sync, after overflow)."""
        if self._rebuilding:
            return
        self._rebuilding = True
        try:
            self.apply_snapshot(self._api.snapshot())
            self._fill_to(self._snapshot.rows if self._snapshot is not None else 0)
        finally:
            self._rebuilding = False
        self._rows_changed()

    def set_paused(self, paused: bool) -> None:
        """Hold the picture where it is; rows keep arriving in the background copy."""
        self._paused = paused
        if paused:
            self.chart.freeze()
        else:
            self.chart.unfreeze()
            self.chart.refresh()
        self.pause_check.blockSignals(True)
        self.pause_check.setChecked(paused)
        self.pause_check.blockSignals(False)

    # ---- introspection (tests and the module) ------------------------------------------

    @property
    def snapshot(self) -> PlotSnapshot | None:
        return self._snapshot

    @property
    def row_count(self) -> int:
        return self._store.row_count

    @property
    def first_index(self) -> int:
        return self._store.first_index

    @property
    def series_names(self) -> tuple[str, ...]:
        return tuple(self._traces)

    @property
    def is_paused(self) -> bool:
        return self._paused

    @property
    def error_text(self) -> str:
        """The error on show, or ``''``."""
        return self.error_label.text() if not self.error_label.isHidden() else ""

    @property
    def notice_text(self) -> str:
        return self.notice_label.text() if not self.notice_label.isHidden() else ""

    def trace(self, name: str) -> Trace | None:
        return self._traces.get(name)

    def value_at(self, name: str, index: int) -> float | None:
        return self._store.value_at(name, index)

    def stored_parser(self) -> ParserSpec | None:
        """The parser saved in the settings, when it is usable; else ``None``."""
        data = self._settings.get(SETTING_PARSER, None)
        if not isinstance(data, dict) or not data:
            return None
        try:
            return ParserSpec.from_dict(data).validated()
        except ParserSpecError:
            return None

    # ---- rows ------------------------------------------------------------------------------

    def _sync_epoch(self, snapshot: PlotSnapshot) -> bool:
        """Whether the worker renumbered its rows, dropping the display's copy if so.

        A new parser always renumbers; a new source starts at 0 rows. A source
        that merely went away (detach) keeps its rows: no reset for that.
        """
        reset = (
            self._expect_reset
            or snapshot.parser != self._applied_parser
            or snapshot.rows < self._store.end_index
        )
        self._expect_reset = False
        self._applied_parser = snapshot.parser
        if reset and self._store.row_count:
            self._store = SeriesStore(max_rows=self._store.max_rows)
            self.chart.set_store(self._store)
            self.save_image_button.setEnabled(False)
            return True
        return reset

    def _append(self, batch: RowBatch) -> bool:
        """Add the rows of ``batch`` the copy lacks yet; False when there were none."""
        store = self._store
        if self._ensure_traces(batch.series):
            self._rebuild_table()
        if batch.start_index > store.end_index:
            self._fill_to(batch.start_index)
        if not store.row_count and batch.start_index > store.first_index:
            # The facade kept nothing before this batch: the copy starts here
            # rather than filling the gap with rows that never existed.
            store.restart_at(batch.start_index)
        end = store.end_index
        if batch.start_index + len(batch) <= end:
            return False
        offset = max(0, end - batch.start_index)
        columns = {
            name: values[offset:] for name, values in zip(batch.series, batch.values, strict=True)
        }
        store.extend(batch.start_index + offset, batch.timestamps[offset:], columns)
        return True

    def _fill_to(self, target: int) -> None:
        """Read rows up to ``target`` from the facade, chunk by chunk."""
        store = self._store
        while store.end_index < target:
            batch = self._api.read_rows(store.end_index, target)
            if batch is None or not self._append(batch):
                return

    def _rows_changed(self) -> None:
        # Rows can arrive between two snapshots: the Clear button follows the copy.
        self.clear_button.setEnabled(self._store.end_index > 0)
        self.save_image_button.setEnabled(self._store.end_index > 0)
        self._sync_scrollbar()
        if not self._paused:
            self.chart.refresh()

    # ---- traces and the table --------------------------------------------------------------

    def _ensure_trace(self, name: str) -> bool:
        if name in self._traces:
            return False
        stored = self._series_colors.get(name)
        color = QColor(stored) if stored else palette_color(self._palette_next)
        self._palette_next += 1
        self._traces[name] = Trace(name, color, name not in self._hidden)
        self.chart.set_traces(self._trace_list())
        return True

    def _ensure_traces(self, names: Sequence[str]) -> bool:
        """Make sure every name has a trace; True when at least one was added."""
        changed = False
        for name in names:
            changed = self._ensure_trace(name) or changed
        return changed

    def _sync_traces(self, names: Sequence[str]) -> None:
        changed = self._ensure_traces(names)
        keep = set(names)
        for name in [name for name in self._traces if name not in keep]:
            del self._traces[name]
            changed = True
        if changed:
            self.chart.set_traces(self._trace_list())
            self._rebuild_table()

    def _trace_list(self) -> list[Trace]:
        return list(self._traces.values())

    def _rebuild_table(self) -> None:
        self._updating_table = True
        try:
            self.series_table.setRowCount(0)
            self._swatches.clear()
            self.series_table.setRowCount(len(self._traces))
            flags = Qt.ItemFlag.ItemIsEnabled | Qt.ItemFlag.ItemIsSelectable
            for row, (name, trace) in enumerate(self._traces.items()):
                shown = QTableWidgetItem()
                shown.setFlags(flags | Qt.ItemFlag.ItemIsUserCheckable)
                shown.setCheckState(
                    Qt.CheckState.Checked if trace.visible else Qt.CheckState.Unchecked
                )
                self.series_table.setItem(row, 0, shown)
                swatch = QPushButton()
                swatch.setFlat(True)
                swatch.setFixedSize(48, 16)
                swatch.setCursor(Qt.CursorShape.PointingHandCursor)
                swatch.setToolTip("点击改变颜色")
                swatch.clicked.connect(lambda _checked=False, n=name: self._pick_color(n))
                self._swatches[name] = swatch
                self.series_table.setCellWidget(row, 1, swatch)
                name_item = QTableWidgetItem(name)
                name_item.setFlags(flags)
                name_item.setToolTip(name)
                self.series_table.setItem(row, 2, name_item)
                for column in range(3, len(_COLUMNS)):
                    item = QTableWidgetItem("–")
                    item.setFlags(flags)
                    self.series_table.setItem(row, column, item)
                self._paint_swatch(name)
        finally:
            self._updating_table = False

    def _paint_swatch(self, name: str) -> None:
        swatch = self._swatches.get(name)
        trace = self._traces.get(name)
        if swatch is not None and trace is not None:
            swatch.setStyleSheet(
                f"background-color: {trace.color.name()}; border: 1px solid #6e7781;"
            )

    def _sync_stats(self, snapshot: PlotSnapshot) -> None:
        table = self.series_table
        by_name = {stats.name: stats for stats in snapshot.series}
        self._updating_table = True
        try:
            for row in range(table.rowCount()):
                name_item = table.item(row, 2)
                stats = by_name.get(name_item.text()) if name_item is not None else None
                values = (stats.last, stats.minimum, stats.maximum) if stats else _NO_VALUE
                for column, value in zip(range(3, len(_COLUMNS)), values, strict=True):
                    item = table.item(row, column)
                    if item is not None:
                        item.setText(_value_text(value))
        finally:
            self._updating_table = False
        parse = snapshot.parse
        self.stats_label.setText(
            f"行 {snapshot.rows:,}"
            f"（保留 {snapshot.retained:,}，环形丢弃 {snapshot.dropped_rows:,}）"
            f" · 文本行 {parse.lines:,} · 表头 {parse.header_lines:,}"
            f" · 帧 {parse.frames:,} · 未识别 {parse.unparsed:,}"
            f" · 跳过 {parse.skipped_bytes:,} 字节 · 丢弃块 {parse.dropped_chunks:,}"
            + (f" · 未绘制 {snapshot.undrawn_values:,} 个数值" if snapshot.undrawn_values else "")
        )
        self.clear_button.setEnabled(snapshot.rows > 0)

    def _on_table_item_changed(self, item: QTableWidgetItem) -> None:
        if self._updating_table or item.column() != 0:
            return
        name_item = self.series_table.item(item.row(), 2)
        if name_item is None:
            return
        name = name_item.text()
        trace = self._traces.get(name)
        if trace is None:
            return
        visible = item.checkState() == Qt.CheckState.Checked
        if visible == trace.visible:
            return
        self._traces[name] = Trace(name, trace.color, visible)
        if visible:
            self._hidden.discard(name)
        else:
            self._hidden.add(name)
        self._save_series_settings()
        self.chart.set_traces(self._trace_list())

    def _pick_color(self, name: str) -> None:
        trace = self._traces.get(name)
        if trace is None:
            return
        color = self._color_picker(trace.color)
        if color is None or not color.isValid():
            return
        self._traces[name] = Trace(name, QColor(color), trace.visible)
        self._series_colors[name] = QColor(color).name()
        self._save_series_settings()
        self._paint_swatch(name)
        self.chart.set_traces(self._trace_list())

    # ---- snapshot -> controls -------------------------------------------------------------

    def _current_source_id(self) -> str | None:
        if self._snapshot is not None and self._snapshot.source is not None:
            return self._snapshot.source.source_id
        return None

    def _sync_sessions(self, sources: Sequence[SourceInfo]) -> None:
        # Only alive sessions are listed (the service offers no others), so an
        # entry needs no state of its own: a session that closes leaves the list.
        # The list and the current source travel in different snapshots: the
        # demo lists three sessions first and attaches to one of them later, so
        # the selection follows the current source, not only a new list.
        current = self._current_source_id()
        key = [(info.source_id, info.display_name) for info in sources]
        if key == self._sessions_key and current == self._sessions_selected:
            return
        self._sessions_key = key
        self._sessions_selected = current
        self.session_combo.blockSignals(True)
        try:
            self.session_combo.clear()
            self.session_combo.addItem("选择已有串口会话…", None)
            selected = 0
            for info in sources:
                self.session_combo.addItem(info.display_name, info.source_id)
                if info.source_id == current:
                    selected = self.session_combo.count() - 1
            self.session_combo.setCurrentIndex(selected)
        finally:
            self.session_combo.blockSignals(False)

    def _sync_source(self, snapshot: PlotSnapshot) -> None:
        source = snapshot.source
        if source is None:
            self.source_label.setText("未选择数据源")
            self.source_label.setToolTip("")
            self.state_label.setText("从串口会话或文件取数：选一个已有会话，或打开串口 / 文件")
        else:
            self.source_label.setText(source.display_name)
            self.source_label.setToolTip(source.display_name)
            if snapshot.loading:
                self.state_label.setText("读取中…")
            else:
                states = ["由绘图工具打开"] if snapshot.owned else []
                if not source.is_open:
                    states.append("已断开（已收到的数据保留）")
                self.state_label.setText("，".join(states))
        self.detach_button.setEnabled(source is not None and not snapshot.loading)
        self.session_combo.setEnabled(not snapshot.loading and self.session_combo.count() > 1)
        self.open_serial_button.setEnabled(not snapshot.loading)
        self.open_file_button.setEnabled(not snapshot.loading)
        self.open_file_button.setText("读取中…" if snapshot.loading else "打开文件…")

    def _sync_parser_bar(self, parser: ParserSpec) -> None:
        """Follow the *applied* parser; what the user is typing stays untouched."""
        if parser != self._bar_base:
            self.fill_parser_bar(parser)

    def fill_parser_bar(self, spec: ParserSpec) -> None:
        """Show ``spec`` in the parser controls, taken as the applied parser."""
        self._bar_base = spec
        combos = (
            self.kind_combo,
            self.delimiter_combo,
            self.header_combo,
            self.byte_order_combo,
        )
        for combo in combos:
            combo.blockSignals(True)
        try:
            self.kind_combo.setCurrentIndex(max(0, self.kind_combo.findData(spec.kind)))
            index = 0
            if spec.delimiter is not None:
                index = self.delimiter_combo.findData(spec.delimiter)
                if index < 0:
                    index = self.delimiter_combo.findData(_CUSTOM)
            self.delimiter_combo.setCurrentIndex(max(0, index))
            if spec.delimiter is not None and self.delimiter_combo.itemData(index) == _CUSTOM:
                self.delimiter_combo.setEditText(spec.delimiter.replace("\t", "\\t"))
            if spec.header is True:
                self.header_combo.setCurrentIndex(1)
            elif spec.header is False:
                self.header_combo.setCurrentIndex(2)
            else:
                self.header_combo.setCurrentIndex(0)
            self.byte_order_combo.setCurrentIndex(
                max(0, self.byte_order_combo.findData(spec.byte_order))
            )
        finally:
            for combo in combos:
                combo.blockSignals(False)
        self.pattern_edit.setText(spec.pattern)
        self.frame_header_edit.setText(spec.frame_header_hex)
        self.frame_length_spin.setValue(spec.frame_length if spec.frame_length > 0 else 1)
        self.field_format_edit.setText(spec.field_format)
        self.field_names_edit.setText(" ".join(spec.field_names))
        self._update_parser_fields()

    def parser_spec(self) -> ParserSpec:
        """The spec the parser controls describe right now (not validated).

        Built on the spec the bar was filled from: the fields of the chosen
        kind come from its controls, the other kinds' fields stay as they were
        (``ParserSpec`` carries them along, so switching kinds loses nothing).
        """
        kind = self.kind_combo.currentData()
        if kind is ParseKind.BINARY:
            return self._bar_base.replacing(
                kind=kind,
                frame_header_hex=self.frame_header_edit.text(),
                frame_length=self.frame_length_spin.value(),
                byte_order=self.byte_order_combo.currentData(),
                field_format=self.field_format_edit.text(),
                field_names=split_field_names(self.field_names_edit.text()),
            )
        fields: dict[str, object] = {"kind": kind}
        if kind is ParseKind.DELIMITED:
            delimiter = self.delimiter_combo.currentData()
            if delimiter == _CUSTOM:
                delimiter = self.delimiter_combo.currentText().replace("\\t", "\t") or None
            fields.update(delimiter=delimiter, header=self.header_combo.currentData())
        if kind is ParseKind.REGEX:
            fields["pattern"] = self.pattern_edit.text()
        return self._bar_base.replacing(**fields)

    def _update_parser_fields(self) -> None:
        """Only the fields of the chosen kind are shown."""
        kind = self.kind_combo.currentData()
        for widget, shown in (
            (self.delimiter_combo, kind is ParseKind.DELIMITED),
            (self.header_combo, kind is ParseKind.DELIMITED),
            (self.pattern_edit, kind is ParseKind.REGEX),
            (self.frame_header_edit, kind is ParseKind.BINARY),
            (self.frame_length_spin, kind is ParseKind.BINARY),
            (self.field_format_edit, kind is ParseKind.BINARY),
            (self.byte_order_combo, kind is ParseKind.BINARY),
            (self.field_names_edit, kind is ParseKind.BINARY),
        ):
            widget.setVisible(shown)
            caption = self._parser_labels[widget]
            caption.setVisible(shown and bool(caption.text()))

    # ---- errors and notices ------------------------------------------------------------------

    def _show_notice(self, text: str) -> None:
        self.notice_label.setText(text)
        self.notice_label.show()
        self._notice_timer.start()

    def _show_error(self, text: str, *, from_snapshot: bool = False) -> None:
        self._error_from_snapshot = from_snapshot
        self.error_label.setText(text)
        self.error_label.show()

    def _hide_error(self) -> None:
        self._error_from_snapshot = False
        self.error_label.setText("")
        self.error_label.hide()

    # ---- scroll and follow ----------------------------------------------------------------------

    def _sync_scrollbar(self) -> None:
        store = self._store
        x0, x1 = self.chart.range_x()
        first, end = store.first_index, store.end_index
        span = max(1, int(math.ceil(x1 - x0)))
        self.scrollbar.blockSignals(True)
        try:
            self.scrollbar.setRange(first, max(first, end - 1))
            self.scrollbar.setPageStep(span)
            self.scrollbar.setSingleStep(max(1, span // 20))
            if self.chart.following:
                self.scrollbar.setValue(max(first, end - span))
            else:
                self.scrollbar.setValue(min(max(int(round(x0)), first), max(first, end - 1)))
        finally:
            self.scrollbar.blockSignals(False)
        self.scrollbar.setEnabled((not self.chart.following) and (end - first) > span)

    def _on_scrolled(self, value: int) -> None:
        self.chart.scroll_to(value)

    def _on_zoom_in_clicked(self) -> None:
        self.chart.zoom_x(0.8, 0.5)

    def _on_zoom_out_clicked(self) -> None:
        self.chart.zoom_x(1.25, 0.5)

    def _on_save_image_clicked(self) -> None:
        if not self.chart.has_data:
            return
        path = self._image_picker(self)
        if not path:
            return
        if not path.lower().endswith(".png"):
            path += ".png"
        if not self.chart.grab().save(path, "PNG"):
            self._show_error(f"保存图片失败：{path}")
            return
        self._show_notice(f"图片已保存：{path}")

    def _on_chart_follow_changed(self, following: bool) -> None:
        self.follow_check.blockSignals(True)
        self.follow_check.setChecked(following)
        self.follow_check.blockSignals(False)

    def _on_window_mode_changed(self, _index: int = 0) -> None:
        if self.window_combo.currentData() == "all":
            self.chart.show_all()
        else:
            self.chart.show_window(self.window_spin.value())
        self.window_spin.setEnabled(self.window_combo.currentData() != "all")
        self._persist(SETTING_WINDOW_MODE, self.window_combo.currentData())

    def _on_window_points_changed(self, points: int) -> None:
        if self.window_combo.currentData() != "all":
            self.chart.show_window(points)
        self._persist(SETTING_WINDOW_POINTS, points)

    # ---- user actions ----

    def _request(self, action: Callable[[], Any], what: str, *, renumbers: bool = False) -> bool:
        """Run one facade request; a failure reaches the error label, never a crash."""
        if renumbers:
            self._expect_reset = True  # the next snapshot restarts the rows at 0
        try:
            action()
        except (SourceError, SourceNotFoundError, ParserSpecError) as exc:
            self._request_failed(str(exc))
            return False
        except Exception as exc:  # noqa: BLE001 - a request the user made must report back
            self._request_failed(f"{what}失败：{exc}")
            return False
        self._hide_error()  # the next thing the user asked for worked
        return True

    def _request_failed(self, text: str) -> None:
        """A request that raised changed nothing: the rows stay as they are."""
        self._expect_reset = False
        self._show_error(text)

    def _on_session_chosen(self, index: int) -> None:
        source_id = self.session_combo.itemData(index)
        if source_id is None or source_id == self._current_source_id():
            return
        self._request(lambda: self._api.attach_serial(str(source_id)), "连接会话", renumbers=True)

    def _on_open_serial_clicked(self) -> None:
        request = self._serial_picker(self, self._api, self._settings)
        if request is None:
            return
        endpoint, baudrate, label = request
        self._request(
            lambda: self._api.open_serial(endpoint, baudrate=baudrate, label=label),
            "打开串口",
            renumbers=True,
        )

    def _on_open_file_clicked(self) -> None:
        path = self._file_picker(self)
        if path is None:
            return
        encoding = self.encoding_combo.currentText()
        loaded = self._request(
            lambda: self._api.load_file(path, encoding=encoding), "打开文件", renumbers=True
        )
        if loaded:
            self._persist(SETTING_LAST_ENCODING, encoding)

    def _on_detach_clicked(self) -> None:
        self._request(self._api.detach, "断开")

    def _on_clear_clicked(self) -> None:
        if not self._confirmer(
            "清空数据",
            "清空后已经画出的行无法恢复。数据源仍在读取时，之后的新行会继续显示。确定清空？",
        ):
            return
        self._request(self._api.clear, "清空", renumbers=True)

    def _on_apply_parser_clicked(self) -> None:
        try:
            spec = self.parser_spec()
        except ParserSpecError as exc:
            self._show_error(str(exc))
            return
        if self._request(lambda: self._api.set_parser(spec), "应用解析配置", renumbers=True):
            self._bar_base = spec
            self._persist(SETTING_PARSER, spec.to_dict())
