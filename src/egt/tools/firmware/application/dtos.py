"""Data transfer objects of the firmware application layer.

The read models themselves live in the domain (they are pure descriptions of
a parsed file); this module re-exports them beside the mutable snapshot the
worker publishes, so the display layer has one place to import from.
"""

from __future__ import annotations

from dataclasses import dataclass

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
    "FirmwareSnapshot",
    "MapReport",
    "MapSection",
    "MapSymbol",
    "MemoryRegion",
    "SectionSize",
]


@dataclass(frozen=True, slots=True)
class FirmwareSnapshot:
    """Immutable view of the firmware session at a moment in time.

    ``elf`` / ``map`` hold the last report that parsed successfully and stays
    on screen while a new file is being read, or after a read failed. The
    failure is in ``error``; ``pending_path`` / ``pending_kind`` say what is
    currently being read.
    """

    revision: int = 0
    loading: bool = False
    source_path: str | None = None
    #: ``"elf"`` or ``"map"``; ``None`` before the first successful read.
    source_kind: str | None = None
    pending_path: str | None = None
    pending_kind: str | None = None
    elf: ElfReport | None = None
    map: MapReport | None = None
    error: str | None = None
