"""SerialConfig tests: the always-valid value object behind every session."""

from __future__ import annotations

import pytest

from egt.tools.serial.domain.config import (
    BAUDRATE_PRESETS,
    DEFAULT_ENCODINGS,
    FlowControl,
    Parity,
    SerialConfig,
)
from egt.tools.serial.domain.errors import ConfigError


class TestDefaultsAndNormalisation:
    def test_defaults(self) -> None:
        config = SerialConfig(endpoint="COM3")
        assert (config.baudrate, config.bytesize, config.stopbits) == (115200, 8, 1.0)
        assert config.parity is Parity.NONE
        assert config.flow_control is FlowControl.NONE
        assert (config.encoding, config.label) == ("utf-8", None)

    def test_raw_values_are_normalised(self) -> None:
        config = SerialConfig(
            endpoint="  /dev/cu.usbserial-1 ",
            parity="e",
            stopbits=2,
            flow_control="xon_xoff",
            encoding="UTF8",
            label="  调试口  ",
        )
        assert config.endpoint == "/dev/cu.usbserial-1"
        assert config.parity is Parity.EVEN
        assert config.stopbits == 2.0
        assert config.flow_control is FlowControl.XON_XOFF
        assert config.encoding == "utf8"
        assert config.label == "调试口"

    def test_blank_label_means_no_label(self) -> None:
        assert SerialConfig(endpoint="COM3", label="   ").label is None

    def test_is_immutable(self) -> None:
        config = SerialConfig(endpoint="COM3")
        with pytest.raises(AttributeError):
            config.baudrate = 9600  # type: ignore[misc]


class TestEndpoint:
    @pytest.mark.parametrize(
        ("endpoint", "scheme", "virtual"),
        [
            ("COM3", None, False),
            ("COM10", None, False),
            ("/dev/cu.usbserial-1420", None, False),
            ("loop://", "loop", True),
            ("PAIR://lab#a", "pair", True),
            ("sim://sensor", "sim", True),
            ("socket://127.0.0.1:9000", "socket", True),
            ("C:/not-a-scheme", None, False),  # a drive letter is not a URL scheme
        ],
    )
    def test_scheme_detection(self, endpoint: str, scheme: str | None, virtual: bool) -> None:
        config = SerialConfig(endpoint=endpoint)
        assert config.scheme == scheme
        assert config.is_virtual is virtual

    def test_display_name_prefers_the_label(self) -> None:
        assert SerialConfig(endpoint="COM3", label="板子").display_name == "板子"
        assert SerialConfig(endpoint="COM3").display_name == "COM3"

    @pytest.mark.parametrize(
        ("params", "text"),
        [
            ({}, "115200 8N1"),
            ({"baudrate": 9600, "parity": "E"}, "9600 8E1"),
            ({"stopbits": 1.5}, "115200 8N1.5"),
            ({"bytesize": 7, "parity": "O", "stopbits": 2}, "115200 7O2"),
        ],
    )
    def test_describe(self, params: dict, text: str) -> None:
        assert SerialConfig(endpoint="COM3", **params).describe() == text


class TestValidation:
    @pytest.mark.parametrize(
        ("field", "value"),
        [
            ("endpoint", "   "),
            ("baudrate", 0),
            ("baudrate", -1),
            ("baudrate", 115200.0),
            ("baudrate", True),
            ("bytesize", 9),
            ("parity", "X"),
            ("stopbits", 3),
            ("stopbits", "one"),
            ("flow_control", "maybe"),
            ("encoding", "no-such-codec"),
            ("read_timeout", 0),
            ("write_timeout", -1),
            ("write_timeout", "5"),
        ],
    )
    def test_invalid_values_are_rejected_at_construction(self, field: str, value: object) -> None:
        with pytest.raises(ConfigError):
            SerialConfig(**{"endpoint": "COM3", field: value})

    @pytest.mark.parametrize(
        ("parity", "flow", "expected_parity", "expected_flow"),
        [
            ("n", "NONE", Parity.NONE, FlowControl.NONE),
            ("Even", "rts-cts", Parity.EVEN, FlowControl.RTS_CTS),
            ("MARK", "dsr dtr", Parity.MARK, FlowControl.DSR_DTR),
            (Parity.ODD, FlowControl.XON_XOFF, Parity.ODD, FlowControl.XON_XOFF),
        ],
    )
    def test_enums_accept_symbols_names_and_instances(
        self, parity: object, flow: object, expected_parity: Parity, expected_flow: FlowControl
    ) -> None:
        config = SerialConfig(endpoint="COM3", parity=parity, flow_control=flow)
        assert (config.parity, config.flow_control) == (expected_parity, expected_flow)

    def test_every_preset_and_encoding_is_accepted(self) -> None:
        for baud in BAUDRATE_PRESETS:
            assert SerialConfig(endpoint="COM3", baudrate=baud).baudrate == baud
        for encoding in DEFAULT_ENCODINGS:
            assert SerialConfig(endpoint="COM3", encoding=encoding).encoding == encoding
