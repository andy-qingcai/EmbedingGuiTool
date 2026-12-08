"""Which serial ports a PPK2 scan may open - and which it must leave alone.

``candidate_ports()`` decides what hardware gets touched by a scan: discovery
opens every candidate and writes 0x19 to it, and opening a port toggles DTR,
which resets many unrelated dev boards. These tests pin the rule that only
devices announcing themselves (Nordic descriptors / a PPK2 name) are probed.
No real port is ever opened: ``comports()`` is replaced for every test.
"""

from __future__ import annotations

import errno

import pytest
import serial
from serial.tools.list_ports_common import ListPortInfo

from egt.tools.ppk2.application.ports import GatewayError, GatewayErrorKind
from egt.tools.ppk2.infrastructure import pyserial_ports
from egt.tools.ppk2.infrastructure.pyserial_ports import (
    NORDIC_VID,
    PySerialPortFactory,
    candidate_ports,
    classify_serial_error,
    is_ppk2_candidate,
    list_serial_ports,
    other_usb_serial_ports,
)

ESPRESSIF_VID = 0x303A


def port(
    device: str,
    *,
    vid: int | str | None = None,
    pid: int | None = None,
    product: str | None = None,
    manufacturer: str | None = None,
    description: str | None = None,
) -> ListPortInfo:
    """A pyserial port record as the platform back-ends fill it."""
    info = ListPortInfo(device)
    info.vid = vid  # type: ignore[assignment]
    info.pid = pid
    info.product = product
    info.manufacturer = manufacturer
    info.description = description or product or "n/a"
    return info


def serve(monkeypatch: pytest.MonkeyPatch, ports: list[ListPortInfo]) -> None:
    monkeypatch.setattr("serial.tools.list_ports.comports", lambda *a, **k: list(ports))


# The bench as a user really has it: the PPK2 (two CDC ports, shapes recorded in
# the reference project's NOTES.md), an ESP32-style board that auto-resets on
# DTR, and the macOS system ports that must never be opened.
PPK2_COMMAND = port(
    "/dev/cu.usbmodemF4B3E4998B0F2",
    vid=NORDIC_VID,
    pid=0x00EE,
    manufacturer="Nordic Semiconductor ASA",
)
PPK2_SECOND = port(
    "/dev/cu.usbmodemF4B3E4998B0F4",
    vid=NORDIC_VID,
    pid=0x00EE,
    manufacturer="Nordic Semiconductor ASA",
)
ESP32 = port(
    "/dev/cu.usbmodem1101",
    vid=ESPRESSIF_VID,
    pid=0x1001,
    product="USB JTAG/serial debug unit",
    manufacturer="Espressif Inc",
)
DEBUG_CONSOLE = port("/dev/cu.debug-console")
BLUETOOTH = port("/dev/cu.Bluetooth-Incoming-Port")


class TestCandidateRule:
    def test_nordic_vendor_id_qualifies(self) -> None:
        assert is_ppk2_candidate(port("/dev/ttyACM0", vid=NORDIC_VID))  # Linux name

    def test_product_or_description_naming_the_ppk2_qualifies(self) -> None:
        assert is_ppk2_candidate(port("COM7", product="PPK2"))
        assert is_ppk2_candidate(port("COM7", description="ppk2 USB CDC"))

    def test_nordic_manufacturer_string_qualifies(self) -> None:
        assert is_ppk2_candidate(port("COM9", manufacturer="Nordic Semiconductor ASA"))

    def test_a_foreign_usb_serial_port_is_not_a_candidate(self) -> None:
        # Its DTR line resets the board: a scan must never open it.
        assert not is_ppk2_candidate(ESP32)

    def test_system_ports_without_a_usb_descriptor_are_not_candidates(self) -> None:
        assert not is_ppk2_candidate(DEBUG_CONSOLE)
        assert not is_ppk2_candidate(BLUETOOTH)

    def test_a_usbmodem_name_alone_does_not_qualify(self) -> None:
        # The reference implementation accepted this; a name says nothing about
        # what the device is or what opening it does.
        assert not is_ppk2_candidate(port("/dev/cu.usbmodem0001"))

    def test_a_vendor_id_that_is_not_an_integer_is_ignored(self) -> None:
        assert not is_ppk2_candidate(port("/dev/x", vid=str(NORDIC_VID)))
        assert not is_ppk2_candidate(port("/dev/x", vid=True))

    def test_vid_0_is_a_vendor_id_not_a_missing_one(self, monkeypatch: pytest.MonkeyPatch) -> None:
        unknown = port("/dev/x", vid=0, pid=0)
        serve(monkeypatch, [unknown])
        assert not is_ppk2_candidate(unknown)
        # vid 0 still means "a USB device", so it is offered for a manual choice.
        assert other_usb_serial_ports() == [("/dev/x", "n/a")]


class TestCandidatePorts:
    def test_bench_scan_opens_only_the_two_ppk2_ports(
        self, monkeypatch: pytest.MonkeyPatch
    ) -> None:
        serve(monkeypatch, [DEBUG_CONSOLE, ESP32, PPK2_SECOND, BLUETOOTH, PPK2_COMMAND])
        # Enumeration order is the OS's business; membership is ours.
        assert sorted(candidate_ports()) == sorted(
            [PPK2_COMMAND.device, PPK2_SECOND.device]
        )

    def test_other_usb_ports_are_listed_for_manual_choice_only(
        self, monkeypatch: pytest.MonkeyPatch
    ) -> None:
        serve(monkeypatch, [DEBUG_CONSOLE, ESP32, PPK2_COMMAND, BLUETOOTH])
        assert other_usb_serial_ports() == [(ESP32.device, ESP32.description)]

    def test_nothing_plugged_in(self, monkeypatch: pytest.MonkeyPatch) -> None:
        serve(monkeypatch, [])
        assert candidate_ports() == [] and other_usb_serial_ports() == []

    def test_entries_without_a_device_name_are_skipped(
        self, monkeypatch: pytest.MonkeyPatch
    ) -> None:
        serve(monkeypatch, [port("", vid=NORDIC_VID), port("", vid=ESPRESSIF_VID), PPK2_COMMAND])
        assert candidate_ports() == [PPK2_COMMAND.device]
        assert other_usb_serial_ports() == []

    def test_enumeration_is_done_once_per_call(self, monkeypatch: pytest.MonkeyPatch) -> None:
        calls: list[int] = []

        def comports(*_args: object) -> list[ListPortInfo]:
            calls.append(1)
            return [PPK2_COMMAND]

        monkeypatch.setattr("serial.tools.list_ports.comports", comports)
        assert list_serial_ports() == [PPK2_COMMAND]
        assert candidate_ports() == [PPK2_COMMAND.device]
        assert len(calls) == 2

    def test_an_enumeration_failure_is_not_swallowed(self, monkeypatch: pytest.MonkeyPatch) -> None:
        def comports(*_args: object) -> list[ListPortInfo]:
            raise OSError(errno.EIO, "enumeration broke")

        monkeypatch.setattr("serial.tools.list_ports.comports", comports)
        with pytest.raises(OSError, match="enumeration broke"):
            candidate_ports()  # the gateway turns this into GatewayError(IO)


class TestFactoryAndClassification:
    def test_factory_opens_with_the_conventional_baud_rate(
        self, monkeypatch: pytest.MonkeyPatch
    ) -> None:
        opened: dict[str, object] = {}

        class FakeSerial:
            def __init__(self, port: str, **kwargs: object) -> None:
                opened.update(port=port, **kwargs)

            def close(self) -> None:
                opened["closed"] = True

        monkeypatch.setattr(pyserial_ports.serial, "Serial", FakeSerial)
        handle = PySerialPortFactory()("/dev/cu.usbmodemX", 0.25)
        assert opened["port"] == "/dev/cu.usbmodemX"
        assert opened["baudrate"] == 9600 and opened["timeout"] == 0.25
        handle.close()  # type: ignore[attr-defined]
        assert opened.get("closed") is True

    def test_open_failure_is_wrapped_with_its_kind(self, monkeypatch: pytest.MonkeyPatch) -> None:
        def refused(port: str, **kwargs: object) -> None:
            raise serial.SerialException(f"[Errno {errno.EBUSY}] Resource busy")

        monkeypatch.setattr(pyserial_ports.serial, "Serial", refused)
        with pytest.raises(GatewayError) as raised:
            PySerialPortFactory()("/dev/cu.usbmodemX", 0.2)
        assert raised.value.kind is GatewayErrorKind.OPEN_FAILED
        assert "/dev/cu.usbmodemX" in str(raised.value)
        assert isinstance(raised.value.__cause__, serial.SerialException)

    def test_classification(self) -> None:
        assert classify_serial_error(OSError(errno.ENODEV, "gone")).value == "device_lost"
        assert classify_serial_error(OSError(errno.EACCES, "no")).value == "open_failed"
        assert classify_serial_error(RuntimeError("[Errno 16] busy")).value == "open_failed"
        assert classify_serial_error(RuntimeError("device disconnected")).value == "device_lost"
        assert classify_serial_error(ValueError("odd")).value == "io"
