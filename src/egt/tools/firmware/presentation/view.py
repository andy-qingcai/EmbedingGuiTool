"""The dockable firmware pane: file buttons, source label, four tabs.

Everything data-related goes through the injected
:class:`~egt.tools.firmware.application.facade.FirmwareApi`; this widget never
opens or parses a file, and it holds no domain state of its own beyond the
snapshot it was handed.

The four tabs are the four questions an embedded developer asks of a build:

* 概览 - what kind of image is it, where does it start, how big is it, which
  symbols take the space;
* 内存 - program headers and sections (or the map's memory regions and
  sections) with address, size and permissions;
* 符号 - every named symbol, filterable and sortable, capped at
  :data:`SYMBOL_ROW_LIMIT` rows with an explicit truncation notice;
* 对比 - the current image against a baseline file: totals, section growth and
  the symbols that grew or disappeared.

Failures raised by ``api.*`` are shown verbatim in a red label. The pane never
writes settings and never reads a file when it is constructed.
"""

from __future__ import annotations

import logging
from collections.abc import Callable, Sequence

from PyQt6.QtCore import Qt, pyqtSlot
from PyQt6.QtGui import QColor, QPalette
from PyQt6.QtWidgets import (
    QAbstractItemView,
    QFileDialog,
    QFormLayout,
    QHBoxLayout,
    QHeaderView,
    QLabel,
    QLineEdit,
    QPushButton,
    QTableWidget,
    QTableWidgetItem,
    QTabWidget,
    QVBoxLayout,
    QWidget,
)

from egt.tools.firmware.application.dtos import (
    ElfReport,
    ElfSymbol,
    FirmwareDiff,
    FirmwareSnapshot,
    MapReport,
    MapSymbol,
    SectionDelta,
    SymbolDelta,
    TotalDelta,
)
from egt.tools.firmware.application.facade import FirmwareApi

_LOG = logging.getLogger(__name__)

ERROR_COLOR = "#cf222e"
NOTE_COLOR = "#9a6700"
EMPTY_COLOR = "#6e7781"
#: Growth is the release-check warning; shrinkage is the good news. Neither
#: colour is the only carrier: every status cell also says "↑ 增长" / "↓ 缩小".
GROW_COLOR = "#cf222e"
SHRINK_COLOR = "#1a7f37"

SYMBOL_ROW_LIMIT = 5000
TOP_SYMBOL_LIMIT = 20

ELF_FILE_FILTER = "ELF 文件 (*.elf *.axf *.out *.o);;所有文件 (*)"
MAP_FILE_FILTER = "MAP 文件 (*.map *.txt);;所有文件 (*)"

COMPARE_STATUS_TEXT = {
    "added": "＋ 新增",
    "removed": "－ 删除",
    "grown": "↑ 增长",
    "shrunk": "↓ 缩小",
    "same": "＝ 不变",
}

TOTAL_LABELS = {
    "alloc": "ALLOC 合计",
    "code": "代码（EXEC）",
    "data": "数据（可写）",
    "bss": "BSS（NOBITS）",
    "total": "段合计",
}

FilePicker = Callable[[QWidget], str | None]


def default_file_picker(parent: QWidget, title: str, file_filter: str) -> str | None:
    """The production file chooser (never used in tests)."""
    path, _chosen = QFileDialog.getOpenFileName(parent, title, "", file_filter)
    return path or None


def _styled(text: str, color: str) -> QLabel:
    label = QLabel(text)
    label.setWordWrap(False)
    palette = label.palette()
    palette.setColor(QPalette.ColorRole.WindowText, QColor(color))
    label.setPalette(palette)
    return label


def _value_label() -> QLabel:
    label = QLabel("—")
    label.setTextInteractionFlags(Qt.TextInteractionFlag.TextSelectableByMouse)
    return label


def format_hex(value: int) -> str:
    """A fixed-width address: 8 hex digits up to 32 bits, 16 above."""
    width = 8 if value <= 0xFFFFFFFF else 16
    return f"0x{value:0{width}X}"


def format_size(value: int | None) -> str:
    if value is None:
        return "—"
    return f"{value:,} B"


def format_delta(value: int | None) -> str:
    """A signed size change: ``+16 B``, ``-8 B``, ``0 B``; ``—`` when unknown."""
    if value is None:
        return "—"
    if value > 0:
        return f"+{value:,} B"
    if value < 0:
        return f"-{abs(value):,} B"
    return "0 B"


def format_flags(names: Sequence[str]) -> str:
    return "|".join(names) if names else "—"


def _describe_symbol_sections(report: ElfReport) -> str:
    items = report.symbol_sections[:5]
    if not items:
        return "—"
    return " · ".join(
        f"{item.name} {format_size(item.symbol_bytes)}（{item.symbol_count} 个）"
        for item in items
    )


def describe_machine(report: ElfReport) -> str:
    if report.machine_detail:
        return f"{report.machine}（{report.machine_detail}）"
    return report.machine


class _NumberItem(QTableWidgetItem):
    """A table cell that sorts by the number it shows, not by its text."""

    def __init__(self, text: str, number: int) -> None:
        super().__init__(text)
        self._number = number

    def __lt__(self, other: object) -> bool:
        if isinstance(other, _NumberItem):
            return self._number < other._number
        if isinstance(other, QTableWidgetItem):
            return self.text() < other.text()
        return NotImplemented


def _table(columns: Sequence[str]) -> QTableWidget:
    table = QTableWidget(0, len(columns))
    table.setHorizontalHeaderLabels(list(columns))
    table.setEditTriggers(QAbstractItemView.EditTrigger.NoEditTriggers)
    table.setSelectionBehavior(QAbstractItemView.SelectionBehavior.SelectRows)
    table.setAlternatingRowColors(True)
    table.verticalHeader().setVisible(False)
    header = table.horizontalHeader()
    header.setStretchLastSection(True)
    header.setSectionResizeMode(QHeaderView.ResizeMode.ResizeToContents)
    header.setSectionResizeMode(len(columns) - 1, QHeaderView.ResizeMode.Stretch)
    return table


def _item(text: str) -> QTableWidgetItem:
    item = QTableWidgetItem(text)
    item.setToolTip(text)
    return item


def _delta_colour(value: int | None) -> str | None:
    if value is None or value == 0:
        return None
    return GROW_COLOR if value > 0 else SHRINK_COLOR


def _delta_item(value: int | None) -> QTableWidgetItem:
    item = _NumberItem(format_delta(value), -1 - (2**62) if value is None else value)
    item.setToolTip(format_delta(value))
    colour = _delta_colour(value)
    if colour is not None:
        item.setForeground(QColor(colour))
    return item


def _status_item(status: str) -> QTableWidgetItem:
    item = _item(COMPARE_STATUS_TEXT.get(status, status))
    if status in ("added", "grown"):
        item.setForeground(QColor(GROW_COLOR))
    elif status in ("removed", "shrunk"):
        item.setForeground(QColor(SHRINK_COLOR))
    return item


class FirmwarePane(QWidget):
    """One pane for an ELF or MAP file, with overview, memory and symbol tabs."""

    def __init__(
        self,
        api: FirmwareApi,
        *,
        elf_picker: FilePicker | None = None,
        map_picker: FilePicker | None = None,
        baseline_picker: FilePicker | None = None,
        parent: QWidget | None = None,
    ) -> None:
        super().__init__(parent)
        self._api = api
        self._elf_picker: FilePicker = elf_picker or (
            lambda widget: default_file_picker(widget, "打开 ELF 文件", ELF_FILE_FILTER)
        )
        self._map_picker: FilePicker = map_picker or (
            lambda widget: default_file_picker(widget, "打开 MAP 文件", MAP_FILE_FILTER)
        )
        self._baseline_picker: FilePicker | None = baseline_picker
        self._snapshot = FirmwareSnapshot()
        self._symbols: tuple[ElfSymbol | MapSymbol, ...] = ()
        self._symbol_kind: str | None = None
        self._diff_symbols: tuple[SymbolDelta, ...] = ()
        self._build_ui()
        self._show_empty()

    # ---- construction -----------------------------------------------------------------

    def _build_ui(self) -> None:
        self.open_elf_button = QPushButton("打开 ELF…")
        self.open_elf_button.clicked.connect(self._on_open_elf)
        self.open_map_button = QPushButton("打开 MAP…")
        self.open_map_button.clicked.connect(self._on_open_map)
        self.compare_button = QPushButton("对比基线…")
        self.compare_button.clicked.connect(self._on_compare)
        self.clear_baseline_button = QPushButton("清除基线")
        self.clear_baseline_button.clicked.connect(self._on_clear_baseline)
        self.compare_button.setEnabled(False)
        self.clear_baseline_button.setEnabled(False)

        self.source_label = QLabel("未加载文件")
        self.source_label.setTextInteractionFlags(
            Qt.TextInteractionFlag.TextSelectableByMouse
        )
        self.status_label = QLabel("")
        self.error_label = _styled("", ERROR_COLOR)
        self.error_label.setTextInteractionFlags(
            Qt.TextInteractionFlag.TextSelectableByMouse
        )

        top_row = QHBoxLayout()
        top_row.addWidget(self.open_elf_button)
        top_row.addWidget(self.open_map_button)
        top_row.addWidget(self.compare_button)
        top_row.addWidget(self.clear_baseline_button)
        top_row.addSpacing(8)
        top_row.addWidget(self.source_label, 1)
        top_row.addWidget(self.status_label)

        self.tabs = QTabWidget()
        self.tabs.addTab(self._build_overview_page(), "概览")
        self.tabs.addTab(self._build_memory_page(), "内存")
        self.tabs.addTab(self._build_symbols_page(), "符号")
        self.tabs.addTab(self._build_compare_page(), "对比")

        layout = QVBoxLayout(self)
        layout.addLayout(top_row)
        layout.addWidget(self.error_label)
        layout.addWidget(self.tabs, 1)

    def _build_overview_page(self) -> QWidget:
        page = QWidget()
        layout = QVBoxLayout(page)
        self.overview_empty = _styled(
            "尚未加载文件。点击上方「打开 ELF…」或「打开 MAP…」选择一个编译产物。",
            EMPTY_COLOR,
        )
        self.overview_empty.setWordWrap(True)
        layout.addWidget(self.overview_empty)

        self.overview_content = QWidget()
        content = QVBoxLayout(self.overview_content)
        form = QFormLayout()
        self.kind_value = _value_label()
        self.machine_value = _value_label()
        self.type_value = _value_label()
        self.entry_value = _value_label()
        self.class_value = _value_label()
        self.flags_value = _value_label()
        self.osabi_value = _value_label()
        self.build_id_value = _value_label()
        self.build_id_value.setWordWrap(True)
        self.path_value = _value_label()
        self.path_value.setWordWrap(True)
        self.counts_value = _value_label()
        self.alloc_value = _value_label()
        self.symbol_sections_value = _value_label()
        self.symbol_sections_value.setWordWrap(True)
        for title, value in (
            ("来源", self.kind_value),
            ("机器", self.machine_value),
            ("文件类型", self.type_value),
            ("入口地址", self.entry_value),
            ("位宽 / 字节序", self.class_value),
            ("标志", self.flags_value),
            ("OS ABI", self.osabi_value),
            ("Build ID", self.build_id_value),
            ("文件路径", self.path_value),
            ("统计", self.counts_value),
            ("ALLOC 合计", self.alloc_value),
            ("符号占用 Top 节", self.symbol_sections_value),
        ):
            form.addRow(QLabel(title), value)
        content.addLayout(form)
        content.addWidget(QLabel("Top 符号（按大小）"))
        self.top_table = _table(["名称", "大小", "所在节"])
        self.top_table.setMaximumHeight(190)
        content.addWidget(self.top_table, 1)
        layout.addWidget(self.overview_content, 1)
        return page

    def _build_memory_page(self) -> QWidget:
        page = QWidget()
        layout = QVBoxLayout(page)
        self.memory_empty = _styled(
            "尚未加载文件，没有内存布局可显示。", EMPTY_COLOR
        )
        self.memory_empty.setWordWrap(True)
        layout.addWidget(self.memory_empty)

        self.memory_content = QWidget()
        content = QVBoxLayout(self.memory_content)
        content.addWidget(QLabel("节 / 内存区域"))
        self.memory_table = _table(["名称", "类型", "地址", "大小", "权限 / 属性"])
        content.addWidget(self.memory_table, 1)
        self.segment_label = QLabel("程序头")
        self.segment_table = _table(
            ["#", "类型", "偏移", "虚拟地址", "物理地址", "文件大小", "内存大小", "权限"]
        )
        content.addWidget(self.segment_label)
        content.addWidget(self.segment_table, 1)
        layout.addWidget(self.memory_content, 1)
        return page

    def _build_symbols_page(self) -> QWidget:
        page = QWidget()
        layout = QVBoxLayout(page)
        self.symbols_empty = _styled(
            "尚未加载文件，没有符号可显示。", EMPTY_COLOR
        )
        self.symbols_empty.setWordWrap(True)
        layout.addWidget(self.symbols_empty)

        self.symbols_content = QWidget()
        content = QVBoxLayout(self.symbols_content)
        filter_row = QHBoxLayout()
        filter_row.addWidget(QLabel("过滤"))
        self.filter_edit = QLineEdit()
        self.filter_edit.setPlaceholderText("按名称过滤…")
        self.filter_edit.textChanged.connect(self._on_filter_changed)
        self.symbol_count_label = QLabel("共 0 个符号")
        filter_row.addWidget(self.filter_edit, 1)
        filter_row.addWidget(self.symbol_count_label)
        content.addLayout(filter_row)
        self.symbol_note_label = _styled("", NOTE_COLOR)
        self.symbol_note_label.setWordWrap(True)
        content.addWidget(self.symbol_note_label)
        self.symbol_table = _table(["名称", "地址", "大小", "类型", "绑定", "所在节"])
        self.symbol_table.setSortingEnabled(True)
        content.addWidget(self.symbol_table, 1)
        layout.addWidget(self.symbols_content, 1)
        return page

    def _build_compare_page(self) -> QWidget:
        page = QWidget()
        layout = QVBoxLayout(page)
        self.compare_empty = _styled(
            "先加载当前固件，再选择基线。", EMPTY_COLOR
        )
        self.compare_empty.setWordWrap(True)
        layout.addWidget(self.compare_empty)

        self.compare_content = QWidget()
        content = QVBoxLayout(self.compare_content)
        sources = QFormLayout()
        self.diff_current_value = _value_label()
        self.diff_current_value.setWordWrap(True)
        self.diff_baseline_value = _value_label()
        self.diff_baseline_value.setWordWrap(True)
        sources.addRow(QLabel("当前固件"), self.diff_current_value)
        sources.addRow(QLabel("基线"), self.diff_baseline_value)
        content.addLayout(sources)

        self.diff_counts_label = QLabel("")
        self.diff_counts_label.setWordWrap(True)
        content.addWidget(self.diff_counts_label)

        content.addWidget(QLabel("总量对比"))
        self.diff_totals_table = _table(["总量", "基线", "当前", "变化"])
        self.diff_totals_table.setMaximumHeight(150)
        content.addWidget(self.diff_totals_table)

        content.addWidget(QLabel("Top 增长符号"))
        self.diff_top_table = _table(["名称", "增长"])
        self.diff_top_table.setMaximumHeight(150)
        content.addWidget(self.diff_top_table)

        content.addWidget(QLabel("段变化"))
        self.diff_section_table = _table(["名称", "基线", "当前", "变化", "状态"])
        self.diff_section_table.setMaximumHeight(220)
        content.addWidget(self.diff_section_table)

        filter_row = QHBoxLayout()
        filter_row.addWidget(QLabel("符号过滤"))
        self.diff_filter_edit = QLineEdit()
        self.diff_filter_edit.setPlaceholderText("按名称过滤…")
        self.diff_filter_edit.textChanged.connect(self._on_diff_filter_changed)
        self.diff_symbol_count_label = QLabel("共 0 个符号")
        filter_row.addWidget(self.diff_filter_edit, 1)
        filter_row.addWidget(self.diff_symbol_count_label)
        content.addLayout(filter_row)
        self.diff_symbol_note_label = _styled("", NOTE_COLOR)
        self.diff_symbol_note_label.setWordWrap(True)
        content.addWidget(self.diff_symbol_note_label)
        self.diff_symbol_table = _table(
            ["名称", "基线大小", "当前大小", "变化", "状态"]
        )
        self.diff_symbol_table.setSortingEnabled(True)
        content.addWidget(self.diff_symbol_table, 1)

        layout.addWidget(self.compare_content, 1)
        return page

    # ---- user actions -----------------------------------------------------------------

    def _on_open_elf(self) -> None:
        self._pick_and_load("elf", self._elf_picker)

    def _on_open_map(self) -> None:
        self._pick_and_load("map", self._map_picker)

    def _pick_and_load(self, kind: str, picker: FilePicker) -> None:
        # This runs inside a Qt slot: no exception may escape (no sys.excepthook
        # is installed, so an unhandled one aborts the process).
        try:
            path = picker(self)
            if not path:
                return
            self._request_load(kind, path)
        except Exception as exc:  # noqa: BLE001 - reported in the pane
            _LOG.exception("firmware: opening a %s file failed", kind)
            self._show_error(f"打开文件失败：{exc}" if str(exc) else "打开文件失败")

    def _request_load(self, kind: str, path: str) -> None:
        self._clear_error()
        self.status_label.setText("正在读取…")
        try:
            if kind == "elf":
                self._api.load_elf(path)
            else:
                self._api.load_map(path)
        except Exception as exc:  # noqa: BLE001 - reported in the pane
            _LOG.exception("firmware: the api refused %s", path)
            self.status_label.clear()
            self._show_error(str(exc) or "无法读取文件")

    def _on_filter_changed(self, _text: str) -> None:
        try:
            self._render_symbols()
        except Exception:  # noqa: BLE001 - a Qt slot
            _LOG.exception("firmware: filtering symbols failed")
            self._show_error("过滤符号失败（详见日志）")

    def _on_diff_filter_changed(self, _text: str) -> None:
        try:
            self._render_diff_symbols()
        except Exception:  # noqa: BLE001 - a Qt slot
            _LOG.exception("firmware: filtering compared symbols failed")
            self._show_error("过滤对比符号失败（详见日志）")

    def _on_compare(self) -> None:
        # Runs inside a Qt slot: no exception may escape the process.
        try:
            picker = self._baseline_picker
            if picker is None:
                # The production chooser follows the kind of the current file.
                file_filter = (
                    MAP_FILE_FILTER if self._snapshot.source_kind == "map" else ELF_FILE_FILTER
                )
                path = default_file_picker(self, "选择基线固件", file_filter)
            else:
                path = picker(self)
            if not path:
                return
            self._clear_error()
            self.status_label.setText("正在读取基线…")
            self._api.compare(path)
        except Exception as exc:  # noqa: BLE001 - reported in the pane
            _LOG.exception("firmware: choosing a baseline failed")
            self.status_label.clear()
            self._show_error(f"读取基线失败：{exc}" if str(exc) else "读取基线失败")

    def _on_clear_baseline(self) -> None:
        try:
            self._api.clear_baseline()
            self.status_label.clear()
            self._clear_error()
        except Exception as exc:  # noqa: BLE001 - reported in the pane
            _LOG.exception("firmware: clearing the baseline failed")
            self._show_error(str(exc) or "清除基线失败")

    # ---- state in ---------------------------------------------------------------------

    @pyqtSlot(object)
    def apply_snapshot(self, snapshot: object) -> None:
        """Take one published snapshot (may be called from the queued bridge)."""
        try:
            if not isinstance(snapshot, FirmwareSnapshot):
                _LOG.error("firmware: ignoring a snapshot of type %s", type(snapshot).__name__)
                return
            self._apply_snapshot(snapshot)
        except Exception:  # noqa: BLE001 - a Qt slot must not let exceptions out
            _LOG.exception("firmware: applying a snapshot failed")
            self._show_error("显示固件信息失败（详见日志）")

    def _apply_snapshot(self, snapshot: FirmwareSnapshot) -> None:
        self._snapshot = snapshot
        if snapshot.error:
            self._show_error(snapshot.error)
        else:
            self._clear_error()
        self._update_source(snapshot)
        self._update_actions(snapshot)
        if snapshot.elf is not None:
            self._apply_elf(snapshot.elf)
        elif snapshot.map is not None:
            self._apply_map(snapshot.map)
        else:
            self._show_empty()
        self._apply_diff(snapshot)

    def _update_actions(self, snapshot: FirmwareSnapshot) -> None:
        has_current = snapshot.elf is not None or snapshot.map is not None
        self.compare_button.setEnabled(has_current and not snapshot.loading)
        self.clear_baseline_button.setEnabled(
            snapshot.baseline_path is not None and not snapshot.loading
        )

    def _update_source(self, snapshot: FirmwareSnapshot) -> None:
        if snapshot.loading:
            if snapshot.pending_baseline:
                # The current file stays on screen; only the baseline is read.
                self.status_label.setText("正在读取基线…")
                return
            self.status_label.setText("正在读取…")
            if snapshot.pending_path:
                self.source_label.setText(f"正在读取：{snapshot.pending_path}")
                self.source_label.setToolTip(snapshot.pending_path)
            return
        self.status_label.clear()
        if snapshot.source_path:
            label = "ELF" if snapshot.source_kind == "elf" else "MAP"
            self.source_label.setText(f"{label}：{snapshot.source_path}")
            self.source_label.setToolTip(snapshot.source_path)
        else:
            self.source_label.setText("未加载文件")
            self.source_label.setToolTip("")

    # ---- overview ---------------------------------------------------------------------

    def _apply_elf(self, report: ElfReport) -> None:
        self.overview_empty.hide()
        self.overview_content.show()
        self.kind_value.setText("ELF")
        self.machine_value.setText(describe_machine(report))
        self.type_value.setText(report.file_type)
        self.entry_value.setText(format_hex(report.entry))
        endian = "小端" if report.endian == "little" else "大端"
        self.class_value.setText(f"{report.class_bits} 位 / {endian}")
        self.flags_value.setText(f"0x{report.flags:X}")
        self.osabi_value.setText(report.osabi)
        self.build_id_value.setText(report.build_id or "（无）")
        self.path_value.setText(report.path or "—")
        self.counts_value.setText(
            f"节 {len(report.sections)} · 段 {len(report.segments)} · "
            f"符号 {len(report.symbols)} · 函数 {report.function_count} · "
            f"对象 {report.object_count}"
        )
        self.alloc_value.setText(
            f"{format_size(report.alloc_bytes)}（{len(report.sections)} 个节中带 ALLOC 的部分）"
        )
        self.symbol_sections_value.setText(_describe_symbol_sections(report))
        self._fill_top(report.top_symbols)
        self._fill_memory_elf(report)
        self._symbols = report.symbols
        self._symbol_kind = "elf"
        self.symbols_empty.hide()
        self.symbols_content.show()
        self.filter_edit.blockSignals(True)
        self.filter_edit.clear()
        self.filter_edit.blockSignals(False)
        self._render_symbols()

    def _apply_map(self, report: MapReport) -> None:
        self.overview_empty.hide()
        self.overview_content.show()
        self.kind_value.setText("MAP（GNU ld）")
        self.machine_value.setText("—")
        self.type_value.setText("GNU ld map")
        self.entry_value.setText("—")
        self.class_value.setText("—")
        self.flags_value.setText("—")
        self.osabi_value.setText("—")
        self.build_id_value.setText("—")
        self.path_value.setText(report.path or "—")
        self.counts_value.setText(
            f"内存区域 {len(report.regions)} · 段 {len(report.sections)} · "
            f"符号 {len(report.symbols)}"
        )
        self.alloc_value.setText(f"段合计 {format_size(report.total_section_size)}")
        self.symbol_sections_value.setText("—")
        self._fill_top(report.top_symbols)
        self._fill_memory_map(report)
        self._symbols = report.symbols
        self._symbol_kind = "map"
        self.symbols_empty.hide()
        self.symbols_content.show()
        self.filter_edit.blockSignals(True)
        self.filter_edit.clear()
        self.filter_edit.blockSignals(False)
        self._render_symbols()

    def _fill_top(self, symbols: Sequence[ElfSymbol | MapSymbol]) -> None:
        rows = list(symbols)[:TOP_SYMBOL_LIMIT]
        self.top_table.setRowCount(0)
        self.top_table.setRowCount(len(rows))
        for row, symbol in enumerate(rows):
            size = symbol.size
            section = getattr(symbol, "section_name", None) or getattr(
                symbol, "section", None
            )
            self.top_table.setItem(row, 0, _item(symbol.name))
            self.top_table.setItem(
                row, 1, _NumberItem(format_size(size), -1 if size is None else size)
            )
            self.top_table.setItem(row, 2, _item(section or "—"))

    # ---- memory -----------------------------------------------------------------------

    def _fill_memory_elf(self, report: ElfReport) -> None:
        sections = [section for section in report.sections if section.index > 0]
        self.memory_table.setRowCount(0)
        self.memory_table.setRowCount(len(sections))
        for row, section in enumerate(sections):
            self.memory_table.setItem(
                row, 0, _item(section.name or f"<{section.index}>")
            )
            self.memory_table.setItem(row, 1, _item(section.type_name))
            self.memory_table.setItem(
                row, 2, _NumberItem(format_hex(section.addr), section.addr)
            )
            self.memory_table.setItem(
                row, 3, _NumberItem(format_size(section.size), section.size)
            )
            self.memory_table.setItem(row, 4, _item(format_flags(section.flags_names)))

        segments = list(report.segments)
        self.segment_label.setText(f"程序头（{len(segments)} 项）")
        self.segment_label.setVisible(bool(segments))
        self.segment_table.setVisible(bool(segments))
        self.segment_table.setRowCount(0)
        self.segment_table.setRowCount(len(segments))
        for row, segment in enumerate(segments):
            self.segment_table.setItem(row, 0, _NumberItem(str(segment.index), segment.index))
            self.segment_table.setItem(row, 1, _item(segment.type_name))
            self.segment_table.setItem(
                row, 2, _NumberItem(format_hex(segment.offset), segment.offset)
            )
            self.segment_table.setItem(
                row, 3, _NumberItem(format_hex(segment.vaddr), segment.vaddr)
            )
            self.segment_table.setItem(
                row, 4, _NumberItem(format_hex(segment.paddr), segment.paddr)
            )
            self.segment_table.setItem(
                row, 5, _NumberItem(format_size(segment.filesz), segment.filesz)
            )
            self.segment_table.setItem(
                row, 6, _NumberItem(format_size(segment.memsz), segment.memsz)
            )
            self.segment_table.setItem(row, 7, _item(format_flags(segment.flags_names)))

        self.memory_content.show()
        self.memory_empty.setVisible(not sections and not segments)

    def _fill_memory_map(self, report: MapReport) -> None:
        rows: list[tuple[str, str, int, int, str]] = []
        for region in report.regions:
            rows.append(
                (
                    region.name,
                    "内存区域",
                    region.origin,
                    region.length,
                    region.attributes or "—",
                )
            )
        for section in report.sections:
            rows.append((section.name, "段", section.address, section.size, "—"))
        self.memory_table.setRowCount(0)
        self.memory_table.setRowCount(len(rows))
        for row, (name, kind, address, size, attributes) in enumerate(rows):
            self.memory_table.setItem(row, 0, _item(name))
            self.memory_table.setItem(row, 1, _item(kind))
            self.memory_table.setItem(row, 2, _NumberItem(format_hex(address), address))
            self.memory_table.setItem(row, 3, _NumberItem(format_size(size), size))
            self.memory_table.setItem(row, 4, _item(attributes))
        self.segment_label.hide()
        self.segment_table.hide()
        self.segment_table.setRowCount(0)
        self.memory_content.show()
        self.memory_empty.setVisible(not rows)

    # ---- symbols ----------------------------------------------------------------------

    def _render_symbols(self) -> None:
        query = self.filter_edit.text().strip().lower()
        symbols = self._symbols
        filtered = (
            [symbol for symbol in symbols if query in symbol.name.lower()]
            if query
            else list(symbols)
        )
        rows = filtered[:SYMBOL_ROW_LIMIT]
        table = self.symbol_table
        table.setSortingEnabled(False)
        table.setRowCount(0)
        table.setRowCount(len(rows))
        for row, symbol in enumerate(rows):
            self._fill_symbol_row(row, symbol)
        table.setSortingEnabled(True)

        shown = len(rows)
        self.symbol_count_label.setText(
            f"显示 {shown} / {len(filtered)}（共 {len(symbols)} 个符号）"
            if query
            else f"共 {len(symbols)} 个符号"
        )
        if len(filtered) > SYMBOL_ROW_LIMIT:
            self.symbol_note_label.setText(
                f"结果超过 {SYMBOL_ROW_LIMIT} 行，只显示前 {SYMBOL_ROW_LIMIT} 行；"
                "请用名称过滤缩小范围。"
            )
        elif not symbols:
            self.symbol_note_label.setText("该文件没有可显示的符号。")
        elif query and not filtered:
            self.symbol_note_label.setText("没有名称匹配的符号。")
        else:
            self.symbol_note_label.setText("")

    def _fill_symbol_row(self, row: int, symbol: ElfSymbol | MapSymbol) -> None:
        is_elf = isinstance(symbol, ElfSymbol)
        address = symbol.value if is_elf else symbol.address
        size = symbol.size
        self.symbol_table.setItem(row, 0, _item(symbol.name))
        self.symbol_table.setItem(row, 1, _NumberItem(format_hex(address), address))
        self.symbol_table.setItem(
            row, 2, _NumberItem(format_size(size), -1 if size is None else size)
        )
        if is_elf:
            self.symbol_table.setItem(row, 3, _item(symbol.type_name))
            self.symbol_table.setItem(row, 4, _item(symbol.bind_name))
            self.symbol_table.setItem(row, 5, _item(symbol.section_name or "—"))
        else:
            self.symbol_table.setItem(row, 3, _item("—"))
            self.symbol_table.setItem(row, 4, _item("—"))
            self.symbol_table.setItem(row, 5, _item(symbol.section or "—"))

    # ---- comparison -------------------------------------------------------------------

    def _apply_diff(self, snapshot: FirmwareSnapshot) -> None:
        diff = snapshot.diff
        if diff is None:
            self._clear_diff()
            has_current = snapshot.elf is not None or snapshot.map is not None
            self.compare_empty.setText(
                "已加载当前固件；点击上方「对比基线…」选择要比较的基线文件。"
                if has_current
                else "先加载当前固件，再选择基线。"
            )
            self.compare_empty.show()
            self.compare_content.hide()
            return
        self.compare_empty.hide()
        self.compare_content.show()
        self._fill_diff(diff, snapshot)

    def _clear_diff(self) -> None:
        self._diff_symbols = ()
        for table in (
            self.diff_totals_table,
            self.diff_top_table,
            self.diff_section_table,
            self.diff_symbol_table,
        ):
            table.setRowCount(0)
        self.diff_counts_label.clear()
        self.diff_symbol_count_label.setText("共 0 个符号")
        self.diff_symbol_note_label.clear()
        self.diff_current_value.setText("—")
        self.diff_baseline_value.setText("—")

    def _fill_diff(self, diff: FirmwareDiff, snapshot: FirmwareSnapshot) -> None:
        current = snapshot.source_path or diff.summary.current_path or "—"
        baseline = snapshot.baseline_path or diff.summary.baseline_path or "—"
        self.diff_current_value.setText(current)
        self.diff_current_value.setToolTip(current)
        self.diff_baseline_value.setText(baseline)
        self.diff_baseline_value.setToolTip(baseline)

        counts = diff.summary.symbol_counts
        self.diff_counts_label.setText(
            f"符号：新增 {counts.added} · 删除 {counts.removed} · "
            f"增长 {counts.grown} · 缩小 {counts.shrunk} · 不变 {counts.same}"
        )
        self._fill_totals(diff.summary.totals)
        self._fill_top_growth(diff.summary.top_growth)
        self._fill_sections(diff.sections)

        self._diff_symbols = diff.symbols
        self.diff_filter_edit.blockSignals(True)
        self.diff_filter_edit.clear()
        self.diff_filter_edit.blockSignals(False)
        self._render_diff_symbols()

    def _fill_totals(self, totals: Sequence[TotalDelta]) -> None:
        table = self.diff_totals_table
        table.setRowCount(0)
        table.setRowCount(len(totals))
        for row, total in enumerate(totals):
            table.setItem(row, 0, _item(TOTAL_LABELS.get(total.name, total.name)))
            table.setItem(
                row, 1, _NumberItem(format_size(total.baseline), total.baseline)
            )
            table.setItem(
                row, 2, _NumberItem(format_size(total.current), total.current)
            )
            table.setItem(row, 3, _delta_item(total.delta))

    def _fill_top_growth(self, symbols: Sequence[SymbolDelta]) -> None:
        table = self.diff_top_table
        table.setRowCount(0)
        table.setRowCount(len(symbols))
        for row, symbol in enumerate(symbols):
            table.setItem(row, 0, _item(symbol.name))
            table.setItem(row, 1, _delta_item(symbol.delta))

    def _fill_sections(self, sections: Sequence[SectionDelta]) -> None:
        table = self.diff_section_table
        table.setRowCount(0)
        table.setRowCount(len(sections))
        for row, section in enumerate(sections):
            table.setItem(row, 0, _item(section.name))
            table.setItem(
                row, 1, _NumberItem(format_size(section.baseline_size), section.baseline_size)
            )
            table.setItem(
                row, 2, _NumberItem(format_size(section.current_size), section.current_size)
            )
            table.setItem(row, 3, _delta_item(section.delta))
            table.setItem(row, 4, _status_item(section.status))

    def _render_diff_symbols(self) -> None:
        query = self.diff_filter_edit.text().strip().lower()
        symbols = self._diff_symbols
        filtered = (
            [symbol for symbol in symbols if query in symbol.name.lower()]
            if query
            else list(symbols)
        )
        rows = filtered[:SYMBOL_ROW_LIMIT]
        table = self.diff_symbol_table
        table.setSortingEnabled(False)
        table.setRowCount(0)
        table.setRowCount(len(rows))
        for row, symbol in enumerate(rows):
            self._fill_diff_symbol_row(row, symbol)
        table.setSortingEnabled(True)

        shown = len(rows)
        self.diff_symbol_count_label.setText(
            f"显示 {shown} / {len(filtered)}（共 {len(symbols)} 个符号）"
            if query
            else f"共 {len(symbols)} 个符号"
        )
        if len(filtered) > SYMBOL_ROW_LIMIT:
            self.diff_symbol_note_label.setText(
                f"结果超过 {SYMBOL_ROW_LIMIT} 行，只显示前 {SYMBOL_ROW_LIMIT} 行；"
                "请用名称过滤缩小范围。"
            )
        elif not symbols:
            self.diff_symbol_note_label.setText("没有可比较的符号。")
        elif query and not filtered:
            self.diff_symbol_note_label.setText("没有名称匹配的符号。")
        else:
            self.diff_symbol_note_label.setText("")

    def _fill_diff_symbol_row(self, row: int, symbol: SymbolDelta) -> None:
        table = self.diff_symbol_table
        table.setItem(row, 0, _item(symbol.name))
        table.setItem(
            row,
            1,
            _NumberItem(
                format_size(symbol.baseline_size),
                -1 if symbol.baseline_size is None else symbol.baseline_size,
            ),
        )
        table.setItem(
            row,
            2,
            _NumberItem(
                format_size(symbol.current_size),
                -1 if symbol.current_size is None else symbol.current_size,
            ),
        )
        table.setItem(row, 3, _delta_item(symbol.delta))
        table.setItem(row, 4, _status_item(symbol.status))

    # ---- empty / error ----------------------------------------------------------------

    def _show_empty(self) -> None:
        self.overview_content.hide()
        self.overview_empty.show()
        self.memory_content.hide()
        self.memory_empty.show()
        self.symbols_content.hide()
        self.symbols_empty.show()
        self._symbols = ()
        self._symbol_kind = None
        for table in (
            self.top_table,
            self.memory_table,
            self.segment_table,
            self.symbol_table,
        ):
            table.setRowCount(0)
        self.symbol_count_label.setText("共 0 个符号")
        self.symbol_note_label.clear()
        self._clear_diff()
        self.compare_content.hide()
        self.compare_empty.show()

    def _show_error(self, message: str) -> None:
        self.error_label.setText(message)
        self.error_label.setToolTip(message)

    def _clear_error(self) -> None:
        self.error_label.clear()
        self.error_label.setToolTip("")
