"""Display stage, segment 4: the heatmap pane - data source, picture, playback, frame spec.

Everything that touches data goes through the injected :class:`HeatmapApi`
facade; this widget holds no decoding logic of its own and never touches
infrastructure. Opening a serial port leaves only from the user's own click
(「打开串口…」 -> dialog -> ``api.open_serial``).

Frames never cross the bridge: the worker only says which indices arrived, and
the pane fetches the one frame it shows with ``api.read_frame``. So the pane
keeps no copy of the data - after an overflow, or once when the tool is
activated, it re-reads the snapshot and lines its indices up with it.
Failures raised by ``api.*`` are shown verbatim in an inline red label.

Settings keys (prefix ``heatmap.``): ``heatmap.spec`` ``heatmap.colormap``
``heatmap.range`` ``heatmap.grid_lines`` ``heatmap.fps`` ``heatmap.last.*``.
They are written by the user's own actions only, never when the pane is built,
and a store that cannot be written is reported in the error label and the log
- the setting holds for this run and is lost with it.
"""

from __future__ import annotations

import logging
import math
from collections.abc import Callable, Sequence
from datetime import datetime
from typing import Any

from PyQt6.QtCore import Qt, QTimer
from PyQt6.QtGui import QColor, QPalette
from PyQt6.QtWidgets import (
    QCheckBox,
    QComboBox,
    QDialog,
    QDoubleSpinBox,
    QFileDialog,
    QFrame,
    QGridLayout,
    QHBoxLayout,
    QLabel,
    QLineEdit,
    QMessageBox,
    QPushButton,
    QScrollArea,
    QSlider,
    QSpinBox,
    QTabWidget,
    QVBoxLayout,
    QWidget,
)

from egt.platform.application.settings import SettingsError, SettingsService
from egt.tools.heatmap.application.dtos import FrameData, FrameNotice, HeatmapSnapshot, SourceInfo
from egt.tools.heatmap.application.dtos import SourceKind as Kind
from egt.tools.heatmap.application.facade import HeatmapApi
from egt.tools.heatmap.application.ports import SourceError
from egt.tools.heatmap.domain.errors import FrameSpecError, SourceNotFoundError
from egt.tools.heatmap.domain.frame_decoder import FrameLayout, frame_layout
from egt.tools.heatmap.domain.spec import (
    BYTE_ORDERS,
    CELL_FORMATS,
    MAX_CELL_OFFSET,
    MAX_CELLS,
    MAX_FRAME_BYTES,
    FrameSpec,
)
from egt.tools.heatmap.presentation.colormap import COLORMAPS, DEFAULT_COLORMAP, is_colormap
from egt.tools.heatmap.presentation.grid import HeatGridView
from egt.tools.heatmap.presentation.open_dialog import OpenSerialDialog
from egt.tools.heatmap.presentation.playback import DEFAULT_FPS, MAX_FPS, MIN_FPS, Playback
from egt.tools.heatmap.presentation.player import Player

SETTING_SPEC = "heatmap.spec"
SETTING_COLORMAP = "heatmap.colormap"
SETTING_RANGE = "heatmap.range"
SETTING_GRID_LINES = "heatmap.grid_lines"
SETTING_FPS = "heatmap.fps"

#: How long a notice stays up.
NOTICE_MS = 5000
_RANGE_LIMIT = 1e15
_FORMAT_LABELS = {
    "B": "uint8",
    "b": "int8",
    "H": "uint16",
    "h": "int16",
    "I": "uint32",
    "i": "int32",
    "f": "float32",
}

_LOG = logging.getLogger(__name__)

_ERROR_COLOR = "#cf222e"
_NOTICE_COLOR = "#9a6700"

#: File filter of the production file chooser: anything may hold binary frames.
FILE_FILTER = "数据文件 (*.bin *.dat *.log *.raw);;所有文件 (*)"

FilePicker = Callable[[QWidget], str | None]
#: ``(endpoint, baudrate, label)`` the serial picker returns, or ``None`` when cancelled.
SerialRequest = tuple[str, int, str | None]
SerialPicker = Callable[[QWidget, HeatmapApi, SettingsService], SerialRequest | None]
#: ``(title, message)`` -> whether the user confirmed a destructive display action.
Confirmer = Callable[[str, str], bool]


def default_file_picker(parent: QWidget) -> str | None:
    """The production file chooser (never used in tests)."""
    path, _chosen_filter = QFileDialog.getOpenFileName(parent, "打开数据文件", "", FILE_FILTER)
    return path or None


def default_confirmer(title: str, message: str) -> bool:
    """The production confirmation for clearing the history (never used in tests)."""
    answer = QMessageBox.question(
        None,
        title,
        message,
        QMessageBox.StandardButton.Yes | QMessageBox.StandardButton.No,
        QMessageBox.StandardButton.No,
    )
    return answer == QMessageBox.StandardButton.Yes


def default_serial_picker(
    parent: QWidget, api: HeatmapApi, settings: SettingsService
) -> SerialRequest | None:
    """The production port dialog (never used in tests)."""
    dialog = OpenSerialDialog(api, settings, parent)
    try:
        if dialog.exec() != QDialog.DialogCode.Accepted:
            return None
        return (dialog.endpoint, dialog.baudrate or 115200, dialog.label)
    finally:
        dialog.deleteLater()  # each visit must not leave a dialog (and its scan thread) behind


def _styled(text: str, color: str) -> QLabel:
    label = QLabel(text)
    # One line: a long failure must not push the strip (and the window) taller.
    # The full text stays in the label and in its tooltip.
    label.setWordWrap(False)
    palette = label.palette()
    palette.setColor(QPalette.ColorRole.WindowText, QColor(color))
    label.setPalette(palette)
    return label


def format_time_ns(timestamp_ns: int) -> str:
    """A frame's arrival time for the status page: local time to the millisecond."""
    return datetime.fromtimestamp(timestamp_ns / 1_000_000_000).strftime("%H:%M:%S.%f")[:-3]


def describe_layout(layout: FrameLayout) -> str:
    """How many bytes one frame takes and what they are."""
    size = CELL_FORMATS[layout.cell_format][1]
    return (
        f"每帧 {layout.frame_length} 字节 = 帧头 {layout.header_length}"
        f" + 跳过 {layout.cell_offset}"
        f" + 数值 {layout.cell_bytes}（{layout.rows} 行 × {layout.cols} 列 × {size} 字节）"
        f" + 帧尾 {layout.trailing_bytes}"
    )


def _is_number(value: object) -> bool:
    if not isinstance(value, (int, float)) or isinstance(value, bool):
        return False
    try:
        return math.isfinite(value)  # a 400-digit JSON int overflows the float conversion
    except OverflowError:
        return False


def _scrollable(page: QWidget) -> QScrollArea:
    """A side page that scrolls instead of growing the pane.

    The pane docks as a strip whose height is the user's. A page that asked
    for its whole content would push the window past small screens: with three
    plain pages the pane's minimum was 362 px, 120 of them for the frame
    format page alone (``test_the_pane_stays_a_strip_whatever_page_is_shown``).
    """
    area = QScrollArea()
    area.setWidgetResizable(True)
    area.setFrameShape(QFrame.Shape.NoFrame)
    area.setHorizontalScrollBarPolicy(Qt.ScrollBarPolicy.ScrollBarAlwaysOff)
    area.setWidget(page)
    return area


class HeatmapPane(QWidget):
    """The dockable pane of the heatmap tool (one data source, one picture, playback)."""

    def __init__(
        self,
        api: HeatmapApi,
        *,
        settings: SettingsService | None = None,
        file_picker: FilePicker | None = None,
        serial_picker: SerialPicker | None = None,
        confirmer: Confirmer | None = None,
        parent: QWidget | None = None,
    ) -> None:
        super().__init__(parent)
        self._api = api
        self._settings = settings if settings is not None else SettingsService()
        self._file_picker: FilePicker = file_picker or default_file_picker
        self._serial_picker: SerialPicker = serial_picker or default_serial_picker
        self._confirmer: Confirmer = confirmer or default_confirmer
        self._snapshot: HeatmapSnapshot | None = None
        self._shown_frame: FrameData | None = None
        self._bar_base = FrameSpec()
        #: Which frames the indices on show belong to: a new source or another
        #: spec makes the same index another frame.
        self._stream_key: tuple[str | None, FrameSpec] = (None, FrameSpec())
        self._auto_play = False  # a file the user asked for is played once it is read
        self._error_from_snapshot = False
        self._error_from_frame_read = False
        self._sessions_key: list[tuple[str, str]] = []
        self._sessions_selected: str | None = None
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

        self.detach_button = QPushButton("断开")
        self.detach_button.clicked.connect(self._on_detach_clicked)
        self.clear_button = QPushButton("清空数据…")
        self.clear_button.clicked.connect(self._on_clear_clicked)

        source_row = QHBoxLayout()
        source_row.addWidget(QLabel("数据源"))
        source_row.addWidget(self.session_combo)
        source_row.addWidget(self.open_serial_button)
        source_row.addWidget(self.open_file_button)
        source_row.addStretch(1)
        source_row.addWidget(self.detach_button)
        source_row.addWidget(self.clear_button)

        # -- the picture and its hover read-out ---------------------------------------
        self.grid = HeatGridView()
        self.grid.cell_hovered.connect(self._on_cell_hovered)
        self.grid.cell_left.connect(self._on_cell_left)
        self.hover_label = QLabel("")
        self.hover_label.setMinimumWidth(150)

        # -- playback --------------------------------------------------------------------
        self.player = Player(parent=self)
        self.player.frame_changed.connect(self._show_index)
        self.player.controls_changed.connect(self._refresh_controls)
        self.player.notice.connect(self.show_notice)

        self.first_button = self._transport_button("|◀", "最早保留的帧", self._on_first_clicked)
        self.back_button = self._transport_button("◀", "上一帧", self.player.step_back)
        self.play_button = QPushButton("播放")
        self.play_button.setCheckable(True)
        self.play_button.setMinimumWidth(44)
        self.play_button.setToolTip("按所选帧率逐帧播放")
        self.play_button.toggled.connect(self._on_play_toggled)
        self.forward_button = self._transport_button("▶", "下一帧", self.player.step_forward)
        self.last_button = self._transport_button("▶|", "最后一帧", self._on_last_clicked)

        self.slider = QSlider(Qt.Orientation.Horizontal)
        self.slider.setSingleStep(1)
        self.slider.setPageStep(10)
        self.slider.sliderMoved.connect(self._on_slider_moved)
        self.slider.sliderPressed.connect(self._on_slider_pressed)

        self.frame_label = QLabel("还没有帧")
        self.fps_spin = QSpinBox()
        self.fps_spin.setRange(MIN_FPS, MAX_FPS)
        self.fps_spin.setSuffix(" 帧/秒")
        self.fps_spin.setValue(DEFAULT_FPS)
        self.fps_spin.valueChanged.connect(self._on_fps_changed)
        self.follow_check = QCheckBox("跟随最新")
        self.follow_check.setChecked(True)
        self.follow_check.toggled.connect(self._on_follow_toggled)

        play_row = QHBoxLayout()
        for widget in (
            self.first_button,
            self.back_button,
            self.play_button,
            self.forward_button,
            self.last_button,
            self.slider,
        ):
            play_row.addWidget(widget)
        play_row.setStretchFactor(self.slider, 1)
        play_row.addWidget(self.frame_label)
        play_row.addWidget(self.fps_spin)
        play_row.addWidget(self.follow_check)

        # -- the side panel: three pages, one visible at a time -----------------------
        # The pane is laid out wide rather than tall (it docks as a strip across
        # the window): the picture on the left, everything that configures it on
        # the right. Stacked below the picture, the controls alone would ask for
        # half the window's height.
        display_page = QWidget()
        display_page.setObjectName("heatmap-display-page")
        display_grid = QGridLayout(display_page)
        display_grid.setContentsMargins(8, 8, 8, 8)
        display_grid.addWidget(QLabel("配色"), 0, 0)
        self.colormap_combo = QComboBox()
        for name, label in COLORMAPS.items():
            self.colormap_combo.addItem(label, name)
        self.colormap_combo.currentIndexChanged.connect(self._on_colormap_changed)
        display_grid.addWidget(self.colormap_combo, 0, 1, 1, 3)

        self.auto_range_check = QCheckBox("自动量程（按当前帧）")
        self.auto_range_check.setChecked(True)
        self.auto_range_check.toggled.connect(self._on_range_option_changed)
        display_grid.addWidget(self.auto_range_check, 1, 0, 1, 4)

        # One field per row (the range spin boxes are wide): the page fits the
        # side panel's width, so nothing is cut off at its right-hand edge.
        self.minimum_spin = self._range_spin()
        self.maximum_spin = self._range_spin()
        self.maximum_spin.setValue(255.0)
        for spin in (self.minimum_spin, self.maximum_spin):
            spin.valueChanged.connect(self._on_range_value_changed)
        display_grid.addWidget(QLabel("下限"), 2, 0)
        display_grid.addWidget(self.minimum_spin, 2, 1, 1, 3)
        display_grid.addWidget(QLabel("上限"), 3, 0)
        display_grid.addWidget(self.maximum_spin, 3, 1, 1, 3)

        self.grid_lines_check = QCheckBox("显示网格线")
        self.grid_lines_check.setChecked(True)
        self.grid_lines_check.toggled.connect(self._on_grid_lines_toggled)
        display_grid.addWidget(self.grid_lines_check, 4, 0, 1, 4)
        display_grid.setColumnStretch(1, 1)
        display_grid.setColumnStretch(3, 1)
        display_grid.setAlignment(Qt.AlignmentFlag.AlignTop)

        spec_page = QWidget()
        spec_page.setObjectName("heatmap-spec-page")
        spec_grid = QGridLayout(spec_page)
        spec_grid.setContentsMargins(8, 8, 8, 8)
        self.header_edit = QLineEdit()
        self.header_edit.setPlaceholderText("AA 55（可留空）")
        self.rows_spin = QSpinBox()
        self.cols_spin = QSpinBox()
        for spin in (self.rows_spin, self.cols_spin):
            spin.setRange(1, MAX_CELLS)
        self.format_combo = QComboBox()
        for code, (_struct_code, size) in CELL_FORMATS.items():
            self.format_combo.addItem(f"{_FORMAT_LABELS[code]}（{size} 字节）", code)
        self.byte_order_combo = QComboBox()
        for order in BYTE_ORDERS:
            self.byte_order_combo.addItem("小端 <" if order == "<" else "大端 >", order)
        self.offset_spin = QSpinBox()
        self.offset_spin.setRange(0, MAX_CELL_OFFSET)
        self.offset_spin.setSuffix(" 字节")
        self.length_spin = QSpinBox()
        self.length_spin.setRange(0, MAX_FRAME_BYTES)
        self.length_spin.setSuffix(" 字节")
        self.length_spin.setSpecialValueText("正好装下")
        self.layout_label = QLabel("")
        self.layout_label.setWordWrap(True)
        self.apply_button = QPushButton("应用")
        self.apply_button.setToolTip("按这个格式重新切分已收到的字节，帧序号从 0 开始")
        self.apply_button.clicked.connect(self._on_apply_clicked)

        # One field per row (the value-type combo and the byte counts are wide),
        # except rows and columns, which share one. First things first: in the
        # smallest strip the page scrolls away from the bottom.
        for row, caption, widget in (
            (0, "帧头", self.header_edit),
            (2, "数值类型", self.format_combo),
            (3, "字节序", self.byte_order_combo),
            (4, "帧头后跳过", self.offset_spin),
            (5, "整帧长度", self.length_spin),
        ):
            spec_grid.addWidget(QLabel(caption), row, 0)
            spec_grid.addWidget(widget, row, 1, 1, 3)
        spec_grid.addWidget(QLabel("行"), 1, 0)
        spec_grid.addWidget(self.rows_spin, 1, 1)
        spec_grid.addWidget(QLabel("列"), 1, 2)
        spec_grid.addWidget(self.cols_spin, 1, 3)
        # On the first row, not under the fields: in the smallest strip the page
        # scrolls, and the button must not be the thing to look for.
        spec_grid.addWidget(
            self.apply_button,
            0,
            2,
            1,
            2,
            Qt.AlignmentFlag.AlignRight | Qt.AlignmentFlag.AlignVCenter,
        )
        spec_grid.addWidget(self.layout_label, 6, 0, 1, 4)
        spec_grid.setColumnStretch(1, 1)
        spec_grid.setColumnStretch(3, 1)
        spec_grid.setAlignment(Qt.AlignmentFlag.AlignTop)

        self.status_page = QLabel("还没有数据。")
        self.status_page.setWordWrap(True)
        self.status_page.setAlignment(Qt.AlignmentFlag.AlignTop | Qt.AlignmentFlag.AlignLeft)
        self.status_page.setContentsMargins(8, 8, 8, 8)
        # A plain page around the label: a word-wrapped label alone is a poor
        # citizen of a scroll area (it has a height for width, not a minimum).
        status_page = QWidget()
        status_page.setObjectName("heatmap-status-page")
        status_layout = QVBoxLayout(status_page)
        status_layout.setContentsMargins(0, 0, 0, 0)
        status_layout.addWidget(self.status_page)
        status_layout.addStretch(1)

        self.display_scroll = _scrollable(display_page)
        self.spec_scroll = _scrollable(spec_page)
        self.status_scroll = _scrollable(status_page)
        self.side_tabs = QTabWidget()
        self.side_tabs.setMinimumWidth(310)
        self.side_tabs.addTab(self.display_scroll, "显示")
        self.side_tabs.addTab(self.spec_scroll, "帧格式")
        self.side_tabs.addTab(self.status_scroll, "状态")

        # -- status -----------------------------------------------------------------------
        self.source_label = QLabel("未选择数据源")
        self.state_label = QLabel()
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
        layout.addLayout(source_row)
        body = QHBoxLayout()
        body.addWidget(self.grid, 1)
        body.addWidget(self.side_tabs)
        layout.addLayout(body, 1)
        layout.addLayout(play_row)
        status_row = QHBoxLayout()
        status_row.addWidget(self.source_label)
        status_row.addWidget(self.state_label)
        status_row.addStretch(1)
        status_row.addWidget(self.hover_label)
        status_row.addWidget(self.stats_label)
        layout.addLayout(status_row)
        layout.addWidget(self.notice_label)
        layout.addWidget(self.error_label)

        # The frame-format page answers every edit with what a frame would take.
        self.header_edit.textChanged.connect(self._on_spec_edited)
        self.format_combo.currentIndexChanged.connect(self._on_spec_edited)
        for spin in (self.rows_spin, self.cols_spin, self.offset_spin, self.length_spin):
            spin.valueChanged.connect(self._on_spec_edited)
        self.fill_spec_bar(FrameSpec())
        self._refresh_controls()

    @staticmethod
    def _transport_button(text: str, tip: str, slot: Callable[[], None]) -> QPushButton:
        button = QPushButton(text)
        button.setMinimumWidth(36)
        button.setToolTip(tip)
        # The slot itself, never a lambda around it: a lambda is held strongly by
        # the connection (so by the button, so for the pane's whole life) and
        # would hold the pane in turn - a pane nobody references any more could
        # then never go. A bound method is held weakly by PyQt; ``clicked`` drops
        # its argument for a slot that takes none.
        button.clicked.connect(slot)
        return button

    @staticmethod
    def _range_spin() -> QDoubleSpinBox:
        spin = QDoubleSpinBox()
        spin.setDecimals(6)
        spin.setRange(-_RANGE_LIMIT, _RANGE_LIMIT)
        return spin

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
        colormap = self._settings.get(SETTING_COLORMAP, DEFAULT_COLORMAP)
        if is_colormap(colormap):
            self.grid.set_colormap(colormap)  # type: ignore[arg-type]
        else:
            colormap = DEFAULT_COLORMAP
        grid_lines = self._settings.get(SETTING_GRID_LINES, True)
        if not isinstance(grid_lines, bool):
            grid_lines = True
        self.grid.set_grid_lines(grid_lines)
        fps = self._settings.get(SETTING_FPS, DEFAULT_FPS)
        if not isinstance(fps, int) or isinstance(fps, bool) or not MIN_FPS <= fps <= MAX_FPS:
            fps = DEFAULT_FPS
        self.player.set_fps(fps)
        auto, low, high = True, 0.0, 255.0
        stored_range = self._settings.get(SETTING_RANGE, None)
        if isinstance(stored_range, dict):
            if isinstance(stored_range.get("auto"), bool):
                auto = stored_range["auto"]
            for name in ("minimum", "maximum"):
                value = stored_range.get(name)
                if _is_number(value):
                    clamped = min(max(float(value), -_RANGE_LIMIT), _RANGE_LIMIT)
                    if name == "minimum":
                        low = clamped
                    else:
                        high = clamped
        controls: tuple[QWidget, ...] = (
            self.colormap_combo,
            self.grid_lines_check,
            self.fps_spin,
            self.auto_range_check,
            self.minimum_spin,
            self.maximum_spin,
        )
        for control in controls:
            control.blockSignals(True)
        try:
            self.colormap_combo.setCurrentIndex(max(0, self.colormap_combo.findData(colormap)))
            self.grid_lines_check.setChecked(grid_lines)
            self.fps_spin.setValue(fps)
            self.auto_range_check.setChecked(auto)
            self.minimum_spin.setValue(low)
            self.maximum_spin.setValue(high)
        finally:
            for control in controls:
                control.blockSignals(False)
        self._apply_range()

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

    def stored_spec(self) -> FrameSpec | None:
        """The frame spec saved in the settings, when it is usable; else ``None``."""
        data = self._settings.get(SETTING_SPEC, None)
        if not isinstance(data, dict) or not data:
            return None
        try:
            return FrameSpec.from_dict(data).validated()
        except FrameSpecError:
            return None

    # ---- data in (called by the module's bridge dispatch, GUI thread) --------------------

    def apply_notice(self, notice: FrameNotice) -> None:
        """Frames arrived: line the playback bounds up with the history."""
        self.player.sync(notice.first_index, notice.latest, notice.total)

    def apply_snapshot(self, snapshot: HeatmapSnapshot) -> None:
        """Refresh every state-derived control (a structural change)."""
        self._snapshot = snapshot
        source = snapshot.source
        live = (
            source is not None
            and source.kind is Kind.SERIAL
            and source.is_open
            and not snapshot.loading
        )
        self.player.set_live(live)
        key = (source.source_id if source is not None else None, snapshot.spec)
        restacked = key != self._stream_key
        self._stream_key = key
        self._sync_sessions(snapshot.sources)
        self._sync_source(snapshot)
        self._sync_spec_bar(snapshot.spec)
        self._sync_stats(snapshot)
        if snapshot.error is not None:
            self._show_error(snapshot.error, from_snapshot=True)
        elif self._error_from_snapshot:
            self._hide_error()
        self.player.sync(snapshot.first_index, snapshot.total - 1, snapshot.total)
        if restacked and self.player.state.shown is not None:
            self._show_index(self.player.state.shown)  # the same index, another frame
        if self._auto_play and not snapshot.loading:
            self._auto_play = False
            if snapshot.error is None and source is not None and source.kind is Kind.FILE:
                self.player.play()  # a file is shown from its first frame

    def apply_stats(self, snapshot: HeatmapSnapshot) -> None:
        """Refresh the counters (a stats-only push: a full snapshot, newer than the one held)."""
        self._snapshot = snapshot
        self._sync_stats(snapshot)

    def show_overflow(self, dropped: int) -> None:
        """The bridge dropped display events: say so and line up with the worker."""
        try:
            self.rebuild()
        except Exception as exc:  # noqa: BLE001 - the state is stale: the user must know
            _LOG.error("显示跟不上数据，且按处理侧的状态对齐失败：%s", exc, exc_info=True)
            self._show_error(
                f"显示跟不上数据：丢弃了 {dropped} 个显示事件，按处理侧的状态对齐失败："
                f"{exc}（画面可能停在旧的一帧，重新打开数据源可恢复）"
            )
            return
        self.show_notice(f"显示跟不上数据：丢弃了 {dropped} 个显示事件，画面已按处理侧的状态对齐")

    def rebuild(self) -> None:
        """Re-read the state from the facade (first sync, after overflow)."""
        self.apply_snapshot(self._api.snapshot())

    # ---- introspection (tests and the module) ------------------------------------------

    @property
    def snapshot(self) -> HeatmapSnapshot | None:
        return self._snapshot

    @property
    def shown_frame(self) -> FrameData | None:
        """The frame on show, as last handed to the view; ``None`` when there is none."""
        return self._shown_frame

    @property
    def shown_index(self) -> int | None:
        return self.player.state.shown

    @property
    def is_playing(self) -> bool:
        return self.player.state.playing

    @property
    def error_text(self) -> str:
        """The error on show, or ``''``."""
        return self.error_label.text() if not self.error_label.isHidden() else ""

    @property
    def notice_text(self) -> str:
        return self.notice_label.text() if not self.notice_label.isHidden() else ""

    def spec_from_bar(self) -> FrameSpec:
        """The spec the frame-format controls describe right now (not validated)."""
        return FrameSpec(
            header_hex=self.header_edit.text(),
            rows=self.rows_spin.value(),
            cols=self.cols_spin.value(),
            cell_format=str(self.format_combo.currentData()),
            byte_order=str(self.byte_order_combo.currentData()),
            cell_offset=self.offset_spin.value(),
            frame_length=self.length_spin.value(),
        )

    # ---- the frame on show ----------------------------------------------------------------

    def _show_index(self, index: object) -> None:
        """Fetch the frame ``index`` and hand it to the view; ``None``: nothing to show."""
        if index is None:
            self._shown_frame = None
            self.grid.set_frame(None)
            self.hover_label.setText("")
            return
        try:
            frame = self._api.read_frame(index)
        except Exception as exc:  # noqa: BLE001 - a frame the user wants to see is missing
            _LOG.error("读取第 %s 帧失败：%s", index, exc, exc_info=True)
            self._error_from_frame_read = True
            self._show_error(f"读取第 {index} 帧失败：{exc}")
            return
        if frame is None:
            # Gone between the notice and now (evicted, or the stream restarted):
            # line up with what the history holds.
            self._line_up()
            return
        self._shown_frame = frame
        self.grid.set_frame(frame)
        self.hover_label.setText("")
        if self._error_from_frame_read and not self._error_from_snapshot:
            # The next frame came: *that* failure is over. A failure the
            # snapshot is still reporting is somebody else's and stays.
            self._hide_error()
        if frame.after_gap:
            self.show_notice("这一帧之前有数据空洞：中间的帧丢失了")

    def _line_up(self) -> None:
        """The frame on show is gone: take the worker's state and show what it holds."""
        try:
            self.rebuild()
        except Exception as exc:  # noqa: BLE001 - reported, the pane stays usable
            _LOG.error("按处理侧的状态对齐失败：%s", exc, exc_info=True)
            self._show_error(f"读取处理侧的状态失败：{exc}")

    def _refresh_controls(self) -> None:
        state: Playback = self.player.state
        has_frames = state.latest >= 0
        shown = state.shown if state.shown is not None else state.first
        self.slider.blockSignals(True)
        try:
            self.slider.setRange(state.first, max(state.first, state.latest))
            self.slider.setValue(shown)
        finally:
            self.slider.blockSignals(False)
        self.slider.setEnabled(has_frames)
        for button in (self.first_button, self.back_button, self.forward_button, self.last_button):
            button.setEnabled(has_frames)
        self.play_button.blockSignals(True)
        try:
            self.play_button.setChecked(state.playing)
            self.play_button.setText("暂停" if state.playing else "播放")
        finally:
            self.play_button.blockSignals(False)
        self.play_button.setEnabled(has_frames)
        self.follow_check.blockSignals(True)
        self.follow_check.setChecked(state.follow)
        self.follow_check.blockSignals(False)
        if not has_frames:
            self.frame_label.setText("还没有帧")
        else:
            retained = state.latest - state.first + 1
            self.frame_label.setText(f"第 {shown} 帧 / 共 {state.total:,} 帧（保留 {retained:,}）")
        # The frames the playback knows about, not the snapshot held: frames arrive
        # by their own events, and a snapshot may be a quarter of a second behind.
        self.clear_button.setEnabled(state.total > 0)

    # ---- snapshot -> controls -------------------------------------------------------------

    def _current_source_id(self) -> str | None:
        if self._snapshot is not None and self._snapshot.source is not None:
            return self._snapshot.source.source_id
        return None

    def _sync_sessions(self, sources: Sequence[SourceInfo]) -> None:
        # Only alive sessions are listed (the service offers no others), so an
        # entry needs no state of its own: a session that closes leaves the list.
        # The list and the current source travel in different snapshots, so the
        # selection follows the current source, not only a new list.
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

    def _sync_source(self, snapshot: HeatmapSnapshot) -> None:
        source = snapshot.source
        if source is None:
            self.source_label.setText("未选择数据源")
            self.source_label.setToolTip("")
            self.state_label.setText("从串口会话或文件取数：选一个已有会话，或打开串口 / 文件")
            self.grid.set_placeholder("选择一个数据源：串口会话或文件")
        else:
            self.source_label.setText(source.display_name)
            self.source_label.setToolTip(source.display_name)
            if snapshot.loading:
                self.state_label.setText("读取中…")
                self.grid.set_placeholder("读取文件中…")
            else:
                states = ["由热图工具打开"] if snapshot.owned else []
                if not source.is_open:
                    states.append("已断开（已收到的帧保留）")
                self.state_label.setText("，".join(states))
                if snapshot.total == 0:
                    self.grid.set_placeholder("还没有解出帧：核对「帧格式」，或等待数据")
                else:
                    self.grid.set_placeholder("还没有帧")
        self.detach_button.setEnabled(source is not None and not snapshot.loading)
        self.session_combo.setEnabled(not snapshot.loading and self.session_combo.count() > 1)
        self.open_serial_button.setEnabled(not snapshot.loading)
        self.open_file_button.setEnabled(not snapshot.loading)
        self.open_file_button.setText("读取中…" if snapshot.loading else "打开文件…")

    def _sync_spec_bar(self, spec: FrameSpec) -> None:
        """Follow the *applied* spec; what the user is typing stays untouched."""
        if spec != self._bar_base:
            self.fill_spec_bar(spec)

    def fill_spec_bar(self, spec: FrameSpec) -> None:
        """Show ``spec`` in the frame-format controls, taken as the applied spec."""
        self._bar_base = spec
        self.format_combo.blockSignals(True)
        try:
            index = max(0, self.format_combo.findData(spec.cell_format))
            self.format_combo.setCurrentIndex(index)
            self.byte_order_combo.setCurrentIndex(
                max(0, self.byte_order_combo.findData(spec.byte_order))
            )
        finally:
            self.format_combo.blockSignals(False)
        self.header_edit.setText(spec.header_hex)
        self.rows_spin.setValue(spec.rows)
        self.cols_spin.setValue(spec.cols)
        self.offset_spin.setValue(spec.cell_offset)
        self.length_spin.setValue(spec.frame_length)
        self._update_layout_hint()

    def _update_layout_hint(self) -> None:
        """Say what one frame takes - or why the format cannot be used."""
        try:
            self.layout_label.setText(describe_layout(frame_layout(self.spec_from_bar())))
        except FrameSpecError as exc:
            self.layout_label.setText(f"帧格式不可用：{exc}")

    def _sync_stats(self, snapshot: HeatmapSnapshot) -> None:
        self.stats_label.setText(
            f"帧 {snapshot.total:,}"
            f"（保留 {snapshot.retained:,}，淘汰 {snapshot.dropped_frames:,}）"
            f" · 跳过 {snapshot.skipped_bytes:,} 字节"
            f" · 空洞 {snapshot.gaps:,}"
            f" · 丢弃块 {snapshot.dropped_chunks:,}"
        )
        if snapshot.source is None and snapshot.total == 0:
            self.status_page.setText("还没有数据。")
            return
        lines = [
            f"共 {snapshot.total:,} 帧；保留 {snapshot.retained:,} 帧"
            f"（从第 {snapshot.first_index:,} 帧起），淘汰 {snapshot.dropped_frames:,} 帧。",
            f"跳过字节 {snapshot.skipped_bytes:,}：帧头之前的杂字节、误同步。",
            f"数据空洞 {snapshot.gaps:,}；丢弃块 {snapshot.dropped_chunks:,}（入口队列装不下，"
            "中间的帧丢失了）。",
        ]
        if snapshot.retained_dropped_bytes:
            lines.append(
                f"重建窗口只覆盖最近保留的原始字节：更早的 "
                f"{snapshot.retained_dropped_bytes:,} 字节已不在窗口内，改帧格式无法重切它们。"
            )
        try:
            lines.append(describe_layout(frame_layout(snapshot.spec)))
        except FrameSpecError:
            pass  # the format page says why
        if snapshot.latest_timestamp_ns is not None:
            lines.append(f"最新一帧到达：{format_time_ns(snapshot.latest_timestamp_ns)}")
        self.status_page.setText("\n".join(lines))

    # ---- errors and notices ------------------------------------------------------------------

    def _show_error(self, text: str, *, from_snapshot: bool = False) -> None:
        self._error_from_snapshot = from_snapshot
        self.error_label.setText(text)
        self.error_label.setToolTip(text)
        self.error_label.show()

    def _hide_error(self) -> None:
        self._error_from_snapshot = False
        self._error_from_frame_read = False
        self.error_label.setText("")
        self.error_label.hide()

    def show_notice(self, text: str) -> None:
        """Something worth knowing for a few seconds (amber, above the error)."""
        self.notice_label.setText(text)
        self.notice_label.setToolTip(text)
        self.notice_label.show()
        self._notice_timer.start()

    def _on_cell_hovered(self, row: int, column: int, value: float) -> None:
        text = "（缺失）" if value != value else f"{value:.6g}"
        self.hover_label.setText(f"行 {row}，列 {column}：{text}")

    def _on_cell_left(self) -> None:
        self.hover_label.setText("")

    # ---- user actions: sources ------------------------------------------------------------------

    def _request(self, action: Callable[[], Any], what: str) -> bool:
        """Run one facade request; a failure reaches the error label, never a crash."""
        try:
            action()
        except (SourceError, SourceNotFoundError, FrameSpecError) as exc:
            self._show_error(str(exc))
            return False
        except Exception as exc:  # noqa: BLE001 - a request the user made must report back
            self._show_error(f"{what}失败：{exc}")
            return False
        self._hide_error()  # the next thing the user asked for worked
        return True

    def _on_session_chosen(self, index: int) -> None:
        source_id = self.session_combo.itemData(index)
        if source_id is None or source_id == self._current_source_id():
            return
        self._auto_play = False
        if not self._request(lambda: self._api.attach_serial(str(source_id)), "连接会话"):
            self._restore_session_selection()

    def _restore_session_selection(self) -> None:
        """Point the combo at the source actually read (or the placeholder)."""
        current = self._current_source_id()
        index = self.session_combo.findData(current) if current is not None else 0
        self.session_combo.blockSignals(True)
        try:
            self.session_combo.setCurrentIndex(max(0, index))
        finally:
            self.session_combo.blockSignals(False)

    def _on_open_serial_clicked(self) -> None:
        try:
            request = self._serial_picker(self, self._api, self._settings)
        except Exception as exc:  # noqa: BLE001 - a dialog defect must not end the app
            _LOG.exception("打开串口对话框失败：%s", exc)
            self._show_error(f"打开串口对话框失败：{exc}")
            return
        if request is None:
            return
        endpoint, baudrate, label = request
        self._auto_play = False
        self._request(
            lambda: self._api.open_serial(endpoint, baudrate=baudrate, label=label),
            "打开串口",
        )

    def _on_open_file_clicked(self) -> None:
        path = self._file_picker(self)
        if path is None:
            return
        if self._request(lambda: self._api.load_file(path), "打开文件"):
            self._auto_play = True

    def _on_detach_clicked(self) -> None:
        self._request(self._api.detach, "断开")

    def _on_clear_clicked(self) -> None:
        if not self._confirmer(
            "清空帧历史",
            "清空后已经记录的帧无法恢复。数据源仍在读取时，之后的新帧会继续显示。确定清空？",
        ):
            return
        self._request(self._api.clear, "清空")

    # ---- user actions: display -------------------------------------------------------------------

    def _on_colormap_changed(self, _index: int) -> None:
        name = str(self.colormap_combo.currentData())
        self.grid.set_colormap(name)  # only known names are offered
        self._persist(SETTING_COLORMAP, name)

    def _apply_range(self) -> None:
        self.grid.set_range(
            minimum=self.minimum_spin.value(),
            maximum=self.maximum_spin.value(),
            auto=self.auto_range_check.isChecked(),
        )
        for spin in (self.minimum_spin, self.maximum_spin):
            spin.setEnabled(not self.auto_range_check.isChecked())
        if (
            not self.auto_range_check.isChecked()
            and self.minimum_spin.value() >= self.maximum_spin.value()
        ):
            self.show_notice("量程为空（下限不小于上限）：所有数值都显示为色带的最低色")

    def _on_range_option_changed(self) -> None:
        self._apply_range()
        self._persist(
            SETTING_RANGE,
            {
                "auto": self.auto_range_check.isChecked(),
                "minimum": self.minimum_spin.value(),
                "maximum": self.maximum_spin.value(),
            },
        )

    def _on_range_value_changed(self, _value: float) -> None:
        self._on_range_option_changed()

    def _on_grid_lines_toggled(self, shown: bool) -> None:
        self.grid.set_grid_lines(shown)
        self._persist(SETTING_GRID_LINES, shown)

    # ---- user actions: playback -------------------------------------------------------------

    def _on_play_toggled(self, playing: bool) -> None:
        self._auto_play = False
        self.player.set_playing(playing)

    def _on_follow_toggled(self, following: bool) -> None:
        self._auto_play = False
        if following:
            self.player.follow_latest()
        else:
            self.player.pause()

    def _on_fps_changed(self, fps: int) -> None:
        self.player.set_fps(fps)  # in range: the spin box sees to it
        self._persist(SETTING_FPS, fps)

    def _on_first_clicked(self) -> None:
        self._auto_play = False
        self.player.seek(self.player.state.first)

    def _on_last_clicked(self) -> None:
        self._auto_play = False
        self.player.seek(self.player.state.latest)

    def _on_slider_moved(self, value: int) -> None:
        self._auto_play = False
        self.player.seek(value)

    def _on_slider_pressed(self) -> None:
        self._on_slider_moved(self.slider.value())

    # ---- user actions: the frame format ------------------------------------------------------

    def _on_spec_edited(self, *_args: object) -> None:
        self._update_layout_hint()

    def _on_apply_clicked(self) -> None:
        try:
            spec = self.spec_from_bar().validated()
            frame_layout(spec)  # what the decoder would refuse is refused here, with its reason
        except FrameSpecError as exc:
            self._show_error(str(exc))
            return
        if self._request(lambda: self._api.set_spec(spec), "应用帧格式"):
            self._bar_base = spec
            self._persist(SETTING_SPEC, spec.to_dict())
