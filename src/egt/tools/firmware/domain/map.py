"""GNU ld map reader.

A map is a text report, not a format with a grammar: the linker prints what it
did in a layout that has stayed stable for decades but is not specified. This
reader understands the parts an embedded developer looks at:

* the ``Memory Configuration`` table (``Name Origin Length Attributes``),
* the output sections of *Linker script and memory map*
  (``.text 0x08000000 0x1234``),
* symbol assignments printed under a section
  (``0x08000000   main``, ``0x08000000   _stext = .``,
  ``0x08000000   PROVIDE (__etext, .)``).

Anything else is skipped on purpose: an unfamiliar line must not make the
whole report unreadable. Only a file with none of those structures is refused,
and then the error names the line where the parser gave up.
"""

from __future__ import annotations

import re

from egt.tools.firmware.domain.errors import MapError
from egt.tools.firmware.domain.report import (
    TOP_SYMBOLS,
    MapReport,
    MapSection,
    MapSymbol,
    MemoryRegion,
)

_MEMORY_MARKER = "Memory Configuration"
_MAP_MARKER = "Linker script and memory map"
_MEMORY_HEADER_RE = re.compile(r"^\s*Name\s+Origin\s+Length\s+Attributes\s*$")
_REGION_RE = re.compile(
    r"^\s*(\S+)\s+(0x[0-9A-Fa-f]+|\d+)\s+(0x[0-9A-Fa-f]+|\d+)(?:\s+(.*?))?\s*$"
)
_SECTION_RE = re.compile(
    r"^(\S+)\s+(0x[0-9A-Fa-f]+)\s+(0x[0-9A-Fa-f]+)(?:\s+.*)?$"
)
_SYMBOL_RE = re.compile(r"^[ \t]+(0x[0-9A-Fa-f]+)[ \t]+(\S.*?)\s*$")
_NAME_RE = re.compile(r"^[A-Za-z_$][\w.$@]*$")
_PROVIDE_RE = re.compile(r"^PROVIDE(?:_HIDDEN)?\s*\((.*)\)\s*$")
_SIZED_SYMBOL_RE = re.compile(r"^(0x[0-9A-Fa-f]+)\s+([A-Za-z_$][\w.$@]*)$")
_OBJECT_SUFFIXES = (".o", ".obj", ".a", ".lib")
_NOT_SECTIONS = frozenset({"LOAD", "OUTPUT", "GROUP", "INPUT", "START", "SEARCH_DIR"})


def _parse_int(text: str) -> int:
    if text.lower().startswith("0x"):
        return int(text, 16)
    return int(text, 10)


def _parse_symbol_rest(rest: str) -> tuple[str, str | None, bool, int | None] | None:
    """``(name, expression, provides, size)`` for a symbol line, or ``None`` to skip."""
    rest = rest.strip().rstrip(";").strip()
    if not rest:
        return None
    # A symbol the linker printed with a size: ``0x10 0x8 name``. An input
    # section contribution has the same shape but is followed by an object
    # file (``0x10 0x8 build/foo.o``); the suffix check keeps those out.
    sized = _SIZED_SYMBOL_RE.match(rest)
    if sized is not None:
        name = sized.group(2)
        if not name.lower().endswith(_OBJECT_SUFFIXES):
            return name, None, False, int(sized.group(1), 16)
        return None
    # ``. = ALIGN(4)`` is the location counter, not a symbol worth listing.
    if rest.startswith("."):
        return None
    # An input-section contribution: ``0x10 build/foo.o`` (two hex fields).
    if rest.lower().startswith("0x"):
        return None

    provide = _PROVIDE_RE.match(rest)
    if provide is not None:
        inner = provide.group(1).strip()
        if not inner:
            return None
        if "," in inner:
            name, expression = inner.split(",", 1)
        elif "=" in inner:
            name, expression = inner.split("=", 1)
        else:
            return None
        name = name.strip()
        if not _NAME_RE.match(name):
            return None
        expression = expression.strip() or None
        return name, expression, True, None

    match = re.match(r"^([A-Za-z_$][\w.$@]*)\s*(?:=\s*(.*))?$", rest)
    if match is None:
        return None
    name = match.group(1)
    expression = (match.group(2) or "").strip() or None
    return name, expression, False, None


def parse_map(data: str | bytes, *, path: str = "") -> MapReport:
    """Read one GNU ld map. Raises :class:`MapError` when it cannot be recognised."""
    if isinstance(data, (bytes, bytearray, memoryview)):
        raw = bytes(data)
        if b"\x00" in raw[:4096]:
            raise MapError("不是文本 MAP 文件：内容里出现了 NUL 字节（像是二进制文件）", line=1)
        text = raw.decode("utf-8", "replace")
    elif isinstance(data, str):
        text = data
    else:
        raise TypeError(f"MAP 解析器需要文本或字节，收到 {type(data).__name__}")

    text = text.lstrip("\ufeff")
    lines = text.splitlines()
    if not any(line.strip() for line in lines):
        raise MapError("MAP 文件是空的", line=1)

    regions: list[MemoryRegion] = []
    sections: list[MapSection] = []
    symbols: list[MapSymbol] = []
    in_memory = False
    in_map = False
    memory_header_seen = False
    current_section: str | None = None

    for lineno, line in enumerate(lines, start=1):
        stripped = line.strip()
        if not stripped:
            # Blank lines separate the header from its rows, so they do not
            # end the memory table; the next marker does.
            continue
        if stripped == _MEMORY_MARKER:
            in_memory = True
            in_map = False
            memory_header_seen = False
            continue
        if stripped.startswith(_MAP_MARKER):
            in_memory = False
            in_map = True
            current_section = None
            continue

        if in_memory:
            if _MEMORY_HEADER_RE.match(line):
                memory_header_seen = True
                continue
            if not memory_header_seen:
                continue
            match = _REGION_RE.match(line)
            if match is not None:
                try:
                    origin = _parse_int(match.group(2))
                    length = _parse_int(match.group(3))
                except ValueError:
                    continue
                regions.append(
                    MemoryRegion(
                        name=match.group(1),
                        origin=origin,
                        length=length,
                        attributes=(match.group(4) or "").strip(),
                        line=lineno,
                    )
                )
            continue

        if not in_map:
            continue

        section_match = _SECTION_RE.match(line)
        if section_match is not None:
            name = section_match.group(1)
            if name in _NOT_SECTIONS or name.startswith("0x"):
                continue
            try:
                address = int(section_match.group(2), 16)
                size = int(section_match.group(3), 16)
            except ValueError:
                continue
            sections.append(MapSection(name=name, address=address, size=size, line=lineno))
            current_section = name
            continue

        symbol_match = _SYMBOL_RE.match(line)
        if symbol_match is not None:
            parsed = _parse_symbol_rest(symbol_match.group(2))
            if parsed is not None:
                name, expression, provides, symbol_size = parsed
                try:
                    address = int(symbol_match.group(1), 16)
                except ValueError:
                    continue
                symbols.append(
                    MapSymbol(
                        name=name,
                        address=address,
                        size=symbol_size,
                        section=current_section,
                        expression=expression,
                        provides=provides,
                        line=lineno,
                    )
                )

    if not regions and not sections and not symbols:
        first = next((number for number, line in enumerate(lines, 1) if line.strip()), 1)
        raise MapError(
            "无法识别的 MAP 文件：没有找到 Memory Configuration、"
            "Linker script and memory map 或任何段/符号",
            line=first,
        )

    sized = [symbol for symbol in symbols if symbol.size]
    if sized:
        top_symbols = tuple(
            sorted(sized, key=lambda symbol: (-(symbol.size or 0), symbol.name))[:TOP_SYMBOLS]
        )
    else:
        top_symbols = tuple(symbols[:TOP_SYMBOLS])

    return MapReport(
        path=path,
        regions=tuple(regions),
        sections=tuple(sections),
        symbols=tuple(symbols),
        top_symbols=top_symbols,
        total_section_size=sum(section.size for section in sections),
    )
