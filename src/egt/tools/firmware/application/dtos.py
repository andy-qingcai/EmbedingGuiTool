"""Data transfer objects of the firmware application layer.

The read models themselves live in the domain (they are pure descriptions of
a parsed file); this module re-exports them beside the mutable snapshot the
worker publishes, so the display layer has one place to import from.
"""

from __future__ import annotations

from dataclasses import dataclass

from egt.tools.firmware.domain.diff import (
    FirmwareDiff,
    SectionDelta,
    SymbolCounts,
    SymbolDelta,
    TotalDelta,
)
from egt.tools.firmware.domain.report import (
    ElfReport,
    ElfSection,
    ElfSegment,
    ElfSymbol,
    MapReport,
    MapSection,
    MapSymbol,
    MemoryRegion,
    SectionSize,
)

__all__ = [
    "ElfReport",
    "ElfSection",
    "ElfSegment",
    "ElfSymbol",
    "FirmwareDiff",
    "FirmwareSnapshot",
    "MapReport",
    "MapSection",
    "MapSymbol",
    "MemoryRegion",
    "SectionDelta",
    "SectionSize",
    "SymbolCounts",
    "SymbolDelta",
    "TotalDelta",
]


@dataclass(frozen=True, slots=True)
class FirmwareSnapshot:
    """Immutable view of the firmware session at a moment in time.

    ``elf`` / ``map`` hold the last report that parsed successfully and stays
    on screen while a new file is being read, or after a read failed. The
    failure is in ``error``; ``pending_path`` / ``pending_kind`` say what is
    currently being read, and ``pending_baseline`` says that read is a
    comparison baseline rather than the current image.

    ``baseline_*`` and ``diff`` are the last successful comparison: the
    baseline report, its path/kind and the size diff against the current
    report. They survive a failed baseline read but are dropped by a
    successful current load and by ``clear_baseline``.
    """

    revision: int = 0
    loading: bool = False
    source_path: str | None = None
    #: ``"elf"`` or ``"map"``; ``None`` before the first successful read.
    source_kind: str | None = None
    pending_path: str | None = None
    pending_kind: str | None = None
    #: True while the pending read is a comparison baseline, not a current file.
    pending_baseline: bool = False
    elf: ElfReport | None = None
    map: MapReport | None = None
    #: The last baseline that parsed successfully, beside its own report.
    baseline_path: str | None = None
    baseline_kind: str | None = None
    baseline_elf: ElfReport | None = None
    baseline_map: MapReport | None = None
    #: The comparison of ``baseline_*`` against the current report, when both exist.
    diff: FirmwareDiff | None = None
    error: str | None = None
