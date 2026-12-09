"""GNU ld map reader tests on a map-shaped text fixture (and its noise lines)."""

from __future__ import annotations

import pytest

from egt.tools.firmware.domain.errors import MapError
from egt.tools.firmware.domain.map import parse_map
from tests.unit.firmware.map_fixture import MAP_TEXT


class TestMemoryConfiguration:
    @pytest.fixture()
    def report(self):
        return parse_map(MAP_TEXT, path="firmware.map")

    def test_regions(self, report) -> None:
        assert [region.name for region in report.regions] == ["*default*", "FLASH", "RAM"]
        flash = report.regions[1]
        assert flash.origin == 0x08000000
        assert flash.length == 0x00080000
        assert flash.attributes == "xr"
        assert report.regions[2].attributes == "rw"
        assert report.regions[0].length == 0xFFFFFFFFFFFFFFFF

    def test_sections(self, report) -> None:
        assert [section.name for section in report.sections] == [".text", ".data", ".bss"]
        text = report.sections[0]
        assert text.address == 0x08000000
        assert text.size == 0x1234
        assert text.line == 12
        assert report.total_section_size == 0x1234 + 0x100 + 0x200

    def test_input_section_contributions_are_not_output_sections(self, report) -> None:
        assert ".text.main" not in {section.name for section in report.sections}

    def test_symbols(self, report) -> None:
        symbols = {symbol.name: symbol for symbol in report.symbols}
        assert set(symbols) == {
            "_stext",
            "main",
            "__etext",
            "hidden_alias",
            "_sdata",
            "counter",
            "data_end",
            "__bss_start",
            "__bss_end",
        }
        assert symbols["_stext"].address == 0x08000000
        assert symbols["_stext"].expression == "."
        assert symbols["_stext"].section == ".text"
        assert symbols["main"].section == ".text"
        assert symbols["__etext"].provides is True
        assert symbols["__etext"].expression == "."
        assert symbols["hidden_alias"].provides is True
        assert symbols["counter"].expression == "0x10"
        assert symbols["counter"].section == ".data"
        assert symbols["__bss_end"].section == ".bss"

    def test_noise_is_skipped_not_fatal(self, report) -> None:
        # LOAD, contributions, the location counter and free text are ignored;
        # everything around them still parsed.
        assert ".text" in {section.name for section in report.sections}
        assert "__bss_end" in {symbol.name for symbol in report.symbols}

    def test_top_symbols(self, report) -> None:
        assert [symbol.name for symbol in report.top_symbols][:2] == ["_stext", "main"]


class TestSymbolSizes:
    def test_a_size_column_is_kept_and_ranks_the_symbol(self) -> None:
        report = parse_map(
            "Linker script and memory map\n"
            ".text 0x08000000 0x100\n"
            "                0x08000000                0x8 sized_symbol\n"
            "                0x08000008                plain_symbol\n"
        )
        sized = next(symbol for symbol in report.symbols if symbol.name == "sized_symbol")
        assert sized.size == 8
        assert sized.section == ".text"
        assert report.top_symbols[0].name == "sized_symbol"

    def test_an_object_file_contribution_is_not_a_symbol(self) -> None:
        report = parse_map(
            "Linker script and memory map\n"
            ".text 0x08000000 0x100\n"
            "                0x08000000                0x8 build/main.o\n"
        )
        assert report.symbols == ()


class TestRejections:
    def test_unrecognised_text_names_the_first_line(self) -> None:
        with pytest.raises(MapError, match="第 1 行") as raised:
            parse_map("hello\nworld\n")
        assert raised.value.line == 1
        assert "无法识别" in str(raised.value)

    def test_an_empty_file(self) -> None:
        with pytest.raises(MapError, match="空"):
            parse_map("\n\n")

    def test_a_binary_file(self) -> None:
        with pytest.raises(MapError, match="NUL"):
            parse_map(b"\x7fELF\x00\x01\x02")

    def test_a_map_with_only_a_memory_configuration_is_accepted(self) -> None:
        report = parse_map(
            "Memory Configuration\n\n"
            "Name Origin Length Attributes\n"
            "FLASH 0x08000000 0x1000 xr\n"
        )
        assert len(report.regions) == 1
        assert report.sections == ()
        assert report.symbols == ()


class TestFormats:
    def test_bytes_are_decoded(self) -> None:
        report = parse_map(MAP_TEXT.encode("utf-8"))
        assert len(report.sections) == 3

    def test_a_utf8_bom_is_ignored(self) -> None:
        report = parse_map("\ufeff" + MAP_TEXT)
        assert len(report.regions) == 3

    def test_a_section_with_a_load_address_is_still_an_output_section(self) -> None:
        report = parse_map(
            "Linker script and memory map\n"
            ".ramfunc 0x20000000 0x20 load address 0x08005000\n"
            "                0x20000000                _ramfunc_start = .\n"
        )
        assert [section.name for section in report.sections] == [".ramfunc"]
        assert report.sections[0].address == 0x20000000
        assert report.sections[0].size == 0x20
        assert report.symbols[0].section == ".ramfunc"

    def test_decimal_origins_and_lengths(self) -> None:
        report = parse_map(
            "Memory Configuration\n\n"
            "Name Origin Length Attributes\n"
            "RAM 2048 4096 rw\n"
        )
        assert report.regions[0].origin == 2048
        assert report.regions[0].length == 4096
