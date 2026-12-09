"""FirmwarePane tests: buttons, empty state, four tabs, filtering, sorting, errors."""

from __future__ import annotations

from dataclasses import replace

import pytest
from PyQt6.QtCore import Qt
from PyQt6.QtGui import QPalette

from egt.tools.firmware.application.dtos import FirmwareSnapshot
from egt.tools.firmware.domain.diff import GROWN, SymbolDelta
from egt.tools.firmware.domain.report import ElfSymbol
from egt.tools.firmware.presentation.view import (
    ERROR_COLOR,
    GROW_COLOR,
    SYMBOL_ROW_LIMIT,
    FirmwarePane,
    format_delta,
    format_hex,
    format_size,
)
from tests.gui.firmware.fake_api import (
    BUILD_ID,
    FakeFirmwareApi,
    elf_diff_snapshot,
    elf_report,
    elf_snapshot,
    map_snapshot,
)

pytestmark = pytest.mark.gui


def make_pane(
    qtbot,
    *,
    snapshot: FirmwareSnapshot | None = None,
    elf_pick: str | None = None,
    map_pick: str | None = None,
    baseline_pick: str | None = None,
    picker_error: Exception | None = None,
) -> tuple[FirmwarePane, FakeFirmwareApi]:
    def elf_picker(_parent):
        if picker_error is not None:
            raise picker_error
        return elf_pick

    def map_picker(_parent):
        if picker_error is not None:
            raise picker_error
        return map_pick

    def baseline_picker(_parent):
        if picker_error is not None:
            raise picker_error
        return baseline_pick

    api = FakeFirmwareApi(snapshot)
    pane = FirmwarePane(
        api,
        elf_picker=elf_picker,
        map_picker=map_picker,
        baseline_picker=baseline_picker,
    )
    qtbot.addWidget(pane)
    if snapshot is not None:
        pane.apply_snapshot(snapshot)
    return pane, api


class TestEmptyState:
    def test_an_unloaded_pane_says_so(self, qtbot) -> None:
        pane, _api = make_pane(qtbot)
        assert pane.source_label.text() == "未加载文件"
        assert pane.error_label.text() == ""
        assert not pane.overview_empty.isHidden()
        assert pane.overview_content.isHidden()
        assert not pane.memory_empty.isHidden()
        assert pane.memory_content.isHidden()
        assert not pane.symbols_empty.isHidden()
        assert pane.symbols_content.isHidden()
        assert pane.symbol_count_label.text() == "共 0 个符号"

    def test_the_buttons_are_labeled_for_the_two_formats(self, qtbot) -> None:
        pane, _api = make_pane(qtbot)
        assert pane.open_elf_button.text() == "打开 ELF…"
        assert pane.open_map_button.text() == "打开 MAP…"
        assert pane.compare_button.text() == "对比基线…"
        assert [pane.tabs.tabText(i) for i in range(pane.tabs.count())] == [
            "概览",
            "内存",
            "符号",
            "对比",
        ]


class TestOpening:
    def test_clicking_elf_asks_the_api_to_load_the_picked_path(self, qtbot) -> None:
        pane, api = make_pane(qtbot, elf_pick="/tmp/fw.elf")
        pane.open_elf_button.click()
        assert api.loaded == [("elf", "/tmp/fw.elf")]
        assert pane.status_label.text() == "正在读取…"

    def test_clicking_map_asks_the_api_to_load_the_picked_path(self, qtbot) -> None:
        pane, api = make_pane(qtbot, map_pick="/tmp/fw.map")
        pane.open_map_button.click()
        assert api.loaded == [("map", "/tmp/fw.map")]

    def test_a_cancelled_picker_loads_nothing(self, qtbot) -> None:
        pane, api = make_pane(qtbot, elf_pick=None, map_pick=None)
        pane.open_elf_button.click()
        pane.open_map_button.click()
        assert api.loaded == []

    def test_an_api_failure_is_shown_not_raised(self, qtbot) -> None:
        pane, api = make_pane(qtbot, elf_pick="/tmp/fw.elf")
        api.load_error = RuntimeError("设备忙")
        pane.open_elf_button.click()
        assert pane.error_label.text() == "设备忙"
        assert pane.status_label.text() == ""

    def test_a_broken_picker_is_shown_not_raised(self, qtbot) -> None:
        pane, _api = make_pane(qtbot, picker_error=RuntimeError("no dialog"))
        pane.open_elf_button.click()
        assert "打开文件失败" in pane.error_label.text()
        assert "no dialog" in pane.error_label.text()


class TestElfSnapshot:
    @pytest.fixture()
    def pane(self, qtbot):
        pane, _api = make_pane(qtbot, snapshot=elf_snapshot())
        return pane

    def test_source_and_overview(self, pane) -> None:
        assert pane.source_label.text() == "ELF：/tmp/fw.elf"
        assert pane.kind_value.text() == "ELF"
        assert "ARM" in pane.machine_value.text()
        assert "Cortex-M" in pane.machine_value.text()
        assert pane.type_value.text() == "EXEC"
        assert pane.entry_value.text() == "0x00001000"
        assert pane.class_value.text() == "32 位 / 小端"
        assert pane.flags_value.text() == "0x5000000"
        assert pane.build_id_value.text() == BUILD_ID.hex()
        assert pane.path_value.text() == "/tmp/fw.elf"
        assert "节 8" in pane.counts_value.text()
        assert "段 2" in pane.counts_value.text()
        assert "符号 5" in pane.counts_value.text()
        assert "函数 3" in pane.counts_value.text()
        assert "对象 2" in pane.counts_value.text()
        assert pane.alloc_value.text().startswith("136 B")
        assert ".bss" in pane.symbol_sections_value.text()
        assert ".text" in pane.symbol_sections_value.text()

    def test_the_top_symbols_table_is_filled_by_size(self, pane) -> None:
        assert pane.top_table.rowCount() == 4
        assert pane.top_table.item(0, 0).text() == "bss_buf"
        assert pane.top_table.item(0, 1).text() == "64 B"
        assert pane.top_table.item(0, 2).text() == ".bss"

    def test_the_memory_tab_shows_sections_and_program_headers(self, pane) -> None:
        assert not pane.memory_content.isHidden()
        assert pane.memory_empty.isHidden()
        assert pane.memory_table.rowCount() == 7  # eight sections minus the null one
        assert pane.memory_table.item(0, 0).text() == ".text"
        assert pane.memory_table.item(0, 1).text() == "PROGBITS"
        assert pane.memory_table.item(0, 4).text() == "ALLOC|EXEC"
        assert pane.segment_table.rowCount() == 2
        assert not pane.segment_table.isHidden()
        assert "2 项" in pane.segment_label.text()
        assert pane.segment_table.item(0, 1).text() == "LOAD"
        assert pane.segment_table.item(0, 7).text() == "READ|EXEC"

    def test_the_symbol_tab_lists_every_named_symbol(self, pane) -> None:
        assert not pane.symbols_content.isHidden()
        assert pane.symbols_empty.isHidden()
        assert pane.symbol_table.rowCount() == 5
        names = {
            pane.symbol_table.item(row, 0).text()
            for row in range(pane.symbol_table.rowCount())
        }
        assert names == {"main", "helper", "counter", "bss_buf", "external"}
        assert pane.symbol_count_label.text() == "共 5 个符号"
        assert pane.symbol_note_label.text() == ""

    def test_filtering_by_name(self, pane) -> None:
        pane.filter_edit.setText("MAI")
        assert pane.symbol_table.rowCount() == 1
        assert pane.symbol_table.item(0, 0).text() == "main"
        assert "显示 1 / 1" in pane.symbol_count_label.text()
        pane.filter_edit.clear()
        assert pane.symbol_table.rowCount() == 5

    def test_a_filter_with_no_match_says_so(self, pane) -> None:
        pane.filter_edit.setText("zzz")
        assert pane.symbol_table.rowCount() == 0
        assert "没有名称匹配" in pane.symbol_note_label.text()

    def test_the_symbol_table_sorts_numerically(self, pane) -> None:
        pane.symbol_table.sortItems(2, Qt.SortOrder.DescendingOrder)
        assert pane.symbol_table.item(0, 0).text() == "bss_buf"
        pane.symbol_table.sortItems(2, Qt.SortOrder.AscendingOrder)
        # external has size 0, the smallest symbol.
        assert pane.symbol_table.item(0, 0).text() == "external"


class TestMapSnapshot:
    @pytest.fixture()
    def pane(self, qtbot):
        pane, _api = make_pane(qtbot, snapshot=map_snapshot())
        return pane

    def test_overview(self, pane) -> None:
        assert pane.source_label.text() == "MAP：/tmp/fw.map"
        assert pane.kind_value.text() == "MAP（GNU ld）"
        assert pane.type_value.text() == "GNU ld map"
        assert pane.machine_value.text() == "—"
        assert pane.build_id_value.text() == "—"
        assert "内存区域 3" in pane.counts_value.text()
        assert "段 3" in pane.counts_value.text()
        assert "符号 9" in pane.counts_value.text()
        assert pane.alloc_value.text().startswith("段合计")

    def test_memory_tab_shows_regions_then_sections(self, pane) -> None:
        assert pane.memory_table.rowCount() == 6
        assert pane.memory_table.item(0, 0).text() == "*default*"
        assert pane.memory_table.item(0, 1).text() == "内存区域"
        assert pane.memory_table.item(1, 0).text() == "FLASH"
        assert pane.memory_table.item(3, 0).text() == ".text"
        assert pane.memory_table.item(3, 1).text() == "段"
        assert pane.segment_table.isHidden()

    def test_symbols_have_no_type_or_binding_in_a_map(self, pane) -> None:
        assert pane.symbol_table.rowCount() == 9
        row = next(
            row
            for row in range(pane.symbol_table.rowCount())
            if pane.symbol_table.item(row, 0).text() == "main"
        )
        assert pane.symbol_table.item(row, 3).text() == "—"
        assert pane.symbol_table.item(row, 4).text() == "—"
        assert pane.symbol_table.item(row, 5).text() == ".text"


class TestStates:
    def test_a_loading_snapshot_shows_what_is_being_read(self, qtbot) -> None:
        pane, _api = make_pane(qtbot)
        pane.apply_snapshot(
            FirmwareSnapshot(
                revision=1, loading=True, pending_path="/tmp/x.elf", pending_kind="elf"
            )
        )
        assert pane.source_label.text() == "正在读取：/tmp/x.elf"
        assert pane.status_label.text() == "正在读取…"

    def test_an_error_is_red_and_a_later_success_clears_it(self, qtbot) -> None:
        pane, _api = make_pane(qtbot)
        pane.apply_snapshot(FirmwareSnapshot(revision=1, error="文件不存在：/tmp/x.elf"))
        assert pane.error_label.text() == "文件不存在：/tmp/x.elf"
        assert not pane.overview_empty.isHidden()
        colour = pane.error_label.palette().color(QPalette.ColorRole.WindowText)
        assert colour.name().lower() == ERROR_COLOR.lower()

        pane.apply_snapshot(elf_snapshot())
        assert pane.error_label.text() == ""
        assert not pane.overview_content.isHidden()

    def test_a_foreign_object_is_ignored(self, qtbot) -> None:
        pane, _api = make_pane(qtbot)
        pane.apply_snapshot("not a snapshot")
        assert pane.error_label.text() == ""

    def test_a_report_without_symbols_says_so(self, qtbot) -> None:
        report = replace(
            elf_report(), symbols=(), top_symbols=(), function_count=0, object_count=0
        )
        snapshot = FirmwareSnapshot(
            revision=1, source_path="/tmp/fw.elf", source_kind="elf", elf=report
        )
        pane, _api = make_pane(qtbot, snapshot=snapshot)
        assert pane.symbol_table.rowCount() == 0
        assert "没有可显示的符号" in pane.symbol_note_label.text()

    def test_more_than_the_limit_is_truncated_and_marked(self, qtbot) -> None:
        template = ElfSymbol(
            name="sym",
            value=0x1000,
            size=1,
            type=2,
            type_name="FUNC",
            bind=1,
            bind_name="GLOBAL",
            visibility=0,
            visibility_name="DEFAULT",
            section_index=1,
            section_name=".text",
            table="symtab",
        )
        symbols = tuple(replace(template, name=f"sym{i}") for i in range(5001))
        report = replace(
            elf_report(),
            symbols=symbols,
            top_symbols=symbols[:20],
            function_count=len(symbols),
            object_count=0,
        )
        snapshot = FirmwareSnapshot(
            revision=1, source_path="/tmp/big.elf", source_kind="elf", elf=report
        )
        pane, _api = make_pane(qtbot, snapshot=snapshot)
        assert SYMBOL_ROW_LIMIT == 5000
        assert pane.symbol_table.rowCount() == SYMBOL_ROW_LIMIT
        assert "共 5001 个符号" in pane.symbol_count_label.text()
        assert "超过 5000" in pane.symbol_note_label.text()

    def test_the_filter_is_case_insensitive(self, qtbot) -> None:
        pane, _api = make_pane(qtbot, snapshot=elf_snapshot())
        pane.filter_edit.setText("CoUnTeR")
        assert pane.symbol_table.rowCount() == 1
        assert pane.symbol_table.item(0, 0).text() == "counter"


def row_of(table, name: str) -> int:
    for row in range(table.rowCount()):
        if table.item(row, 0).text() == name:
            return row
    raise AssertionError(f"no row named {name!r}")


class TestComparison:
    def test_the_baseline_button_is_disabled_without_a_current_report(self, qtbot) -> None:
        pane, _api = make_pane(qtbot)
        assert pane.compare_button.isEnabled() is False
        assert pane.clear_baseline_button.isEnabled() is False
        assert "先加载当前固件" in pane.compare_empty.text()
        assert not pane.compare_empty.isHidden()
        assert pane.compare_content.isHidden()

    def test_it_gets_enabled_once_a_report_is_loaded(self, qtbot) -> None:
        pane, _api = make_pane(qtbot, snapshot=elf_snapshot())
        assert pane.compare_button.isEnabled() is True
        assert pane.clear_baseline_button.isEnabled() is False
        assert "已加载当前固件" in pane.compare_empty.text()

    def test_it_is_disabled_while_a_baseline_is_loading(self, qtbot) -> None:
        pane, _api = make_pane(qtbot, snapshot=elf_snapshot())
        pane.apply_snapshot(
            replace(
                elf_diff_snapshot(),
                loading=True,
                pending_baseline=True,
                pending_path="/tmp/old.elf",
            )
        )
        assert pane.compare_button.isEnabled() is False
        assert pane.status_label.text() == "正在读取基线…"
        assert pane.source_label.text() == "ELF：/tmp/fw.elf"

    def test_clicking_compare_asks_the_api_for_the_picked_baseline(self, qtbot) -> None:
        pane, api = make_pane(
            qtbot, snapshot=elf_snapshot(), baseline_pick="/tmp/old.elf"
        )
        pane.compare_button.click()
        assert api.compared == ["/tmp/old.elf"]
        assert pane.status_label.text() == "正在读取基线…"

    def test_a_cancelled_picker_compares_nothing(self, qtbot) -> None:
        pane, api = make_pane(qtbot, snapshot=elf_snapshot(), baseline_pick=None)
        pane.compare_button.click()
        assert api.compared == []

    def test_an_api_refusal_is_shown_not_raised(self, qtbot) -> None:
        pane, api = make_pane(
            qtbot, snapshot=elf_snapshot(), baseline_pick="/tmp/old.elf"
        )
        api.compare_error = RuntimeError("基线服务忙")
        pane.compare_button.click()
        assert "读取基线失败" in pane.error_label.text()
        assert "基线服务忙" in pane.error_label.text()
        assert pane.status_label.text() == ""

    def test_a_broken_baseline_picker_is_shown_not_raised(self, qtbot) -> None:
        pane, _api = make_pane(
            qtbot, snapshot=elf_snapshot(), picker_error=RuntimeError("no dialog")
        )
        pane.compare_button.click()
        assert "读取基线失败" in pane.error_label.text()
        assert "no dialog" in pane.error_label.text()

    def test_clear_baseline_calls_the_api(self, qtbot) -> None:
        pane, api = make_pane(qtbot, snapshot=elf_diff_snapshot())
        assert pane.clear_baseline_button.isEnabled() is True
        pane.clear_baseline_button.click()
        assert api.clear_baseline_calls == 1


class TestDiffTab:
    @pytest.fixture()
    def pane(self, qtbot):
        pane, _api = make_pane(qtbot, snapshot=elf_diff_snapshot())
        return pane

    def test_sources_and_counts(self, pane) -> None:
        assert pane.compare_empty.isHidden()
        assert not pane.compare_content.isHidden()
        assert pane.diff_current_value.text() == "/tmp/fw.elf"
        assert pane.diff_baseline_value.text() == "/tmp/old.elf"
        counts = pane.diff_counts_label.text()
        assert "新增 1" in counts
        assert "删除 1" in counts
        assert "增长 1" in counts
        assert "缩小 1" in counts

    def test_totals_table(self, pane) -> None:
        assert pane.diff_totals_table.rowCount() == 4
        assert pane.diff_totals_table.item(0, 0).text() == "ALLOC 合计"
        assert pane.diff_totals_table.item(0, 3).text() == "+32 B"

    def test_top_growth_table(self, pane) -> None:
        assert [pane.diff_top_table.item(row, 0).text() for row in range(2)] == [
            "new_func",
            "main",
        ]
        assert pane.diff_top_table.item(0, 1).text() == "+16 B"

    def test_section_table_states(self, pane) -> None:
        table = pane.diff_section_table
        text_row = row_of(table, ".text")
        assert table.item(text_row, 1).text() == "16 B"
        assert table.item(text_row, 2).text() == "48 B"
        assert table.item(text_row, 3).text() == "+32 B"
        assert "增长" in table.item(text_row, 4).text()

    def test_symbol_table_states_and_arrows(self, pane) -> None:
        table = pane.diff_symbol_table
        assert table.rowCount() == 4
        grown = row_of(table, "main")
        assert table.item(grown, 1).text() == "24 B"
        assert table.item(grown, 2).text() == "32 B"
        assert table.item(grown, 3).text() == "+8 B"
        assert "↑" in table.item(grown, 4).text()
        colour = table.item(grown, 3).foreground().color().name().lower()
        assert colour == GROW_COLOR.lower()
        removed = row_of(table, "counter")
        assert "－" in table.item(removed, 4).text()
        assert table.item(removed, 3).text() == "-4 B"
        shrunk = row_of(table, "helper")
        assert "↓" in table.item(shrunk, 4).text()

    def test_the_delta_column_sorts_numerically(self, pane) -> None:
        pane.diff_symbol_table.sortItems(3, Qt.SortOrder.DescendingOrder)
        assert pane.diff_symbol_table.item(0, 0).text() == "new_func"
        pane.diff_symbol_table.sortItems(3, Qt.SortOrder.AscendingOrder)
        assert pane.diff_symbol_table.item(0, 0).text() in {"counter", "helper"}

    def test_filtering(self, pane) -> None:
        pane.diff_filter_edit.setText("NEW")
        assert pane.diff_symbol_table.rowCount() == 1
        assert pane.diff_symbol_table.item(0, 0).text() == "new_func"
        assert "显示 1 / 1" in pane.diff_symbol_count_label.text()
        pane.diff_filter_edit.setText("zzz")
        assert pane.diff_symbol_table.rowCount() == 0
        assert "没有名称匹配" in pane.diff_symbol_note_label.text()

    def test_more_than_the_limit_is_truncated_and_marked(self, qtbot) -> None:
        snapshot = elf_diff_snapshot()
        assert snapshot.diff is not None
        template = SymbolDelta("sym", 1, 2, 1, GROWN)
        big = tuple(replace(template, name=f"sym{i}") for i in range(SYMBOL_ROW_LIMIT + 1))
        snapshot = replace(snapshot, diff=replace(snapshot.diff, symbols=big))
        pane, _api = make_pane(qtbot, snapshot=snapshot)
        assert pane.diff_symbol_table.rowCount() == SYMBOL_ROW_LIMIT
        assert "超过 5000" in pane.diff_symbol_note_label.text()
        assert "共 5001 个符号" in pane.diff_symbol_count_label.text()

    def test_a_diff_without_symbols_says_so(self, qtbot) -> None:
        snapshot = elf_diff_snapshot()
        assert snapshot.diff is not None
        snapshot = replace(snapshot, diff=replace(snapshot.diff, symbols=()))
        pane, _api = make_pane(qtbot, snapshot=snapshot)
        assert pane.diff_symbol_table.rowCount() == 0
        assert "没有可比较的符号" in pane.diff_symbol_note_label.text()

    def test_loading_a_new_current_clears_the_tab(self, qtbot) -> None:
        pane, _api = make_pane(qtbot, snapshot=elf_diff_snapshot())
        pane.apply_snapshot(elf_snapshot())
        assert pane.compare_content.isHidden()
        assert "已加载当前固件" in pane.compare_empty.text()


class TestFormatters:
    def test_hex_width_follows_the_value(self) -> None:
        assert format_hex(0x1000) == "0x00001000"
        assert format_hex(0x1_0000_0000) == "0x0000000100000000"

    def test_size_has_a_dash_for_unknown(self) -> None:
        assert format_size(None) == "—"
        assert format_size(1024) == "1,024 B"

    def test_delta_is_signed_and_dash_when_unknown(self) -> None:
        assert format_delta(16) == "+16 B"
        assert format_delta(-8) == "-8 B"
        assert format_delta(0) == "0 B"
        assert format_delta(None) == "—"
