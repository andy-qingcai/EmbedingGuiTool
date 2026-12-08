"""Composition-root tests: the object graph is wired the way the docs promise.

These run the real service, real adapters and real files - without Qt and
without hardware - and drive a session end to end: ingest -> process -> capture.
"""

from __future__ import annotations

import json
import time
from collections.abc import Callable
from pathlib import Path

import pytest

from egt.app.bootstrap import AppServices, build_services
from egt.platform.application.settings import SettingsError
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
    services.serial_api.shutdown()


def test_mock_mode_lists_only_virtual_ports(services: AppServices) -> None:
    ports = services.serial_api.list_ports()
    assert ports, "mock mode must offer the simulated devices"
    assert all(port.kind is PortKind.VIRTUAL for port in ports)
    assert {port.device for port in ports} >= {"sim://sensor", "sim://echo", "sim://binary"}


def test_production_mode_also_offers_virtual_ports(tmp_path: Path) -> None:
    """Without hardware the user can still try the tool: virtual endpoints stay listed."""
    services = build_services(mock=False, workspace_dir=tmp_path, config_dir=tmp_path / "config")
    ports = services.serial_api.list_ports()
    assert "sim://sensor" in {port.device for port in ports}
    services.serial_api.shutdown()


def test_registry_holds_the_builtin_and_the_discovered_tool(services: AppServices) -> None:
    ids = {module.descriptor.id for module in services.registry.all()}
    assert {"serial", "crc"} <= ids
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
