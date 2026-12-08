"""Unit tests for the CRC tool: catalogue vectors, edge cases, entry point.

The check vectors are the published values (CRC RevEng catalogue) for the
ASCII string "123456789"; CRC-32 and the CCITT models are additionally
cross-checked against the standard library's ``zlib``/``binascii``
implementations, so the model parameters are verified by two independent
sources.
"""

from __future__ import annotations

import binascii
import zlib
from importlib.metadata import entry_points

import pytest

from egt.plugins.crc.domain.crc import (
    CATALOG,
    CrcModel,
    UnknownCrcModelError,
    compute,
    format_result,
    get_model,
)
from egt.plugins.crc.module import CrcToolModule

CHECK_VECTORS = [
    # (model name, published CRC over ASCII "123456789")
    ("CRC-8", 0xF4),
    ("CRC-8/MAXIM", 0xA1),
    ("CRC-16/MODBUS", 0x4B37),
    ("CRC-16/CCITT-FALSE", 0x29B1),
    ("CRC-16/XMODEM", 0x31C3),
    ("CRC-16/X25", 0x906E),
    ("CRC-32", 0xCBF43926),
]

EMPTY_INPUT_RESULTS = [
    # CRC of zero message bits = (init adjusted for refout) ^ xorout
    ("CRC-8", 0x00),
    ("CRC-8/MAXIM", 0x00),
    ("CRC-16/MODBUS", 0xFFFF),
    ("CRC-16/CCITT-FALSE", 0xFFFF),
    ("CRC-16/XMODEM", 0x0000),
    ("CRC-16/X25", 0x0000),
    ("CRC-32", 0x00000000),
]


class TestCheckVectors:
    @pytest.mark.parametrize(("name", "expected"), CHECK_VECTORS)
    def test_published_check_value(self, name: str, expected: int) -> None:
        assert compute(get_model(name), b"123456789") == expected

    def test_crc32_matches_zlib_on_multiple_inputs(self) -> None:
        model = get_model("CRC-32")
        for data in (b"123456789", b"", bytes(range(256)) * 3):
            assert compute(model, data) == zlib.crc32(data)

    def test_ccitt_models_match_binascii_crc_hqx(self) -> None:
        data = b"123456789"
        assert compute(get_model("CRC-16/XMODEM"), data) == binascii.crc_hqx(data, 0x0000)
        assert compute(get_model("CRC-16/CCITT-FALSE"), data) == binascii.crc_hqx(data, 0xFFFF)

    def test_modbus_frame_crc_matches_well_known_value(self) -> None:
        # Classic Modbus read-holding-registers request; the tail bytes on the
        # wire are "C5 CD" (low byte first), i.e. CRC value 0xCDC5.
        frame = bytes.fromhex("01030000000A")
        assert compute(get_model("CRC-16/MODBUS"), frame) == 0xCDC5


class TestEdgeCases:
    @pytest.mark.parametrize(("name", "expected"), EMPTY_INPUT_RESULTS)
    def test_empty_input(self, name: str, expected: int) -> None:
        assert compute(get_model(name), b"") == expected

    @pytest.mark.parametrize("name", [model.name for model in CATALOG])
    @pytest.mark.parametrize("data", [b"\x00", b"\xff", b"\x00" * 64, b"\xff" * 64])
    def test_single_and_uniform_bytes_are_deterministic_and_in_range(
        self, name: str, data: bytes
    ) -> None:
        model = get_model(name)
        first = compute(model, data)
        assert first == compute(model, data)
        assert 0 <= first < (1 << model.width)


class TestCatalog:
    def test_catalog_names_are_unique_and_ordered(self) -> None:
        # The tuple order is the UI dropdown order: 8-bit first, then 16, then 32.
        assert [model.name for model in CATALOG] == [
            "CRC-8",
            "CRC-8/MAXIM",
            "CRC-16/MODBUS",
            "CRC-16/CCITT-FALSE",
            "CRC-16/XMODEM",
            "CRC-16/X25",
            "CRC-32",
        ]
        assert len({model.name for model in CATALOG}) == len(CATALOG)

    def test_required_models_are_present(self) -> None:
        names = {model.name for model in CATALOG}
        assert {
            "CRC-8",
            "CRC-8/MAXIM",
            "CRC-16/MODBUS",
            "CRC-16/CCITT-FALSE",
            "CRC-16/XMODEM",
            "CRC-16/X25",
            "CRC-32",
        } <= names

    def test_get_model_returns_catalog_member(self) -> None:
        assert get_model("CRC-16/MODBUS") in CATALOG

    def test_unknown_model_raises_with_available_names(self) -> None:
        with pytest.raises(UnknownCrcModelError, match="CRC-99") as excinfo:
            get_model("CRC-99")
        assert "CRC-16/MODBUS" in str(excinfo.value)

    def test_model_rejects_poly_out_of_width(self) -> None:
        with pytest.raises(ValueError, match="poly"):
            CrcModel(name="bad", width=8, poly=0x1FF, init=0, refin=False, refout=False, xorout=0)

    def test_model_rejects_width_below_byte_size(self) -> None:
        with pytest.raises(ValueError, match="width"):
            CrcModel(name="bad", width=4, poly=0x3, init=0, refin=False, refout=False, xorout=0)


class TestFormatResult:
    @pytest.mark.parametrize(
        ("value", "width", "expected"),
        [
            (0xF4, 8, "F4"),
            (0x4B37, 16, "4B37"),
            (0xCBF43926, 32, "CBF43926"),
            (0x1, 16, "0001"),
            (0x0, 32, "00000000"),
        ],
    )
    def test_fixed_width_uppercase_hex(self, value: int, width: int, expected: str) -> None:
        assert format_result(value, width) == expected

    def test_rejects_negative_value(self) -> None:
        with pytest.raises(ValueError, match="negative"):
            format_result(-1, 16)


class TestEntryPoint:
    def test_crc_tool_is_discoverable_and_loadable(self) -> None:
        matches = [ep for ep in entry_points(group="egt.tools") if ep.name == "crc"]
        assert len(matches) == 1
        loaded_class = matches[0].load()
        module = loaded_class()
        assert isinstance(module, CrcToolModule)
        assert module.descriptor.id == "crc"
