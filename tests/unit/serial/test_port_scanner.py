"""Unit tests for the port scanner adapter (injected fake enumeration)."""

from __future__ import annotations

import pytest
from serial.tools.list_ports_common import ListPortInfo

from egt.tools.serial.application.dtos import PortKind
from egt.tools.serial.application.ports import PortScanError
from egt.tools.serial.infrastructure.port_scanner import PySerialPortScanner, to_port_info


def make_info(device: str, **attrs: object) -> ListPortInfo:
    info = ListPortInfo(device)
    for name, value in attrs.items():
        setattr(info, name, value)
    return info


def test_mapping_maps_every_reported_field() -> None:
    info = make_info(
        "/dev/cu.usbserial-1420",
        description="USB Serial",
        hwid="USB VID:PID=0403:6001 SER=AE0 Loc=0200",
        vid=0x0403,
        pid=0x6001,
        serial_number="AE0",
        manufacturer="FTDI",
        location="0-2",
    )
    port = to_port_info(info)
    assert port.device == "/dev/cu.usbserial-1420"
    assert port.description == "USB Serial"
    assert port.hwid == "USB VID:PID=0403:6001 SER=AE0 Loc=0200"
    assert port.vid == 0x0403
    assert port.pid == 0x6001
    assert port.serial_number == "AE0"
    assert port.manufacturer == "FTDI"
    assert port.location == "0-2"
    assert port.kind is PortKind.HARDWARE


def test_mapping_keeps_macos_placeholders_as_reported() -> None:
    """macOS reports description/hwid 'n/a' and vid/pid None; we keep them verbatim."""
    info = make_info("/dev/cu.debug-console", description="n/a", hwid="n/a")
    port = to_port_info(info)
    assert port.description == "n/a"
    assert port.hwid == "n/a"
    assert port.vid is None
    assert port.pid is None
    # the DTO itself hides the placeholder for display
    assert port.display_name == "/dev/cu.debug-console"


def test_mapping_uses_list_port_info_defaults() -> None:
    """Fresh ListPortInfo already carries 'n/a' placeholders; pass them through."""
    port = to_port_info(make_info("/dev/ttyS0"))
    assert port.description == "n/a"
    assert port.hwid == "n/a"


def test_list_ports_sorted_by_device() -> None:
    infos = [
        make_info("/dev/ttyB", description="second"),
        make_info("/dev/ttyA", description="first"),
    ]
    ports = PySerialPortScanner(lambda: infos).list_ports()
    assert [port.device for port in ports] == ["/dev/ttyA", "/dev/ttyB"]


def test_list_ports_empty_result_is_not_an_error() -> None:
    assert PySerialPortScanner(lambda: []).list_ports() == []


def test_list_ports_wraps_enumeration_failure() -> None:
    class Boom(RuntimeError):
        pass

    def enumerate_fn() -> list[ListPortInfo]:
        raise Boom("backend exploded")

    with pytest.raises(PortScanError) as exc_info:
        PySerialPortScanner(enumerate_fn).list_ports()
    assert "枚举" in exc_info.value.args[0]
    assert isinstance(exc_info.value.__cause__, Boom)
