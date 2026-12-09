"""ELF reader: enough of the format to explain a firmware image's memory map.

Supported today: ELF32 and ELF64, little and big endian, the section header
table (with the common extended-numbering fields), the program header table,
``.symtab`` / ``.dynsym`` with their string tables, and the GNU build id note.
There is no DWARF, no disassembly and no relocation processing - those are
different tools.

Every read is bounds-checked against the bytes that were handed in: a truncated
file raises :class:`ElfError` instead of a bare ``struct.error``, and every
message is Chinese because it is shown in the pane.
"""

from __future__ import annotations

import struct

from egt.tools.firmware.domain.errors import ElfError
from egt.tools.firmware.domain.report import (
    TOP_SYMBOLS,
    ElfReport,
    ElfSection,
    ElfSegment,
    ElfSymbol,
    SectionSize,
)

_ELF_MAGIC = b"\x7fELF"
_CLASS_32 = 1
_CLASS_64 = 2
_DATA_LSB = 1
_DATA_MSB = 2

_SHT_SYMTAB = 2
_SHT_STRTAB = 3
_SHT_NOTE = 7
_SHT_NOBITS = 8
_SHT_DYNSYM = 11

_SHF_WRITE = 0x1
_SHF_ALLOC = 0x2
_SHF_EXEC = 0x4

_SHN_UNDEF = 0
_SHN_ABS = 0xFFF1
_SHN_COMMON = 0xFFF2
_SHN_XINDEX = 0xFFFF

_STT_OBJECT = 1
_STT_FUNC = 2

_SECTION_TYPES = {
    0: "NULL",
    1: "PROGBITS",
    2: "SYMTAB",
    3: "STRTAB",
    4: "RELA",
    5: "HASH",
    6: "DYNAMIC",
    7: "NOTE",
    8: "NOBITS",
    9: "REL",
    10: "SHLIB",
    11: "DYNSYM",
    14: "INIT_ARRAY",
    15: "FINI_ARRAY",
    16: "PREINIT_ARRAY",
    17: "GROUP",
    18: "SYMTAB_SHNDX",
    19: "RELR",
    0x70000001: "ARM_EXIDX",
    0x70000003: "ARM_ATTRIBUTES",
    0x6FFFFFF5: "GNU_ATTRIBUTES",
    0x6FFFFFF6: "GNU_HASH",
    0x6FFFFFFD: "GNU_VERDEF",
    0x6FFFFFFE: "GNU_VERNEED",
    0x6FFFFFFF: "GNU_VERSYM",
}

_SEGMENT_TYPES = {
    0: "NULL",
    1: "LOAD",
    2: "DYNAMIC",
    3: "INTERP",
    4: "NOTE",
    5: "SHLIB",
    6: "PHDR",
    7: "TLS",
    0x6474E550: "GNU_EH_FRAME",
    0x6474E551: "GNU_STACK",
    0x6474E552: "GNU_RELRO",
    0x6474E553: "GNU_PROPERTY",
    0x70000001: "ARM_EXIDX",
}

_MACHINES = {
    0: "None",
    2: "SPARC",
    3: "x86",
    4: "Motorola 68000",
    8: "MIPS",
    20: "PowerPC",
    21: "PowerPC64",
    22: "IBM S/390",
    40: "ARM",
    42: "SuperH",
    43: "SPARC v9",
    45: "ARC",
    50: "IA-64",
    62: "x86-64",
    83: "AVR",
    92: "OpenRISC",
    94: "Xtensa",
    105: "MSP430",
    113: "Altera Nios II",
    140: "Texas Instruments msp430",
    164: "QUALCOMM Hexagon",
    173: "Renesas RX",
    183: "AArch64",
    188: "Tilera TILEPro",
    189: "Xilinx MicroBlaze",
    195: "ARCv2",
    243: "RISC-V",
    247: "Linux BPF",
    252: "C-SKY",
    258: "LoongArch",
}

_MACHINE_DETAILS = {
    # e_machine has no Cortex-M value: the core reads as plain ARM.
    40: "Cortex-M / Cortex-A / Cortex-R",
}

_OSABI = {
    0: "SYSV",
    1: "HP-UX",
    2: "NetBSD",
    3: "Linux",
    6: "Solaris",
    7: "AIX",
    8: "IRIX",
    9: "FreeBSD",
    12: "OpenBSD",
    97: "ARM EABI",
    255: "Standalone",
}

_FILE_TYPES = {
    0: "NONE",
    1: "REL",
    2: "EXEC",
    3: "DYN",
    4: "CORE",
}

_SYMBOL_TYPES = {
    0: "NOTYPE",
    1: "OBJECT",
    2: "FUNC",
    3: "SECTION",
    4: "FILE",
    5: "COMMON",
    6: "TLS",
    10: "GNU_IFUNC",
}

_SYMBOL_BINDS = {
    0: "LOCAL",
    1: "GLOBAL",
    2: "WEAK",
    10: "GNU_UNIQUE",
}

_VISIBILITY = {
    0: "DEFAULT",
    1: "INTERNAL",
    2: "HIDDEN",
    3: "PROTECTED",
}


def _type_name(table: dict[int, str], value: int) -> str:
    return table.get(value, f"0x{value:X}")


def _cstring(table: bytes, offset: int) -> str:
    """Decode one NUL-terminated string; an out-of-range offset reads as empty."""
    if offset <= 0 or offset >= len(table):
        return ""
    end = table.find(b"\0", offset)
    if end < 0:
        end = len(table)
    return table[offset:end].decode("utf-8", "replace")


def _require(data: bytes, offset: int, length: int, what: str) -> None:
    if offset < 0 or length < 0 or offset + length > len(data):
        raise ElfError(
            f"{what}超出文件末尾：需要偏移 0x{offset:X} 起的 {length} 字节，"
            f"文件只有 {len(data)} 字节（文件被截断）"
        )


def _section_bytes(data: bytes, section: ElfSection) -> bytes:
    if section.type == _SHT_NOBITS or section.size == 0:
        return b""
    _require(data, section.offset, section.size, f"节 {section.name or section.index} 的内容")
    return data[section.offset : section.offset + section.size]


def parse_elf(data: bytes | bytearray | memoryview, *, path: str = "") -> ElfReport:
    """Read one ELF image. Raises :class:`ElfError` for anything unreadable."""
    if not isinstance(data, (bytes, bytearray, memoryview)):
        raise TypeError(f"ELF 解析器需要字节，收到 {type(data).__name__}")
    blob = bytes(data)
    size = len(blob)

    if size < 4:
        raise ElfError(f"文件太短，连 ELF 魔数都不完整（只有 {size} 字节）")
    if blob[:4] != _ELF_MAGIC:
        raise ElfError("不是 ELF 文件：文件头魔数不是 \\x7fELF")
    if size < 16:
        raise ElfError(f"ELF 标识区被截断（需要 16 字节，只有 {size} 字节）")

    ei_class = blob[4]
    ei_data = blob[5]
    if ei_class not in (_CLASS_32, _CLASS_64):
        raise ElfError(f"不支持的 ELF 位宽（EI_CLASS={ei_class}），只支持 32/64 位")
    if ei_data not in (_DATA_LSB, _DATA_MSB):
        raise ElfError(f"不支持的数据编码（EI_DATA={ei_data}），只支持小端/大端")

    is_64 = ei_class == _CLASS_64
    endian = "<" if ei_data == _DATA_LSB else ">"
    header_format = endian + ("HHIQQQIHHHHHH" if is_64 else "HHIIIIIHHHHHH")
    header_size = struct.calcsize(header_format)
    _require(blob, 16, header_size, "ELF 文件头")
    (
        e_type,
        e_machine,
        _e_version,
        e_entry,
        e_phoff,
        e_shoff,
        e_flags,
        e_ehsize,
        e_phentsize,
        e_phnum,
        e_shentsize,
        e_shnum,
        e_shstrndx,
    ) = struct.unpack_from(header_format, blob, 16)
    if e_ehsize != header_size:
        # A few old files are padded; accepting them is harmless, a *smaller*
        # header would mean our offsets are guesses.
        if e_ehsize < header_size:
            raise ElfError(f"ELF 文件头长度字段非法：{e_ehsize} < {header_size}")

    sections, section_zero = _read_sections(
        blob, endian, is_64, e_shoff, e_shentsize, e_shnum, e_shstrndx
    )

    phnum = e_phnum
    if phnum == _SHN_XINDEX:
        phnum = section_zero[7] if section_zero is not None else 0
    segments = _read_segments(blob, endian, is_64, e_phoff, e_phentsize, phnum)

    symbols = _read_symbols(blob, sections, endian, is_64)
    build_id = _read_build_id(blob, sections, endian)

    alloc_bytes = sum(section.size for section in sections if section.flags & _SHF_ALLOC)
    symbol_bytes: dict[int, int] = {}
    symbol_counts: dict[int, int] = {}
    for symbol in symbols:
        if 0 < symbol.section_index < len(sections):
            symbol_bytes[symbol.section_index] = (
                symbol_bytes.get(symbol.section_index, 0) + symbol.size
            )
            symbol_counts[symbol.section_index] = symbol_counts.get(symbol.section_index, 0) + 1
    section_sizes = tuple(
        sorted(
            (
                SectionSize(
                    name=section.name or f"<{section.index}>",
                    size=section.size,
                    symbol_bytes=symbol_bytes.get(section.index, 0),
                    symbol_count=symbol_counts.get(section.index, 0),
                )
                for section in sections
                if section.size > 0
            ),
            key=lambda item: (-item.size, item.name),
        )
    )
    top_symbols = tuple(
        sorted(
            (symbol for symbol in symbols if symbol.size > 0),
            key=lambda symbol: (-symbol.size, symbol.name),
        )[:TOP_SYMBOLS]
    )
    symbol_sections = tuple(
        sorted(
            (item for item in section_sizes if item.symbol_bytes > 0),
            key=lambda item: (-item.symbol_bytes, item.name),
        )[:TOP_SYMBOLS]
    )

    machine = _type_name(_MACHINES, e_machine)
    return ElfReport(
        path=path,
        class_bits=64 if is_64 else 32,
        endian="little" if ei_data == _DATA_LSB else "big",
        file_type=_type_name(_FILE_TYPES, e_type),
        machine=machine,
        machine_detail=_MACHINE_DETAILS.get(e_machine, ""),
        entry=e_entry,
        flags=e_flags,
        osabi=_type_name(_OSABI, blob[7]),
        sections=sections,
        segments=segments,
        symbols=symbols,
        build_id=build_id,
        alloc_bytes=alloc_bytes,
        section_sizes=section_sizes,
        symbol_sections=symbol_sections,
        top_symbols=top_symbols,
        function_count=sum(1 for symbol in symbols if symbol.type == _STT_FUNC),
        object_count=sum(1 for symbol in symbols if symbol.type == _STT_OBJECT),
    )


def _read_sections(
    blob: bytes,
    endian: str,
    is_64: bool,
    shoff: int,
    shentsize: int,
    shnum: int,
    shstrndx: int,
) -> tuple[tuple[ElfSection, ...], tuple[int, ...] | None]:
    """Read the section header table; returns the sections and raw section 0."""
    if shoff == 0:
        return (), None
    expected = 64 if is_64 else 40
    if shentsize < expected:
        raise ElfError(f"节头表项大小非法：{shentsize} < {expected}")
    _require(blob, shoff, expected, "节头表第 0 项（扩展编号）")
    section_format = endian + ("IIQQQQIIQQ" if is_64 else "IIIIIIIIII")
    section_zero = struct.unpack_from(section_format, blob, shoff)

    count = shnum
    if count == 0:
        count = section_zero[5]  # sh_size of the null section
    if shstrndx == _SHN_XINDEX:
        shstrndx = section_zero[6]  # sh_link of the null section
    if count == 0:
        return (), section_zero
    if count > 100_000:
        raise ElfError(f"节头表项数异常：{count}")
    _require(blob, shoff, count * shentsize, f"{count} 项节头表")

    raw = [
        struct.unpack_from(section_format, blob, shoff + index * shentsize)
        for index in range(count)
    ]
    names = b""
    if 0 < shstrndx < count:
        name_section = raw[shstrndx]
        names_offset, names_size = name_section[4], name_section[5]
        if names_size:
            _require(blob, names_offset, names_size, "节名串表")
            names = blob[names_offset : names_offset + names_size]

    sections = []
    for index, entry in enumerate(raw):
        (
            sh_name,
            sh_type,
            sh_flags,
            sh_addr,
            sh_offset,
            sh_size,
            sh_link,
            sh_info,
            _sh_addralign,
            sh_entsize,
        ) = entry
        name = _cstring(names, sh_name) if index != 0 else ""
        sections.append(
            ElfSection(
                index=index,
                name=name,
                type=sh_type,
                type_name=_type_name(_SECTION_TYPES, sh_type),
                flags=sh_flags,
                flags_names=tuple(
                    text
                    for bit, text in (
                        (_SHF_ALLOC, "ALLOC"),
                        (_SHF_EXEC, "EXEC"),
                        (_SHF_WRITE, "WRITE"),
                    )
                    if sh_flags & bit
                ),
                addr=sh_addr,
                offset=sh_offset,
                size=sh_size,
                entsize=sh_entsize,
                link=sh_link,
                info=sh_info,
            )
        )
    return tuple(sections), section_zero


def _read_segments(
    blob: bytes,
    endian: str,
    is_64: bool,
    phoff: int,
    phentsize: int,
    phnum: int,
) -> tuple[ElfSegment, ...]:
    """Read the program header table (empty when the file has none)."""
    if phoff == 0 or phnum == 0:
        return ()
    expected = 56 if is_64 else 32
    if phentsize < expected:
        raise ElfError(f"程序头表项大小非法：{phentsize} < {expected}")
    if phnum > 10_000:
        raise ElfError(f"程序头表项数异常：{phnum}")
    _require(blob, phoff, phnum * phentsize, f"{phnum} 项程序头表")

    segments = []
    for index in range(phnum):
        offset = phoff + index * phentsize
        if is_64:
            p_type, p_flags, p_offset, p_vaddr, p_paddr, p_filesz, p_memsz, p_align = (
                struct.unpack_from(endian + "IIQQQQQQ", blob, offset)
            )
        else:
            p_type, p_offset, p_vaddr, p_paddr, p_filesz, p_memsz, p_flags, p_align = (
                struct.unpack_from(endian + "IIIIIIII", blob, offset)
            )
        segments.append(
            ElfSegment(
                index=index,
                type=p_type,
                type_name=_type_name(_SEGMENT_TYPES, p_type),
                offset=p_offset,
                vaddr=p_vaddr,
                paddr=p_paddr,
                filesz=p_filesz,
                memsz=p_memsz,
                flags=p_flags,
                flags_names=tuple(
                    text
                    for bit, text in ((0x4, "READ"), (0x2, "WRITE"), (0x1, "EXEC"))
                    if p_flags & bit
                ),
                align=p_align,
            )
        )
    return tuple(segments)


def _read_symbols(
    blob: bytes, sections: tuple[ElfSection, ...], endian: str, is_64: bool
) -> tuple[ElfSymbol, ...]:
    """Read every named symbol of ``.symtab`` and ``.dynsym``."""
    expected = 24 if is_64 else 16
    symbols: list[ElfSymbol] = []
    string_tables: dict[int, bytes] = {}

    for section in sections:
        if section.type not in (_SHT_SYMTAB, _SHT_DYNSYM):
            continue
        if section.size == 0:
            continue
        entsize = section.entsize or expected
        if entsize < expected:
            raise ElfError(
                f"符号表 {section.name or section.index} 的表项大小非法：{entsize} < {expected}"
            )
        _require(blob, section.offset, section.size, f"符号表 {section.name or section.index}")
        if section.size % entsize:
            raise ElfError(
                f"符号表 {section.name or section.index} 的大小 {section.size} "
                f"不是表项大小 {entsize} 的整数倍"
            )

        if section.link not in string_tables:
            table = b""
            if 0 <= section.link < len(sections):
                string_section = sections[section.link]
                if string_section.type == _SHT_STRTAB:
                    table = _section_bytes(blob, string_section)
            string_tables[section.link] = table
        strings = string_tables[section.link]
        table_name = "dynsym" if section.type == _SHT_DYNSYM else "symtab"

        for index in range(section.size // entsize):
            offset = section.offset + index * entsize
            if is_64:
                st_name, st_info, st_other, st_shndx, st_value, st_size = struct.unpack_from(
                    endian + "IBBHQQ", blob, offset
                )
            else:
                st_name, st_value, st_size, st_info, st_other, st_shndx = struct.unpack_from(
                    endian + "IIIBBH", blob, offset
                )
            name = _cstring(strings, st_name)
            if not name:
                continue
            section_name = _symbol_section_name(sections, st_shndx)
            symbols.append(
                ElfSymbol(
                    name=name,
                    value=st_value,
                    size=st_size,
                    type=st_info & 0xF,
                    type_name=_type_name(_SYMBOL_TYPES, st_info & 0xF),
                    bind=(st_info >> 4) & 0xF,
                    bind_name=_type_name(_SYMBOL_BINDS, (st_info >> 4) & 0xF),
                    visibility=st_other & 0x3,
                    visibility_name=_type_name(_VISIBILITY, st_other & 0x3),
                    section_index=st_shndx,
                    section_name=section_name,
                    table=table_name,
                )
            )
    return tuple(symbols)


def _symbol_section_name(sections: tuple[ElfSection, ...], index: int) -> str:
    if index == _SHN_UNDEF:
        return "UNDEF"
    if index == _SHN_ABS:
        return "ABS"
    if index == _SHN_COMMON:
        return "COMMON"
    if 0 < index < len(sections):
        return sections[index].name or f"<{index}>"
    return "RESERVED"


def _read_build_id(
    blob: bytes, sections: tuple[ElfSection, ...], endian: str
) -> str | None:
    """The GNU build id from ``.note.gnu.build-id`` (any GNU note, in fact)."""
    for section in sections:
        if section.type != _SHT_NOTE or section.size == 0:
            continue
        try:
            content = _section_bytes(blob, section)
        except ElfError:
            continue
        position = 0
        while position + 12 <= len(content):
            namesz, descsz, note_type = struct.unpack_from(endian + "III", content, position)
            position += 12
            name_pad = (4 - namesz % 4) % 4
            name_end = position + namesz
            if name_end > len(content):
                break
            name = content[position:name_end].rstrip(b"\0")
            position = name_end + name_pad
            desc_end = position + descsz
            if desc_end > len(content):
                break
            desc = content[position:desc_end]
            position = desc_end + (4 - descsz % 4) % 4
            if name == b"GNU" and note_type == 3 and desc:
                return desc.hex()
    return None
