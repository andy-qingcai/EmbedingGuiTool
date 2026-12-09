"""ELF reader tests: real images built with ``struct``, no fixture binaries on disk."""

from __future__ import annotations

import struct

import pytest

from egt.tools.firmware.domain.elf import parse_elf
from egt.tools.firmware.domain.errors import ElfError
from tests.unit.firmware.elf_fixture import BUILD_ID, build_elf, corrupt_magic, truncate


class TestElf32LittleEndian:
    @pytest.fixture()
    def report(self):
        return parse_elf(build_elf(bits=32, little=True), path="/tmp/fw.elf")

    def test_header_fields(self, report) -> None:
        assert report.path == "/tmp/fw.elf"
        assert report.class_bits == 32
        assert report.endian == "little"
        assert report.file_type == "EXEC"
        assert report.machine == "ARM"
        assert "Cortex-M" in report.machine_detail
        assert report.entry == 0x1000
        assert report.flags == 0x5000000
        assert report.osabi == "SYSV"

    def test_sections(self, report) -> None:
        sections = {section.name: section for section in report.sections}
        assert ".text" in sections and ".data" in sections and ".bss" in sections
        text = sections[".text"]
        assert text.type_name == "PROGBITS"
        assert text.flags_names == ("ALLOC", "EXEC")
        assert text.flags_text == "ALLOC|EXEC"
        assert text.addr == 0x1000
        assert text.size == 0x20
        assert text.entsize == 0
        assert sections[".bss"].type_name == "NOBITS"
        assert sections[".symtab"].type_name == "SYMTAB"
        assert sections[".symtab"].entsize == 16
        assert sections[".shstrtab"].type_name == "STRTAB"

    def test_program_headers(self, report) -> None:
        assert len(report.segments) == 2
        first, second = report.segments
        assert first.type_name == "LOAD"
        assert first.vaddr == 0x1000
        assert first.filesz == 0x20
        assert first.flags_names == ("READ", "EXEC")
        assert second.vaddr == 0x2000
        assert second.flags_names == ("READ", "WRITE")

    def test_symbols(self, report) -> None:
        names = {symbol.name: symbol for symbol in report.symbols}
        assert "" not in names
        assert set(names) == {"main", "helper", "counter", "bss_buf", "external"}
        main = names["main"]
        assert main.value == 0x1000
        assert main.size == 0x18
        assert main.type_name == "FUNC"
        assert main.bind_name == "GLOBAL"
        assert main.section_index == 1
        assert main.section_name == ".text"
        assert main.table == "symtab"
        assert names["helper"].bind_name == "LOCAL"
        assert names["counter"].type_name == "OBJECT"
        assert names["counter"].section_name == ".data"
        assert names["external"].section_name == "UNDEF"

    def test_counts(self, report) -> None:
        assert report.function_count == 3  # main, helper, external
        assert report.object_count == 2  # counter, bss_buf

    def test_build_id(self, report) -> None:
        assert report.build_id == BUILD_ID.hex()

    def test_overview_statistics(self, report) -> None:
        # .text 0x20 + .data 0x10 + .bss 0x40 + note (12 + 4 + 8) = 136
        assert report.alloc_bytes == 136
        assert [symbol.name for symbol in report.top_symbols] == [
            "bss_buf",
            "main",
            "helper",
            "counter",
        ]
        sizes = {item.name: item for item in report.section_sizes}
        assert sizes[".text"].size == 0x20
        assert sizes[".text"].symbol_count == 2
        assert sizes[".text"].symbol_bytes == 0x20
        assert sizes[".bss"].symbol_count == 1
        assert sizes[".bss"].symbol_bytes == 0x40
        assert [item.name for item in report.symbol_sections] == [".bss", ".text", ".data"]


class TestElf64BigEndian:
    def test_all_fields_are_read_big_endian(self) -> None:
        report = parse_elf(build_elf(bits=64, little=False), path="/tmp/big.elf")
        assert report.class_bits == 64
        assert report.endian == "big"
        assert report.machine == "AArch64"
        assert report.entry == 0x1000
        assert len(report.segments) == 2
        first = report.segments[0]
        assert first.type_name == "LOAD"
        assert first.vaddr == 0x1000
        assert first.filesz == 0x20
        assert report.symbols[0].name == "main"
        assert report.symbols[0].value == 0x1000
        assert report.build_id == BUILD_ID.hex()

    def test_elf32_big_endian(self) -> None:
        report = parse_elf(build_elf(bits=32, little=False))
        assert report.class_bits == 32
        assert report.endian == "big"
        assert report.machine == "ARM"
        assert report.symbols[0].name == "main"
        assert report.symbols[0].value == 0x1000

    def test_a_64_bit_symbol_table_uses_its_own_entry_size(self) -> None:
        report = parse_elf(build_elf(bits=64, little=True))
        symtab = next(section for section in report.sections if section.name == ".symtab")
        assert symtab.entsize == 24
        assert {symbol.name for symbol in report.symbols} >= {"main", "counter"}


class TestOptionalParts:
    def test_no_build_id_note_reads_as_none(self) -> None:
        report = parse_elf(build_elf(build_id=None))
        assert report.build_id is None
        assert ".note.gnu.build-id" not in {section.name for section in report.sections}

    def test_no_program_headers(self) -> None:
        report = parse_elf(build_elf(with_segments=False))
        assert report.segments == ()
        assert report.symbols  # the rest still parses

    def test_a_dynsym_section_is_read_and_labelled(self) -> None:
        data = bytearray(build_elf())
        report = parse_elf(bytes(data))
        symtab = next(section for section in report.sections if section.name == ".symtab")
        (shoff,) = struct.unpack_from("<I", data, 32)
        (shentsize,) = struct.unpack_from("<H", data, 16 + 30)
        entry = shoff + symtab.index * shentsize
        struct.pack_into("<I", data, entry + 4, 11)  # SHT_DYNSYM
        changed = parse_elf(bytes(data))
        assert changed.symbols
        assert {symbol.table for symbol in changed.symbols} == {"dynsym"}


class TestRejections:
    def test_a_file_shorter_than_the_magic(self) -> None:
        with pytest.raises(ElfError, match="太短"):
            parse_elf(b"\x7fEL")

    def test_bad_magic(self) -> None:
        with pytest.raises(ElfError, match="魔数"):
            parse_elf(corrupt_magic(build_elf()))

    def test_an_unknown_class(self) -> None:
        data = bytearray(build_elf())
        data[4] = 3
        with pytest.raises(ElfError, match="位宽"):
            parse_elf(bytes(data))

    def test_an_unknown_data_encoding(self) -> None:
        data = bytearray(build_elf())
        data[5] = 7
        with pytest.raises(ElfError, match="编码"):
            parse_elf(bytes(data))

    def test_a_truncated_header(self) -> None:
        with pytest.raises(ElfError, match="截断|文件头"):
            parse_elf(truncate(build_elf(), 40))

    def test_a_truncated_section_header_table(self) -> None:
        data = build_elf()
        with pytest.raises(ElfError, match="截断"):
            parse_elf(data[:-8])

    def test_a_nonsense_section_entry_size(self) -> None:
        data = bytearray(build_elf())
        # Rewrite the header's e_shentsize to zero and keep a non-zero shnum.
        struct.pack_into("<H", data, 16 + 30, 0)
        with pytest.raises(ElfError, match="节头表项大小"):
            parse_elf(bytes(data))

    def test_a_truncated_symbol_table(self) -> None:
        report = parse_elf(build_elf())
        symtab = next(section for section in report.sections if section.name == ".symtab")
        data = bytearray(build_elf())
        (shoff,) = struct.unpack_from("<I", data, 32)
        (shentsize,) = struct.unpack_from("<H", data, 16 + 30)
        entry = shoff + symtab.index * shentsize
        # sh_offset of the .symtab header points past the end of the file.
        struct.pack_into("<I", data, entry + 16, len(data) + 64)
        with pytest.raises(ElfError, match="截断"):
            parse_elf(bytes(data))
