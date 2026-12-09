"""Composition-root tests: the object graph is wired the way the docs promise.

These run the real service, real adapters and real files - without Qt and
without hardware - and drive a session end to end: ingest -> process -> capture.
"""

from __future__ import annotations

import json
import logging
import time
from collections.abc import Callable
from pathlib import Path

import numpy as np
import pytest

from egt.app.bootstrap import PPK2_TOOL_ID, AppServices, build_services
from egt.platform.application.settings import SettingsError
from egt.tools.ppk2.application.dtos import ProbeState
from egt.tools.ppk2.application.facade import SERVICE_KEY as PPK2_SERVICE_KEY
from egt.tools.ppk2.application.facade import Ppk2Api
from egt.tools.ppk2.domain.model import ConfirmationRequired, MeasurementMode
from egt.tools.serial.application.dtos import PortKind, SessionSnapshot
from egt.tools.serial.application.facade import SERVICE_KEY, SerialToolApi
from egt.tools.serial.domain.config import SerialConfig
from egt.tools.serial.domain.session import SessionState
from egt.tools.serial.domain.stream import Direction, StreamRecord


def wait_until(predicate: Callable[[], bool], timeout_s: float = 3.0) -> bool:
    """Poll ``predicate`` until true or until the deadline (short sleeps, bounded wait)."""
    deadline = time.monotonic() + timeout_s
    while time.monotonic() < deadline:
        if predicate():
            return True
        time.sleep(0.01)
    return predicate()


class Recorder:
    """Collects everything the service tells its listeners."""

    def __init__(self) -> None:
        self.records: list[StreamRecord] = []
        self.snapshots: list[SessionSnapshot] = []
        self.stats: list[SessionSnapshot] = []

    def on_records(self, session_id: str, records) -> None:
        self.records.extend(records)

    def on_session_changed(self, snapshot: SessionSnapshot) -> None:
        self.snapshots.append(snapshot)

    def on_stats(self, snapshot: SessionSnapshot) -> None:
        self.stats.append(snapshot)

    def data(self, direction: Direction) -> list[bytes]:
        return [r.data for r in self.records if r.direction == direction and r.data]


@pytest.fixture()
def services(tmp_path: Path) -> AppServices:
    return build_services(mock=True, workspace_dir=tmp_path, config_dir=tmp_path / "config")


@pytest.fixture()
def recorder(services: AppServices):
    rec = Recorder()
    off = services.serial_api.subscribe(rec)
    yield rec
    off()
    services.shutdown()


def test_mock_mode_lists_only_virtual_ports(services: AppServices) -> None:
    ports = services.serial_api.list_ports()
    assert ports, "mock mode must offer the simulated devices"
    assert all(port.kind is PortKind.VIRTUAL for port in ports)
    assert {port.device for port in ports} >= {
        "sim://sensor",
        "sim://echo",
        "sim://binary",
        "sim://matrix",
    }


def test_production_mode_also_offers_virtual_ports(tmp_path: Path, monkeypatch) -> None:
    """Without hardware the user can still try the tool: virtual endpoints stay listed.

    The hardware scan runs through the composite scanner, so it is stubbed:
    tests never enumerate the host's real ports (AGENTS "测试纪律").
    """
    from serial.tools import list_ports as serial_ports

    scanned: list[int] = []
    monkeypatch.setattr(serial_ports, "comports", lambda: scanned.append(1) or [])
    services = build_services(mock=False, workspace_dir=tmp_path, config_dir=tmp_path / "config")
    try:
        ports = services.serial_api.list_ports()
        assert scanned == [1]  # the hardware scanner ran, through the stub
        assert "sim://sensor" in {port.device for port in ports}
    finally:
        services.shutdown()


def test_registry_holds_the_builtin_and_the_discovered_tool(services: AppServices) -> None:
    ids = {module.descriptor.id for module in services.registry.all()}
    assert {
        "serial",
        "ppk2",
        "plot",
        "heatmap",
        "socket",
        "firmware",
        "rtt",
        "hci",
        "crc",
    } <= ids
    assert services.discovery_issues == ()


def test_serial_api_is_published_for_other_tools(services: AppServices) -> None:
    assert services.services[SERVICE_KEY] is services.serial_api
    assert isinstance(services.serial_api, SerialToolApi)


def test_capture_is_on_by_default_and_settings_stay_in_the_config_dir(
    services: AppServices, tmp_path: Path
) -> None:
    assert services.settings.get("serial.auto_capture") is True
    assert services.workspace_dir == tmp_path
    assert not (tmp_path / "config" / "settings.json").exists()
    services.settings.set("serial.last_baudrate", 9600)
    stored = json.loads((tmp_path / "config" / "settings.json").read_text(encoding="utf-8"))
    assert stored["serial.last_baudrate"] == 9600


def test_auto_capture_setting_reaches_the_serial_tool(tmp_path: Path) -> None:
    config = tmp_path / "config"
    config.mkdir()
    (config / "settings.json").write_text('{"serial.auto_capture": false}', encoding="utf-8")
    services = build_services(mock=True, workspace_dir=tmp_path, config_dir=config)
    try:
        module = services.registry.get("serial")
        assert module is not None and module._auto_capture is False  # noqa: SLF001
    finally:
        services.shutdown()


def test_corrupt_settings_fail_startup_visibly(tmp_path: Path) -> None:
    config = tmp_path / "config"
    config.mkdir()
    (config / "settings.json").write_text("{ broken", encoding="utf-8")
    with pytest.raises(SettingsError, match="cannot read"):
        build_services(mock=True, workspace_dir=tmp_path, config_dir=config)


def test_sim_session_end_to_end_with_capture(
    services: AppServices, recorder: Recorder, tmp_path: Path
) -> None:
    """Real service + real sim adapter + real files, no Qt: ingest -> process -> capture."""
    sid = services.serial_api.open_session(SerialConfig(endpoint="sim://echo"), capture=True)

    assert wait_until(
        lambda: (s := services.serial_api.session(sid)) is not None and s.state is SessionState.OPEN
    )
    assert services.serial_api.send(sid, b"ping\n") == 5
    assert wait_until(lambda: b"ping\n" in recorder.data(Direction.RX))
    assert b"ping\n" in recorder.data(Direction.TX)

    snapshot = services.serial_api.session(sid)
    assert snapshot is not None and snapshot.capture is not None
    assert snapshot.capture.raw_path.exists() and snapshot.capture.text_path.exists()
    assert snapshot.capture.raw_path.parent.parent == tmp_path / "sessions"
    assert snapshot.capture.raw_path.parent.name.startswith("serial_")
    # statistics are published on a throttled schedule, so wait for them
    assert wait_until(lambda: services.serial_api.session(sid).stats.tx_bytes == 5)

    services.serial_api.close_session(sid)
    assert wait_until(lambda: services.serial_api.session(sid) is None)
    # Every publication, in order. OPEN is published twice on purpose: the capture
    # is attached on the worker right after the transport opens, and "capture
    # changed" is a publication of its own; the CLOSED snapshot no longer carries it.
    assert [(snap.state, snap.capture is not None) for snap in recorder.snapshots] == [
        (SessionState.OPENING, False),
        (SessionState.OPEN, False),
        (SessionState.OPEN, True),
        (SessionState.CLOSING, True),
        (SessionState.CLOSED, False),
    ]


def test_shutdown_stops_every_service_in_order_whatever_one_of_them_does(
    tmp_path: Path, monkeypatch, caplog
) -> None:
    """The plot and heatmap tools read the serial one, so they stop first; the probe comes last.

    A service whose stopping raises must not keep the next one running: this
    is what ``aboutToQuit`` calls, and nothing would stop them afterwards.
    """
    services = build_services(mock=True, workspace_dir=tmp_path, config_dir=tmp_path / "cfg")
    services.serial_api.open_session(SerialConfig(endpoint="sim://sensor"))
    stopped: list[str] = []

    def watch(name: str, api, *, raises: bool) -> None:  # noqa: ANN001 - any of the services
        original = api.shutdown

        def shutdown(*args, **kwargs) -> None:
            stopped.append(name)
            original(*args, **kwargs)  # it does its work first...
            if raises:
                raise RuntimeError(f"{name} cannot be stopped cleanly")  # ...and then reports

        monkeypatch.setattr(api, "shutdown", shutdown)

    watch("plot", services.plot_api, raises=True)
    watch("heatmap", services.heatmap_api, raises=False)
    watch("serial", services.serial_api, raises=False)
    watch("ppk2", services.ppk2_api, raises=False)
    with caplog.at_level(logging.ERROR):
        services.shutdown()  # nothing escapes: it runs inside a Qt slot in the application
    assert stopped == ["plot", "heatmap", "serial", "ppk2"]
    assert "停止绘图服务失败" in caplog.text
    assert services.serial_api.sessions() == []  # stopped all the same


def test_shutdown_closes_every_session(services: AppServices) -> None:
    ids = [
        services.serial_api.open_session(SerialConfig(endpoint=f"sim://{name}"), capture=False)
        for name in ("sensor", "echo", "binary")
    ]
    assert len(services.serial_api.sessions()) == 3
    services.serial_api.shutdown()
    assert services.serial_api.sessions() == []
    services.serial_api.shutdown()  # idempotent
    assert services.serial_api.session(ids[0]) is None


class TestPpk2Wiring:
    """The PPK2 context as the composition root builds it: real service, real
    gateway, real npz files - only the probe is the byte-level mock."""

    def test_api_is_published_and_the_tool_is_registered(self, services: AppServices) -> None:
        assert services.services[PPK2_SERVICE_KEY] is services.ppk2_api
        assert isinstance(services.ppk2_api, Ppk2Api)
        assert PPK2_TOOL_ID in {module.descriptor.id for module in services.registry.all()}

    def test_mock_mode_finds_the_simulated_probe_and_only_the_command_port(
        self, services: AppServices
    ) -> None:
        # The second port stays silent, exactly like a real PPK2's second usbmodem port.
        assert [info.device for info in services.ppk2_api.list_devices()] == ["MOCK-PPK2-A"]

    def test_powering_the_dut_needs_confirmation_even_on_the_mock(self, services: AppServices):
        services.ppk2_api.connect("MOCK-PPK2-A")
        assert wait_until(lambda: services.ppk2_api.snapshot().state is ProbeState.CONNECTED)
        with pytest.raises(ConfirmationRequired):
            services.ppk2_api.set_dut_power(True)
        assert services.ppk2_api.snapshot().dut_power is False  # nothing was sent

    def test_a_measurement_lands_as_npz_under_the_workspace(
        self, services: AppServices, tmp_path: Path
    ) -> None:
        services.ppk2_api.connect("MOCK-PPK2-A")
        assert wait_until(lambda: services.ppk2_api.snapshot().state is ProbeState.CONNECTED)
        services.ppk2_api.set_mode(MeasurementMode.AMPERE)
        services.ppk2_api.start_measurement()
        assert wait_until(lambda: services.ppk2_api.snapshot().stats.n_samples >= 5000)
        services.ppk2_api.stop_measurement()
        assert wait_until(lambda: services.ppk2_api.snapshot().capture_path is not None)

        snapshot = services.ppk2_api.snapshot()
        path = snapshot.capture_path
        assert path is not None and path.exists()
        assert path.parent.parent == tmp_path / "sessions"
        assert path.parent.name.startswith("ppk2_")
        with np.load(path) as data:
            assert set(data.files) == {"meta", "current_ua", "logic"}  # ppk2_mcp's layout
            assert len(data["current_ua"]) == len(data["logic"]) == snapshot.stats.n_samples
            assert data["current_ua"].dtype == np.float32
            meta = json.loads(str(data["meta"]))
        assert meta["n_samples"] == snapshot.stats.n_samples > 0
        assert meta["mode"] == "AMPERE"  # the enum name, exactly as ppk2_mcp writes it
        assert meta["duration_s"] == pytest.approx(meta["n_samples"] / 100_000.0, abs=1e-5)

    def test_production_wiring_builds_without_touching_a_port(self, tmp_path: Path) -> None:
        """No enumeration here on purpose: with a real PPK2 on the bench that
        would open it, and tests never open real ports."""
        services = build_services(mock=False, workspace_dir=tmp_path, config_dir=tmp_path / "cfg")
        assert services.ppk2_api.snapshot().state is ProbeState.DISCONNECTED
        services.shutdown()

