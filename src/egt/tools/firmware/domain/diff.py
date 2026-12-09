"""Size comparison between two firmware reports (baseline vs. current).

The comparison answers one release question: *how much bigger did the image
get?* It therefore compares **sizes only**; addresses are deliberately not
compared because they move for reasons that have nothing to do with growth.

Matching rules
--------------
* Sections are matched by name. A section that only one side has is ``added``
  or ``removed``; a section both sides have is ``grown``, ``shrunk`` or
  ``same`` by the sign of the size change. Sections with a zero size are not
  listed (they carry no size information); absence is therefore represented by
  size ``0``.
* Symbols are matched by name, too. ``.symtab`` and ``.dynsym`` repeat the
  same symbol, and a linker map can print one name twice (a definition plus an
  alias), so duplicates are merged **by taking the largest known size**, never
  by adding them up: the two tables describe the same bytes, and summing them
  would double-count. If one duplicate has a size and another does not, the
  known size wins; if none has a size, the merged size is ``None``.
* ELF symbols without a section (``UNDEF`` imports) are not compared: they are
  references, not bytes in the image.
* A GNU ld map usually prints no symbol sizes at all. Such a symbol is compared
  for presence only: it can be ``added`` or ``removed``, but it never counts as
  ``grown``/``shrunk`` and its ``delta`` stays ``None``. A missing symbol on one
  side of a *sized* comparison contributes ``0`` bytes (absence occupies
  nothing), so an added 32-byte symbol has ``delta == 32``.

``None`` means "size unknown"; ``0`` means "known to be zero / absent". The
difference matters: a symbol of unknown size cannot have a delta.

The reports are the read models of :mod:`egt.tools.firmware.domain.report`;
nothing here opens or parses a file.
"""

from __future__ import annotations

from collections.abc import Iterable
from dataclasses import dataclass

from egt.tools.firmware.domain.errors import DiffError
from egt.tools.firmware.domain.report import TOP_SYMBOLS, ElfReport, MapReport

#: Status values of a :class:`SectionDelta` / :class:`SymbolDelta`.
ADDED = "added"
REMOVED = "removed"
GROWN = "grown"
SHRUNK = "shrunk"
SAME = "same"

DELTA_STATUSES = frozenset({ADDED, REMOVED, GROWN, SHRUNK, SAME})

# ELF constants used for the summary totals. They mirror the values the ELF
# reader uses; the reader keeps its own private copies.
_SHF_WRITE = 0x1
_SHF_ALLOC = 0x2
_SHF_EXEC = 0x4
_SHT_NOBITS = 8
_SHN_UNDEF = 0

#: GNU ld's placeholder region when no MEMORY command was used. It spans the
#: whole address space and would only duplicate the ``total`` row.
_DEFAULT_REGION = "*default*"


def _sign_status(delta: int) -> str:
    if delta > 0:
        return GROWN
    if delta < 0:
        return SHRUNK
    return SAME


@dataclass(frozen=True, slots=True)
class SectionDelta:
    """One section on both sides of the comparison.

    ``status`` is ``added`` when the section only exists in the current report
    (``baseline_size`` is then ``0``), ``removed`` when it only exists in the
    baseline (``current_size`` is then ``0``), and ``grown`` / ``shrunk`` /
    ``same`` otherwise. ``delta`` is always ``current_size - baseline_size``.
    """

    name: str
    baseline_size: int
    current_size: int
    delta: int
    status: str

    def __post_init__(self) -> None:
        if self.status not in DELTA_STATUSES:
            raise ValueError(f"unknown section delta status: {self.status!r}")
        if self.delta != self.current_size - self.baseline_size:
            raise ValueError(
                f"section {self.name!r}: delta {self.delta} does not match "
                f"current {self.current_size} - baseline {self.baseline_size}"
            )
        if self.status == ADDED and self.baseline_size != 0:
            raise ValueError(f"section {self.name!r}: an added section has no baseline size")
        if self.status == REMOVED and self.current_size != 0:
            raise ValueError(f"section {self.name!r}: a removed section has no current size")
        if self.status == SAME and self.delta != 0:
            raise ValueError(f"section {self.name!r}: same but delta is {self.delta}")
        if self.status == GROWN and self.delta <= 0:
            raise ValueError(f"section {self.name!r}: grown but delta is {self.delta}")
        if self.status == SHRUNK and self.delta >= 0:
            raise ValueError(f"section {self.name!r}: shrunk but delta is {self.delta}")


@dataclass(frozen=True, slots=True)
class SymbolDelta:
    """One symbol on both sides of the comparison.

    ``baseline_size`` / ``current_size`` are ``None`` when that side's size is
    unknown (a GNU ld map symbol without a printed size). A symbol that is
    absent on one side while the other side's size is known gets ``0`` there.
    ``delta`` is ``None`` whenever a size is unknown; such a symbol is compared
    for presence only and its status is ``added``, ``removed`` or ``same``.
    """

    name: str
    baseline_size: int | None
    current_size: int | None
    delta: int | None
    status: str

    def __post_init__(self) -> None:
        if self.status not in DELTA_STATUSES:
            raise ValueError(f"unknown symbol delta status: {self.status!r}")
        if self.baseline_size is None or self.current_size is None:
            if self.status in (GROWN, SHRUNK):
                raise ValueError(
                    f"symbol {self.name!r}: cannot be {self.status} without sizes on both sides"
                )
            if self.delta is not None:
                raise ValueError(f"symbol {self.name!r}: an unknown size has no delta")
            if self.status == ADDED and self.baseline_size is not None:
                raise ValueError(
                    f"symbol {self.name!r}: an added symbol has no baseline size"
                )
            if self.status == REMOVED and self.current_size is not None:
                raise ValueError(
                    f"symbol {self.name!r}: a removed symbol has no current size"
                )
            return
        if self.delta != self.current_size - self.baseline_size:
            raise ValueError(
                f"symbol {self.name!r}: delta {self.delta} does not match "
                f"current {self.current_size} - baseline {self.baseline_size}"
            )
        if self.status == ADDED and self.baseline_size != 0:
            raise ValueError(f"symbol {self.name!r}: an added symbol has no baseline size")
        if self.status == REMOVED and self.current_size != 0:
            raise ValueError(f"symbol {self.name!r}: a removed symbol has no current size")
        if self.status == SAME and self.delta != 0:
            raise ValueError(f"symbol {self.name!r}: same but delta is {self.delta}")
        if self.status == GROWN and self.delta <= 0:
            raise ValueError(f"symbol {self.name!r}: grown but delta is {self.delta}")
        if self.status == SHRUNK and self.delta >= 0:
            raise ValueError(f"symbol {self.name!r}: shrunk but delta is {self.delta}")


@dataclass(frozen=True, slots=True)
class TotalDelta:
    """A named size total on both sides.

    ELF reports have ``alloc``, ``code``, ``data`` and ``bss``; a map report
    has ``total`` plus one row per named memory region. A region's row counts
    the sections whose address falls inside it.
    """

    name: str
    baseline: int
    current: int
    delta: int

    def __post_init__(self) -> None:
        if self.delta != self.current - self.baseline:
            raise ValueError(
                f"total {self.name!r}: delta {self.delta} does not match "
                f"current {self.current} - baseline {self.baseline}"
            )


@dataclass(frozen=True, slots=True)
class SymbolCounts:
    """How many symbols changed in which way.

    ``same`` includes symbols whose size is unknown on at least one side: their
    presence did not change, and they must not show up as growth.
    """

    added: int = 0
    removed: int = 0
    grown: int = 0
    shrunk: int = 0
    same: int = 0

    @property
    def total(self) -> int:
        return self.added + self.removed + self.grown + self.shrunk + self.same


@dataclass(frozen=True, slots=True)
class DiffSummary:
    """The overview rows of a comparison."""

    kind: str
    baseline_path: str
    current_path: str
    totals: tuple[TotalDelta, ...]
    symbol_counts: SymbolCounts
    #: Symbols whose size grew, largest growth first (new symbols included).
    top_growth: tuple[SymbolDelta, ...]


@dataclass(frozen=True, slots=True)
class FirmwareDiff:
    """A complete baseline/current comparison of one report kind."""

    kind: str
    summary: DiffSummary
    sections: tuple[SectionDelta, ...]
    symbols: tuple[SymbolDelta, ...]

    def __post_init__(self) -> None:
        if self.kind not in ("elf", "map"):
            raise ValueError(f"unknown firmware report kind: {self.kind!r}")


def _merge_sizes(pairs: Iterable[tuple[str, int | None]]) -> dict[str, int | None]:
    """Merge duplicate names by keeping the largest known size (never summing)."""
    merged: dict[str, int | None] = {}
    for name, size in pairs:
        if name not in merged:
            merged[name] = size
            continue
        known = merged[name]
        if known is None:
            merged[name] = size
        elif size is not None and size > known:
            merged[name] = size
    return merged


def _elf_section_sizes(report: ElfReport) -> dict[str, int]:
    """Named sections with a size, duplicates merged by adding their bytes."""
    sizes: dict[str, int] = {}
    for section in report.sections:
        if not section.name or section.size <= 0:
            continue
        sizes[section.name] = sizes.get(section.name, 0) + section.size
    return sizes


def _elf_symbol_sizes(report: ElfReport) -> dict[str, int | None]:
    """Defined named symbols, duplicate names merged by taking the largest size."""
    return _merge_sizes(
        (symbol.name, symbol.size)
        for symbol in report.symbols
        if symbol.name and symbol.section_index != _SHN_UNDEF
    )


def _map_section_sizes(report: MapReport) -> dict[str, int]:
    """Map sections with a size, duplicate names merged by adding their bytes."""
    sizes: dict[str, int] = {}
    for section in report.sections:
        if section.size <= 0:
            continue
        sizes[section.name] = sizes.get(section.name, 0) + section.size
    return sizes


def _map_symbol_sizes(report: MapReport) -> dict[str, int | None]:
    return _merge_sizes(
        (symbol.name, symbol.size) for symbol in report.symbols if symbol.name
    )


def _section_delta(name: str, baseline: int, current: int, present: str) -> SectionDelta:
    if present == "baseline":
        return SectionDelta(name, baseline, 0, -baseline, REMOVED)
    if present == "current":
        return SectionDelta(name, 0, current, current, ADDED)
    return SectionDelta(
        name, baseline, current, current - baseline, _sign_status(current - baseline)
    )


def _symbol_delta(
    name: str,
    baseline: int | None,
    current: int | None,
    *,
    in_baseline: bool,
    in_current: bool,
) -> SymbolDelta:
    if not in_baseline:
        size = current
        return SymbolDelta(name, None if size is None else 0, size, size, ADDED)
    if not in_current:
        size = baseline
        return SymbolDelta(
            name,
            size,
            None if size is None else 0,
            None if size is None else -size,
            REMOVED,
        )
    if baseline is None or current is None:
        # Present on both sides, but at least one side has no printed size:
        # presence unchanged, growth unknown.
        return SymbolDelta(name, baseline, current, None, SAME)
    return SymbolDelta(
        name, baseline, current, current - baseline, _sign_status(current - baseline)
    )


def _section_deltas(
    baseline: dict[str, int], current: dict[str, int]
) -> tuple[SectionDelta, ...]:
    rows = []
    for name in sorted(set(baseline) | set(current)):
        if name in baseline and name in current:
            present = "both"
        elif name in baseline:
            present = "baseline"
        else:
            present = "current"
        rows.append(_section_delta(name, baseline.get(name, 0), current.get(name, 0), present))
    rows.sort(key=lambda item: (-abs(item.delta), item.name))
    return tuple(rows)


def _symbol_deltas(
    baseline: dict[str, int | None], current: dict[str, int | None]
) -> tuple[SymbolDelta, ...]:
    rows = [
        _symbol_delta(
            name,
            baseline.get(name),
            current.get(name),
            in_baseline=name in baseline,
            in_current=name in current,
        )
        for name in set(baseline) | set(current)
    ]
    rows.sort(
        key=lambda item: (
            item.delta is None,
            -abs(item.delta or 0),
            item.name,
        )
    )
    return tuple(rows)


def _symbol_counts(symbols: tuple[SymbolDelta, ...]) -> SymbolCounts:
    counts = {ADDED: 0, REMOVED: 0, GROWN: 0, SHRUNK: 0, SAME: 0}
    for symbol in symbols:
        counts[symbol.status] += 1
    return SymbolCounts(
        added=counts[ADDED],
        removed=counts[REMOVED],
        grown=counts[GROWN],
        shrunk=counts[SHRUNK],
        same=counts[SAME],
    )


def _top_growth(symbols: tuple[SymbolDelta, ...]) -> tuple[SymbolDelta, ...]:
    grown = [symbol for symbol in symbols if symbol.delta is not None and symbol.delta > 0]
    grown.sort(key=lambda item: (-(item.delta or 0), item.name))
    return tuple(grown[:TOP_SYMBOLS])


def _elf_totals(baseline: ElfReport, current: ElfReport) -> tuple[TotalDelta, ...]:
    def code(report: ElfReport) -> int:
        return sum(section.size for section in report.sections if section.flags & _SHF_EXEC)

    def data(report: ElfReport) -> int:
        return sum(
            section.size
            for section in report.sections
            if section.flags & _SHF_WRITE and section.type != _SHT_NOBITS
        )

    def bss(report: ElfReport) -> int:
        return sum(section.size for section in report.sections if section.type == _SHT_NOBITS)

    specs = (
        ("alloc", lambda report: report.alloc_bytes),
        ("code", code),
        ("data", data),
        ("bss", bss),
    )
    return tuple(
        TotalDelta(name, getter(baseline), getter(current), getter(current) - getter(baseline))
        for name, getter in specs
    )


def _region_used(report: MapReport, name: str) -> int:
    region = next((item for item in report.regions if item.name == name), None)
    if region is None or region.length <= 0:
        return 0
    end = region.origin + region.length
    return sum(
        section.size
        for section in report.sections
        if section.size > 0 and region.origin <= section.address < end
    )


def _map_totals(baseline: MapReport, current: MapReport) -> tuple[TotalDelta, ...]:
    rows = [
        TotalDelta(
            "total",
            baseline.total_section_size,
            current.total_section_size,
            current.total_section_size - baseline.total_section_size,
        )
    ]
    names: list[str] = []
    for report in (baseline, current):
        for region in report.regions:
            if region.name == _DEFAULT_REGION or region.name in names:
                continue
            names.append(region.name)
    for name in names:
        before = _region_used(baseline, name)
        after = _region_used(current, name)
        rows.append(TotalDelta(name, before, after, after - before))
    return tuple(rows)


def compare_elf(baseline: ElfReport, current: ElfReport) -> FirmwareDiff:
    """Compare two ELF reports by section and symbol size."""
    sections = _section_deltas(_elf_section_sizes(baseline), _elf_section_sizes(current))
    symbols = _symbol_deltas(_elf_symbol_sizes(baseline), _elf_symbol_sizes(current))
    summary = DiffSummary(
        kind="elf",
        baseline_path=baseline.path,
        current_path=current.path,
        totals=_elf_totals(baseline, current),
        symbol_counts=_symbol_counts(symbols),
        top_growth=_top_growth(symbols),
    )
    return FirmwareDiff(kind="elf", summary=summary, sections=sections, symbols=symbols)


def compare_map(baseline: MapReport, current: MapReport) -> FirmwareDiff:
    """Compare two GNU ld map reports by section and symbol size."""
    sections = _section_deltas(_map_section_sizes(baseline), _map_section_sizes(current))
    symbols = _symbol_deltas(_map_symbol_sizes(baseline), _map_symbol_sizes(current))
    summary = DiffSummary(
        kind="map",
        baseline_path=baseline.path,
        current_path=current.path,
        totals=_map_totals(baseline, current),
        symbol_counts=_symbol_counts(symbols),
        top_growth=_top_growth(symbols),
    )
    return FirmwareDiff(kind="map", summary=summary, sections=sections, symbols=symbols)


def compare_reports(
    baseline: ElfReport | MapReport, current: ElfReport | MapReport
) -> FirmwareDiff:
    """Compare two reports of the same kind; mixed kinds raise :class:`DiffError`."""
    if isinstance(baseline, ElfReport) and isinstance(current, ElfReport):
        return compare_elf(baseline, current)
    if isinstance(baseline, MapReport) and isinstance(current, MapReport):
        return compare_map(baseline, current)

    def describe(report: object) -> str:
        if isinstance(report, ElfReport):
            return "ELF"
        if isinstance(report, MapReport):
            return "MAP"
        return type(report).__name__

    raise DiffError(
        f"只能比较同类型的报告：基线是 {describe(baseline)}，当前是 {describe(current)}"
    )
