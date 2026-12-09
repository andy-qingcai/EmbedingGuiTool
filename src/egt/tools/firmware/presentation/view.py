"""The dockable firmware pane: file buttons, source label, three tabs.

Everything data-related goes through the injected
:class:`~egt.tools.firmware.application.facade.FirmwareApi`; this widget never
opens or parses a file, and it holds no domain state of its own beyond the
snapshot it was handed.

The three tabs are the three questions an embedded developer asks of a build:

* 概览 - what kind of image is it, where does it start, how big is it, which
  symbols take the space;
* 内存 - program headers and sections (or the map's memory regions and
  sections) with address, size and permissions;
* 符号 - every named symbol, filterable and sortable, capped at
  :data:`SYMBOL_ROW_LIMIT` rows with an explicit truncation notice.

Failures raised by ``api.*`` are shown verbatim in a red label. The pane never
writes settings; there are none yet.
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
    FirmwareSnapshot,
    MapReport,
    MapSymbol,
)
from egt.tools.firmware.application.facade import FirmwareApi

_LOG = logging.getLogger(__name__)

ERROR_COLOR = "#cf222e"
NOTE_COLOR = "#9a6700"
EMPTY_COLOR = "#6e7781"

SYMBOL_ROW_LIMIT = 5000
TOP_SYMBOL_LIMIT = 20

ELF_FILE_FILTER = "ELF 文件 (*.elf *.axf *.out *.o);;所有文件 (*)"
MAP_FILE_FILTER = "MAP 文件 (*.map *.txt);;所有文件 (*)"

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


class FirmwarePane(QWidget):
    """One pane for an ELF or MAP file, with overview, memory and symbol tabs."""

    def __init__(
        self,
        api: FirmwareApi,
        *,
        elf_picker: FilePicker | None = None,
        map_picker: FilePicker | None = None,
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
        self._snapshot = FirmwareSnapshot()
        self._symbols: tuple[ElfSymbol | MapSymbol, ...] = ()
        self._symbol_kind: str | None = None
        self._build_ui()
        self._show_empty()

    # ---- construction -----------------------------------------------------------------

    def _build_ui(self) -> None:
        self.open_elf_button = QPushButton("打开 ELF…")
        self.open_elf_button.clicked.connect(self._on_open_elf)
        self.open_map_button = QPushButton("打开 MAP…")
        self.open_map_button.clicked.connect(self._on_open_map)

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
        top_row.addSpacing(8)
        top_row.addWidget(self.source_label, 1)
        top_row.addWidget(self.status_label)

        self.tabs = QTabWidget()
        self.tabs.addTab(self._build_overview_page(), "概览")
        self.tabs.addTab(self._build_memory_page(), "内存")
        self.tabs.addTab(self._build_symbols_page(), "符号")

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
        if snapshot.elf is not None:
            self._apply_elf(snapshot.elf)
        elif snapshot.map is not None:
            self._apply_map(snapshot.map)
        else:
            self._show_empty()

    def _update_source(self, snapshot: FirmwareSnapshot) -> None:
        if snapshot.loading:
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

    def _show_error(self, message: str) -> None:
        self.error_label.setText(message)
        self.error_label.setToolTip(message)

    def _clear_error(self) -> None:
        self.error_label.clear()
        self.error_label.setToolTip("")
