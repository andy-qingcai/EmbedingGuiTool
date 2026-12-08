"""The self-check scripts keep their promise: no real port opens unless asked.

``scripts/probe_device.py`` and ``scripts/probe_ppk2.py`` are meant to run on a
bench that holds other boards too, and opening a serial port toggles its DTR
lines - enough to reset an Arduino or an ESP32. Both scripts therefore promise
that their default path opens nothing (enumeration reads USB descriptors only)
and that only a port the user named is opened: by ``--port`` (both scripts) or
by ``--discover`` (PPK2 only - it probes every Nordic-looking candidate).

The scripts are loaded from ``scripts/`` and run against stubs: every physical
port is recorded and answered with a fake, and the host's ``comports()`` is
never called. The checks that need no hardware (virtual endpoints, the mock
PPK2, the npz round trip) are silenced here - they have their own tests, and
in these tests they would only add polling time to every run of ``main``.
"""

from __future__ import annotations

import importlib.util
import json
import re
from collections.abc import Callable
from pathlib import Path
from types import ModuleType

import pytest
from serial.tools.list_ports_common import ListPortInfo

from egt.tools.ppk2.infrastructure.mock_device import MockPortFactory, MockSerialPort
from egt.tools.serial.domain.config import SerialConfig
from egt.tools.serial.infrastructure.port_scanner import PySerialPortScanner

_SCRIPTS = Path(__file__).resolve().parents[2] / "scripts"

#: Looks like a physical port and exists on no host; it is never opened for real.
PHYSICAL = "/dev/cu.usbmodemEGT-GUARD"
#: Two ports a scan would take for a Nordic device, and one it would leave alone.
CANDIDATE_A = "/dev/cu.usbmodemEGT-CAND-A"
CANDIDATE_B = "/dev/cu.usbmodemEGT-CAND-B"
UNRELATED = "/dev/cu.usbserial-EGT-OTHER"


def _load_script(name: str) -> ModuleType:
    spec = importlib.util.spec_from_file_location(
        f"egt_scripts_{name}", _SCRIPTS / f"{name}.py"
    )
    assert spec is not None and spec.loader is not None
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def _silence(script: ModuleType, monkeypatch: pytest.MonkeyPatch, *checks: str) -> None:
    """Turn the named hardware-free checks into no-ops (see the module docstring)."""

    def check(report: object) -> None:
        return None

    for name in checks:
        monkeypatch.setattr(script, name, check)


def _report_line(out: str, status: str, name: str) -> bool:
    """Whether the printed report has the ``status`` row for the check ``name``."""
    return re.search(rf"^{status}\s+{re.escape(name)}\s{{2}}", out, re.MULTILINE) is not None


# ---- scripts/probe_device.py -------------------------------------------------------


class _StubTransport:
    """Stands in for a physical port: nothing reaches any hardware."""

    def __init__(self, fail_open: bool) -> None:
        self._fail_open = fail_open

    def open(self) -> None:
        if self._fail_open:
            raise OSError(16, "Device busy")

    def read(self, timeout: float, max_bytes: int = 65536) -> bytes:
        return b""

    def write(self, data: bytes) -> int:
        return len(data)

    def close(self) -> None:
        pass


class _RecordingTransportFactory:
    """Stands where the script uses ``PySerialTransportFactory()``.

    The hardware-free checks are silenced, so every ``create`` call in these
    tests asks for a physical port: the endpoint is recorded and answered with
    a stub instead of being opened. A broken promise therefore shows up as a
    failed assertion here and never as an opened device on the test host.
    """

    def __init__(self) -> None:
        self.opened: list[str] = []
        self.fail_open = False

    def create(self, config: SerialConfig) -> object:
        self.opened.append(config.endpoint)
        return _StubTransport(self.fail_open)


@pytest.fixture
def device_probe(monkeypatch):
    """The device script with its port list, and every physical open, under test control."""
    script = _load_script("probe_device")
    _silence(script, monkeypatch, "check_loop", "check_pair", "check_sim", "check_pty")
    factory = _RecordingTransportFactory()
    monkeypatch.setattr(script, "PySerialTransportFactory", lambda: factory)
    monkeypatch.setattr(
        script,
        "PySerialPortScanner",
        lambda: PySerialPortScanner(enumerate_fn=lambda: [ListPortInfo(PHYSICAL)]),
    )
    return script, factory


class TestDeviceProbe:
    def test_the_default_run_opens_no_physical_port(self, device_probe, capsys):
        script, factory = device_probe

        assert script.main([]) == 0
        out = capsys.readouterr().out

        assert factory.opened == []
        assert _report_line(out, "SKIP", "真机端口")

    def test_a_named_port_is_the_only_port_opened(self, device_probe, capsys):
        script, factory = device_probe

        assert script.main(["--port", PHYSICAL]) == 0
        out = capsys.readouterr().out

        assert factory.opened == [PHYSICAL]
        assert _report_line(out, "PASS", f"真机 {PHYSICAL}")

    def test_a_named_port_that_cannot_be_opened_fails_the_run(self, device_probe, capsys):
        script, factory = device_probe
        factory.fail_open = True

        assert script.main(["--port", PHYSICAL]) == 1
        assert _report_line(capsys.readouterr().out, "FAIL", f"真机 {PHYSICAL}")

    def test_the_json_report_names_the_skipped_hardware_check(self, device_probe, capsys):
        script, _ = device_probe

        assert script.main(["--json"]) == 0
        lines = capsys.readouterr().out.splitlines()
        start = next(i for i, line in enumerate(lines) if line.startswith("{"))
        report = json.loads("\n".join(lines[start:]))

        assert report["ok"] is True
        hardware = [check for check in report["checks"] if check["name"].startswith("真机")]
        assert [(check["name"], check["status"]) for check in hardware] == [("真机端口", "SKIP")]


# ---- scripts/probe_ppk2.py ---------------------------------------------------------


class _RecordingPortFactory:
    """A real ``SerialPortFactory`` that also remembers every port it was asked for."""

    def __init__(self, inner: Callable[[str, float], object]) -> None:
        self._inner = inner
        self.opened: list[str] = []

    def __call__(self, port: str, timeout: float) -> object:
        self.opened.append(port)
        return self._inner(port, timeout)


@pytest.fixture
def ppk2_probe(monkeypatch):
    """The PPK2 script over simulated ports; the host's port list is never read."""
    script = _load_script("probe_ppk2")
    _silence(script, monkeypatch, "check_mock_gateway", "check_npz_roundtrip")
    factory = _RecordingPortFactory(
        MockPortFactory(
            {
                CANDIDATE_A: MockSerialPort(CANDIDATE_A),
                CANDIDATE_B: MockSerialPort(CANDIDATE_B),
                UNRELATED: MockSerialPort(UNRELATED),
            }
        )
    )
    monkeypatch.setattr(script, "PySerialPortFactory", lambda: factory)
    monkeypatch.setattr(script, "candidate_ports", lambda: [CANDIDATE_A, CANDIDATE_B])
    monkeypatch.setattr(script, "other_usb_serial_ports", lambda: [(UNRELATED, "other board")])
    return script, factory


class TestPpk2Probe:
    def test_the_default_run_opens_no_physical_port(self, ppk2_probe, capsys):
        script, factory = ppk2_probe

        assert script.main([]) == 0
        out = capsys.readouterr().out

        assert factory.opened == []
        assert _report_line(out, "SKIP", "真实设备发现")
        assert CANDIDATE_A in out and CANDIDATE_B in out  # candidates are listed, not opened

    def test_asking_to_connect_without_a_port_opens_nothing(self, ppk2_probe, capsys):
        script, factory = ppk2_probe

        assert script.main(["--connect"]) == 0

        assert factory.opened == []
        assert _report_line(capsys.readouterr().out, "SKIP", "真实设备连接")

    def test_discover_probes_the_candidates_and_nothing_else(self, ppk2_probe, capsys):
        script, factory = ppk2_probe

        assert script.main(["--discover"]) == 0
        out = capsys.readouterr().out

        assert factory.opened == [CANDIDATE_A, CANDIDATE_B]
        assert _report_line(out, "PASS", "真实设备发现")

    def test_a_named_port_is_the_only_port_opened(self, ppk2_probe, capsys):
        script, factory = ppk2_probe

        assert script.main(["--port", UNRELATED, "--connect"]) == 0

        assert factory.opened == [UNRELATED]
        assert _report_line(capsys.readouterr().out, "PASS", f"连接 {UNRELATED}")

    def test_connect_after_discover_uses_what_discovery_found(self, ppk2_probe):
        script, factory = ppk2_probe

        assert script.main(["--discover", "--connect"]) == 0

        assert factory.opened == [CANDIDATE_A, CANDIDATE_B, CANDIDATE_A]
