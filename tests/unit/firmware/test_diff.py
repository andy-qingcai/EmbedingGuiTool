"""FirmwareDiff tests: sections, symbols, totals, duplicates, empty and mixed input."""

from __future__ import annotations

from dataclasses import replace

import pytest

from egt.tools.firmware.domain.diff import (
    ADDED,
    GROWN,
    REMOVED,
    SAME,
    SHRUNK,
    FirmwareDiff,
    SectionDelta,
    SymbolDelta,
    compare_elf,
    compare_map,
    compare_reports,
)
from egt.tools.firmware.domain.elf import parse_elf
from egt.tools.firmware.domain.errors import DiffError
from egt.tools.firmware.domain.map import parse_map
from tests.unit.firmware.elf_fixture import build_elf

_SYMBOLS = [
    # (name, value, size, bind, type, section index)
    ("", 0, 0, 0, 0, 0),
    ("main", 0x1000, 0x18, 1, 2, 1),
    ("helper", 0x1018, 0x08, 0, 2, 1),
    ("counter", 0x2000, 0x04, 1, 1, 2),
    ("bss_buf", 0x2010, 0x40, 1, 1, 3),
    ("external", 0, 0, 1, 2, 0),
]

_CHANGED_SYMBOLS = [
    ("", 0, 0, 0, 0, 0),
    ("main", 0x1000, 0x20, 1, 2, 1),  # grown +8
    ("helper", 0x1018, 0x04, 0, 2, 1),  # shrunk -4
    ("bss_buf", 0x2010, 0x40, 1, 1, 3),  # same
    ("new_func", 0x1020, 0x10, 1, 2, 1),  # added +16
    ("external", 0, 0, 1, 2, 0),  # UNDEF: never compared
]

_BASELINE_MAP = """\
Memory Configuration

Name             Origin             Length             Attributes
*default*        0x0000000000000000 0xffffffffffffffff
FLASH            0x08000000         0x00080000         xr
RAM              0x20000000         0x00020000         rw

Linker script and memory map

.text           0x08000000      0x100
                0x08000000                _stext = .
                0x08000010       0x10     growing
                0x08000020       0x10     shrinking
                0x08000030       0x10     old_sized
                0x08000040                old_alias = .

.data           0x20000000      0x100
                0x20000000                _sdata = .
                0x20000000       0x10     data_sym

.rodata         0x08001000      0x40
"""

_CURRENT_MAP = """\
Memory Configuration

Name             Origin             Length             Attributes
*default*        0x0000000000000000 0xffffffffffffffff
FLASH            0x08000000         0x00080000         xr
RAM              0x20000000         0x00020000         rw

Linker script and memory map

.text           0x08000000      0x180
                0x08000000                _stext = .
                0x08000010       0x20     growing
                0x08000020       0x08     shrinking
                0x08000030       0x04     new_sized
                0x08000040                new_alias = .

.data           0x20000000      0x80
                0x20000000                _sdata = .
                0x20000000       0x10     data_sym

.bss            0x20000100      0x200
                0x20000100       0x08     bss_sized
"""


def elf_pair(
    baseline_symbols: list[tuple[str, int, int, int, int, int]] | None = None,
    current_symbols: list[tuple[str, int, int, int, int, int]] | None = None,
    *,
    baseline_text: int = 0x20,
    current_text: int = 0x20,
    baseline_data: int = 0x10,
    current_data: int = 0x10,
    baseline_bss: int = 0x40,
    current_bss: int = 0x40,
) -> tuple[object, object]:
    baseline = parse_elf(
        build_elf(
            symbols=baseline_symbols,
            text_size=baseline_text,
            data_size=baseline_data,
            bss_size=baseline_bss,
        ),
        path="old.elf",
    )
    current = parse_elf(
        build_elf(
            symbols=current_symbols,
            text_size=current_text,
            data_size=current_data,
            bss_size=current_bss,
        ),
        path="new.elf",
    )
    return baseline, current


def by_name(deltas, name):  # noqa: ANN001, ANN202 - tiny test helper
    return next(item for item in deltas if item.name == name)


class TestElfSymbols:
    def test_grown_shrunk_added_removed_and_same(self) -> None:
        baseline, current = elf_pair(_SYMBOLS, _CHANGED_SYMBOLS)
        diff = compare_elf(baseline, current)

        assert diff.kind == "elf"
        assert by_name(diff.symbols, "main").status == GROWN
        assert by_name(diff.symbols, "main").delta == 8
        assert by_name(diff.symbols, "helper").status == SHRUNK
        assert by_name(diff.symbols, "helper").delta == -4
        assert by_name(diff.symbols, "counter").status == REMOVED
        assert by_name(diff.symbols, "counter").delta == -4
        assert by_name(diff.symbols, "counter").current_size == 0
        assert by_name(diff.symbols, "new_func").status == ADDED
        assert by_name(diff.symbols, "new_func").baseline_size == 0
        assert by_name(diff.symbols, "new_func").delta == 16
        assert by_name(diff.symbols, "bss_buf").status == SAME
        assert by_name(diff.symbols, "bss_buf").delta == 0

        counts = diff.summary.symbol_counts
        assert (counts.added, counts.removed, counts.grown, counts.shrunk) == (1, 1, 1, 1)
        assert counts.same == 1
        assert counts.total == 5

    def test_undefined_imports_are_not_compared(self) -> None:
        baseline, current = elf_pair(_SYMBOLS, _SYMBOLS)
        diff = compare_elf(baseline, current)
        assert "external" not in {symbol.name for symbol in diff.symbols}

    def test_duplicate_names_take_the_largest_size_never_the_sum(self) -> None:
        baseline_symbols = [
            ("", 0, 0, 0, 0, 0),
            ("main", 0x1000, 0x10, 1, 2, 1),
            ("main", 0x1000, 0x18, 1, 2, 1),  # .symtab/.dynsym style duplicate
        ]
        current_symbols = [
            ("", 0, 0, 0, 0, 0),
            ("main", 0x1000, 0x18, 1, 2, 1),
            ("main", 0x1000, 0x20, 1, 2, 1),
        ]
        baseline, current = elf_pair(baseline_symbols, current_symbols)
        delta = by_name(compare_elf(baseline, current).symbols, "main")
        assert delta.baseline_size == 0x18
        assert delta.current_size == 0x20
        assert delta.delta == 8

    def test_top_growth_lists_new_symbols_and_sorts_by_delta(self) -> None:
        baseline, current = elf_pair(_SYMBOLS, _CHANGED_SYMBOLS)
        top = compare_elf(baseline, current).summary.top_growth
        assert [item.name for item in top] == ["new_func", "main"]
        assert all(item.delta is not None and item.delta > 0 for item in top)

    def test_symbols_are_ordered_by_absolute_change_then_name(self) -> None:
        baseline, current = elf_pair(_SYMBOLS, _CHANGED_SYMBOLS)
        assert [item.name for item in compare_elf(baseline, current).symbols] == [
            "new_func",
            "main",
            "counter",
            "helper",
            "bss_buf",
        ]


class TestElfSections:
    def test_grown_shrunk_added_removed(self) -> None:
        baseline, current = elf_pair(
            _SYMBOLS,
            _SYMBOLS,
            baseline_text=0x20,
            current_text=0x40,
            baseline_data=0x10,
            current_data=0,
            baseline_bss=0x40,
            current_bss=0x20,
        )
        diff = compare_elf(baseline, current)
        assert by_name(diff.sections, ".text").status == GROWN
        assert by_name(diff.sections, ".text").delta == 0x20
        assert by_name(diff.sections, ".data").status == REMOVED
        assert by_name(diff.sections, ".bss").status == SHRUNK
        assert by_name(diff.sections, ".bss").delta == -0x20
        assert [item.name for item in diff.sections[:3]] == [".bss", ".text", ".data"]

    def test_a_section_only_in_the_current_report_is_added(self) -> None:
        baseline = parse_map(_BASELINE_MAP, path="old.map")
        current = parse_map(_CURRENT_MAP, path="new.map")
        diff = compare_map(baseline, current)
        added = by_name(diff.sections, ".bss")
        assert added.status == ADDED
        assert added.baseline_size == 0
        assert added.current_size == 0x200

    def test_zero_sized_sections_are_not_listed(self) -> None:
        baseline, current = elf_pair(
            _SYMBOLS, _SYMBOLS, baseline_data=0x10, current_data=0
        )
        diff = compare_elf(baseline, current)
        assert by_name(diff.sections, ".data").status == REMOVED
        # A rebuilt fixture with zero data on both sides has no .data row at all.
        same_zero = compare_elf(
            *elf_pair(_SYMBOLS, _SYMBOLS, baseline_data=0, current_data=0)
        )
        assert ".data" not in {item.name for item in same_zero.sections}


class TestElfTotals:
    def test_the_four_elf_totals_and_their_delta(self) -> None:
        baseline, current = elf_pair(
            _SYMBOLS,
            _SYMBOLS,
            baseline_text=0x20,
            current_text=0x40,
            baseline_bss=0x40,
            current_bss=0x40,
        )
        totals = {item.name: item for item in compare_elf(baseline, current).summary.totals}
        assert totals["alloc"].baseline == 0x20 + 0x10 + 0x40 + 24
        assert totals["alloc"].delta == 0x20
        assert totals["code"].baseline == 0x20
        assert totals["code"].delta == 0x20
        assert totals["data"].baseline == 0x10
        assert totals["data"].delta == 0
        assert totals["bss"].baseline == 0x40
        assert totals["bss"].delta == 0

    def test_empty_reports_are_a_valid_diff(self) -> None:
        empty = replace(
            parse_elf(build_elf(), path="empty.elf"),
            sections=(),
            segments=(),
            symbols=(),
            section_sizes=(),
            symbol_sections=(),
            top_symbols=(),
            alloc_bytes=0,
            function_count=0,
            object_count=0,
        )
        diff = compare_elf(empty, empty)
        assert diff.sections == ()
        assert diff.symbols == ()
        assert diff.summary.symbol_counts.total == 0
        assert all(item.delta == 0 for item in diff.summary.totals)
        assert diff.summary.top_growth == ()

    def test_identical_reports_are_all_same(self) -> None:
        baseline, current = elf_pair(_SYMBOLS, _SYMBOLS)
        diff = compare_elf(baseline, current)
        assert {item.status for item in diff.sections} == {SAME}
        assert {item.status for item in diff.symbols} == {SAME}
        assert all(item.delta == 0 for item in diff.sections)
        assert all(item.delta == 0 for item in diff.symbols)
        assert all(item.delta == 0 for item in diff.summary.totals)
        assert diff.summary.top_growth == ()


class TestMapSymbols:
    def test_sized_and_unsized_symbols(self) -> None:
        baseline = parse_map(_BASELINE_MAP, path="old.map")
        current = parse_map(_CURRENT_MAP, path="new.map")
        diff = compare_map(baseline, current)
        symbols = {item.name: item for item in diff.symbols}

        assert symbols["growing"].status == GROWN
        assert symbols["growing"].delta == 0x10
        assert symbols["shrinking"].status == SHRUNK
        assert symbols["shrinking"].delta == -8
        assert symbols["new_sized"].status == ADDED
        assert symbols["new_sized"].delta == 4
        assert symbols["old_sized"].status == REMOVED
        assert symbols["old_sized"].delta == -16

        # No printed size: presence only, never growth.
        assert symbols["_stext"].status == SAME
        assert symbols["_stext"].delta is None
        assert symbols["_stext"].baseline_size is None
        assert symbols["_stext"].current_size is None
        assert symbols["new_alias"].status == ADDED
        assert symbols["new_alias"].delta is None
        assert symbols["old_alias"].status == REMOVED
        assert symbols["old_alias"].delta is None

        counts = diff.summary.symbol_counts
        assert (counts.added, counts.removed, counts.grown, counts.shrunk) == (3, 2, 1, 1)
        # _stext, _sdata and data_sym are present with unchanged (or unknown)
        # sizes; bss_sized is new, so it is counted as added above.
        assert counts.same == 3

    def test_unsized_symbols_never_enter_top_growth(self) -> None:
        baseline = parse_map(_BASELINE_MAP, path="old.map")
        current = parse_map(_CURRENT_MAP, path="new.map")
        top = compare_map(baseline, current).summary.top_growth
        assert [item.name for item in top] == ["growing", "bss_sized", "new_sized"]

    def test_duplicate_unsized_and_sized_entries_take_the_known_size(self) -> None:
        baseline = parse_map(
            "Linker script and memory map\n\n.text 0x08000000 0x10\n"
            "                0x08000000                dup\n"
            "                0x08000000       0x8     dup\n",
            path="old.map",
        )
        current = parse_map(
            "Linker script and memory map\n\n.text 0x08000000 0x10\n"
            "                0x08000000       0x10     dup\n",
            path="new.map",
        )
        delta = by_name(compare_map(baseline, current).symbols, "dup")
        assert delta.baseline_size == 8
        assert delta.current_size == 0x10
        assert delta.delta == 8


class TestMapSectionsAndTotals:
    def test_section_deltas(self) -> None:
        baseline = parse_map(_BASELINE_MAP, path="old.map")
        current = parse_map(_CURRENT_MAP, path="new.map")
        sections = {item.name: item for item in compare_map(baseline, current).sections}
        assert sections[".text"].status == GROWN
        assert sections[".text"].delta == 0x80
        assert sections[".data"].status == SHRUNK
        assert sections[".data"].delta == -0x80
        assert sections[".rodata"].status == REMOVED
        assert sections[".bss"].status == ADDED

    def test_totals_include_total_and_named_regions(self) -> None:
        baseline = parse_map(_BASELINE_MAP, path="old.map")
        current = parse_map(_CURRENT_MAP, path="new.map")
        totals = {item.name: item for item in compare_map(baseline, current).summary.totals}
        assert set(totals) == {"total", "FLASH", "RAM"}
        assert totals["total"].baseline == 0x240
        assert totals["total"].current == 0x400
        assert totals["total"].delta == 0x1C0
        assert totals["FLASH"].baseline == 0x140
        assert totals["FLASH"].current == 0x180
        assert totals["RAM"].baseline == 0x100
        assert totals["RAM"].current == 0x280

    def test_a_map_without_memory_regions_still_has_a_total(self) -> None:
        report = parse_map("Linker script and memory map\n\n.text 0x08000000 0x10\n")
        diff = compare_map(report, report)
        assert [item.name for item in diff.summary.totals] == ["total"]

    def test_empty_maps_are_a_valid_diff(self) -> None:
        report = parse_map(
            "Memory Configuration\n\nName Origin Length Attributes\n"
            "*default* 0x0 0xffffffffffffffff\n"
        )
        diff = compare_map(report, report)
        assert diff.sections == ()
        assert diff.symbols == ()
        assert diff.summary.symbol_counts.total == 0
        assert [item.name for item in diff.summary.totals] == ["total"]


class TestDispatchAndValidation:
    def test_compare_reports_dispatches_by_type(self) -> None:
        baseline, current = elf_pair(_SYMBOLS, _CHANGED_SYMBOLS)
        assert isinstance(compare_reports(baseline, current), FirmwareDiff)
        map_report = parse_map(_BASELINE_MAP, path="old.map")
        assert compare_reports(map_report, map_report).kind == "map"

    def test_mixed_kinds_are_refused_in_chinese(self) -> None:
        elf = parse_elf(build_elf(), path="fw.elf")
        map_report = parse_map(_BASELINE_MAP, path="fw.map")
        with pytest.raises(DiffError, match="只能比较同类型的报告"):
            compare_reports(elf, map_report)
        with pytest.raises(DiffError, match="只能比较同类型的报告"):
            compare_reports(map_report, elf)

    def test_an_inconsistent_section_delta_is_refused(self) -> None:
        with pytest.raises(ValueError, match="delta"):
            SectionDelta("x", 1, 4, 2, GROWN)
        with pytest.raises(ValueError, match="same but delta"):
            SectionDelta("x", 1, 2, 1, SAME)

    def test_a_grown_symbol_without_sizes_is_refused(self) -> None:
        with pytest.raises(ValueError, match="without sizes"):
            SymbolDelta("x", None, 4, None, GROWN)

    def test_the_summary_carries_both_paths(self) -> None:
        baseline, current = elf_pair(_SYMBOLS, _CHANGED_SYMBOLS)
        summary = compare_elf(baseline, current).summary
        assert summary.baseline_path == "old.elf"
        assert summary.current_path == "new.elf"
        assert summary.kind == "elf"
