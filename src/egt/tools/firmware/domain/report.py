"""Read models of the firmware analysis domain.

They describe what a compiler ELF file or a GNU ld map file contains, in the
form the display stage needs: sections, program headers, symbols, memory
regions and a few overview statistics. Everything is immutable and plain
Python; the parsers in :mod:`egt.tools.firmware.domain.elf` and
:mod:`egt.tools.firmware.domain.map` build them.
"""

from __future__ import annotations

from dataclasses import dataclass

#: How many symbols the overview keeps as "largest symbols".
TOP_SYMBOLS = 20


@dataclass(frozen=True, slots=True)
class ElfSection:
    """One entry of the section header table."""

    index: int
    name: str
    type: int
    type_name: str
    flags: int
    flags_names: tuple[str, ...]
    addr: int
    offset: int
    size: int
    entsize: int
    link: int
    info: int

    @property
    def is_alloc(self) -> bool:
        return bool(self.flags & 0x2)

    @property
    def flags_text(self) -> str:
        return "|".join(self.flags_names)


@dataclass(frozen=True, slots=True)
class ElfSegment:
    """One entry of the program header table (a LOAD segment, a note, ...)."""

    index: int
    type: int
    type_name: str
    offset: int
    vaddr: int
    paddr: int
    filesz: int
    memsz: int
    flags: int
    flags_names: tuple[str, ...]
    align: int

    @property
    def flags_text(self) -> str:
        return "|".join(self.flags_names)


@dataclass(frozen=True, slots=True)
class ElfSymbol:
    """One named entry of ``.symtab`` or ``.dynsym``."""

    name: str
    value: int
    size: int
    type: int
    type_name: str
    bind: int
    bind_name: str
    visibility: int
    visibility_name: str
    section_index: int
    section_name: str
    table: str


@dataclass(frozen=True, slots=True)
class SectionSize:
    """An allocated (or non-empty) section and the symbols that live in it."""

    name: str
    size: int
    symbol_bytes: int
    symbol_count: int


@dataclass(frozen=True, slots=True)
class ElfReport:
    """Everything the tool reads out of one ELF file."""

    path: str
    class_bits: int
    endian: str
    file_type: str
    machine: str
    machine_detail: str
    entry: int
    flags: int
    osabi: str
    sections: tuple[ElfSection, ...]
    segments: tuple[ElfSegment, ...]
    symbols: tuple[ElfSymbol, ...]
    build_id: str | None
    alloc_bytes: int
    section_sizes: tuple[SectionSize, ...]
    #: Sections ranked by the bytes their symbols occupy (largest first).
    symbol_sections: tuple[SectionSize, ...]
    top_symbols: tuple[ElfSymbol, ...]
    function_count: int
    object_count: int


@dataclass(frozen=True, slots=True)
class MemoryRegion:
    """One row of the map's ``Memory Configuration`` table."""

    name: str
    origin: int
    length: int
    attributes: str
    line: int


@dataclass(frozen=True, slots=True)
class MapSection:
    """One output section of the linker script / memory map."""

    name: str
    address: int
    size: int
    line: int


@dataclass(frozen=True, slots=True)
class MapSymbol:
    """A symbol assignment found in the map.

    GNU ld maps usually do not carry symbol sizes, so ``size`` is ``None``
    unless the map printed a size next to the name. ``section`` is the output
    section the symbol was listed under, when one was being read.
    """

    name: str
    address: int
    size: int | None = None
    section: str | None = None
    expression: str | None = None
    provides: bool = False
    line: int = 0


@dataclass(frozen=True, slots=True)
class MapReport:
    """Everything the tool reads out of one GNU ld map file."""

    path: str
    regions: tuple[MemoryRegion, ...]
    sections: tuple[MapSection, ...]
    symbols: tuple[MapSymbol, ...]
    top_symbols: tuple[MapSymbol, ...]
    total_section_size: int
