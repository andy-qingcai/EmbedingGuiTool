"""Composition root: the only module that knows every concrete class.

Nothing imports ``egt.app``; it imports everything (enforced by
``tests/architecture``). Building the object graph here keeps every layer free
of construction concerns, and makes the mock backend a pure wiring decision:

===========  =====================  ===========================  =====================
mode         port scanner           transports                   capture
===========  =====================  ===========================  =====================
production   hardware + virtual     sim, pair, pyserial devices  on disk (default on)
``EGT_MOCK``  virtual only           sim, pair, loop, pyserial    on disk (default on)
===========  =====================  ===========================  =====================
"""

from __future__ import annotations

import logging
import os
from collections.abc import Mapping, Sequence
from dataclasses import dataclass
from pathlib import Path

from PyQt6.QtWidgets import QApplication

from egt.platform.application.discovery import DiscoveryIssue, EntryPointDiscovery
from egt.platform.application.registry import ToolRegistry
from egt.platform.application.settings import SettingsService
from egt.platform.infrastructure.json_store import JsonFileStore
from egt.platform.presentation.shell import MainWindow
from egt.shared.clock import SystemClock
from egt.shared.events import EventBus
from egt.shared.logging_setup import setup_logging
from egt.shared.paths import resolve_workspace_dir, user_config_dir
from egt.tools.serial.application.dtos import PortInfo
from egt.tools.serial.application.facade import SERVICE_KEY, SerialToolApi
from egt.tools.serial.application.ports import PortScanError, PortScanner
from egt.tools.serial.application.session_service import SerialSessionService
from egt.tools.serial.infrastructure.capture_store import FileCaptureStore
from egt.tools.serial.infrastructure.port_scanner import PySerialPortScanner
from egt.tools.serial.infrastructure.pyserial_transport import PySerialTransportFactory
from egt.tools.serial.infrastructure.virtual import (
    CompositeTransportFactory,
    PairTransportFactory,
    SimPortScanner,
    SimTransportFactory,
)
from egt.tools.serial.presentation.module import SerialToolModule

_LOG = logging.getLogger(__name__)

ENV_MOCK = "EGT_MOCK"
ENV_CONFIG_DIR = "EGT_CONFIG_DIR"
ENV_LOG_LEVEL = "EGT_LOG_LEVEL"
ENV_OPEN = "EGT_OPEN"
ENV_DEMO = "EGT_DEMO"
ENV_EXIT_AFTER_MS = "EGT_EXIT_AFTER_MS"
ENTRY_POINT_GROUP = "egt.tools"
SERIAL_TOOL_ID = "serial"

#: Settings every install starts with (stored user values override).
DEFAULT_SETTINGS: Mapping[str, object] = {
    # Platform convention "sampling data always lands on disk": a session's raw
    # bytes and a readable log go to <workspace>/sessions/serial_<timestamp>/.
    "serial.auto_capture": True,
}

_LOG_LEVELS = {
    "debug": logging.DEBUG,
    "info": logging.INFO,
    "warning": logging.WARNING,
    "error": logging.ERROR,
}


class _CompositePortScanner:
    """Merges several scanners; a failing one is logged, never silently ignored."""

    def __init__(self, scanners: Sequence[PortScanner]) -> None:
        self._scanners = tuple(scanners)

    def list_ports(self) -> list[PortInfo]:
        ports: list[PortInfo] = []
        failures: list[Exception] = []
        for scanner in self._scanners:
            try:
                ports.extend(scanner.list_ports())
            except Exception as exc:  # noqa: BLE001 - one backend must not hide the others
                failures.append(exc)
        if failures and not ports:
            raise PortScanError("; ".join(str(failure) for failure in failures))
        for exc in failures:
            _LOG.warning("端口枚举部分失败: %s", exc)
        return ports


@dataclass(frozen=True, slots=True)
class AppServices:
    """The fully wired object graph of one application run."""

    registry: ToolRegistry
    settings: SettingsService
    event_bus: EventBus
    serial_api: SerialToolApi
    workspace_dir: Path
    config_dir: Path
    services: Mapping[str, object]
    discovery_issues: tuple[DiscoveryIssue, ...]
    mock: bool

    def create_main_window(self) -> MainWindow:
        window = MainWindow(
            self.registry,
            self.settings,
            self.event_bus,
            workspace_dir=self.workspace_dir,
            services=self.services,
        )
        window.restore_layout()  # tolerated when nothing was saved yet
        return window


def resolve_config_dir(
    explicit: Path | None = None, environ: Mapping[str, str] | None = None
) -> Path:
    """Where settings live: explicit argument > ``EGT_CONFIG_DIR`` > the per-user config dir.

    ``EGT_CONFIG_DIR`` exists so tests and demos never touch the user's real settings.
    """
    if explicit is not None:
        return explicit
    source = os.environ if environ is None else environ
    raw = source.get(ENV_CONFIG_DIR, "").strip()
    return Path(raw).expanduser() if raw else user_config_dir()


def log_level_from(value: str | None) -> int:
    return _LOG_LEVELS.get((value or "info").strip().lower(), logging.INFO)


def build_services(
    *,
    mock: bool,
    workspace_dir: Path | None = None,
    config_dir: Path | None = None,
) -> AppServices:
    """Wire the object graph. ``mock`` swaps the backends; nothing else changes."""
    workspace = workspace_dir or resolve_workspace_dir()
    config_root = resolve_config_dir(config_dir)
    clock = SystemClock()
    event_bus = EventBus()
    settings = SettingsService(
        JsonFileStore(config_root / "settings.json"), defaults=DEFAULT_SETTINGS
    )

    capture_store = FileCaptureStore(workspace / "sessions", clock=clock)
    transport_factory = CompositeTransportFactory(
        [SimTransportFactory(clock), PairTransportFactory(), PySerialTransportFactory()]
    )
    port_scanner: PortScanner
    if mock:
        port_scanner = SimPortScanner()
    else:
        port_scanner = _CompositePortScanner([PySerialPortScanner(), SimPortScanner()])
    serial_api: SerialToolApi = SerialSessionService(
        transport_factory,
        capture_store,
        clock,
        port_scanner=port_scanner,
    )

    registry = ToolRegistry()
    registry.register(SerialToolModule(serial_api))
    discovery = EntryPointDiscovery(ENTRY_POINT_GROUP).discover()
    for module in discovery.modules:
        registry.register(module)
    for issue in discovery.issues:
        _LOG.error("插件发现失败 %s: %s", issue.name, issue.message)

    return AppServices(
        registry=registry,
        settings=settings,
        event_bus=event_bus,
        serial_api=serial_api,
        workspace_dir=workspace,
        config_dir=config_root,
        services={SERVICE_KEY: serial_api},
        discovery_issues=discovery.issues,
        mock=mock,
    )


def create_application(argv: Sequence[str] | None = None) -> QApplication:
    """Return the process-wide ``QApplication``, creating it on first use."""
    return QApplication.instance() or QApplication(list(argv or [])[:1])


__all__ = [
    "DEFAULT_SETTINGS",
    "ENV_CONFIG_DIR",
    "ENV_DEMO",
    "ENV_EXIT_AFTER_MS",
    "ENV_LOG_LEVEL",
    "ENV_MOCK",
    "ENV_OPEN",
    "ENTRY_POINT_GROUP",
    "SERIAL_TOOL_ID",
    "AppServices",
    "build_services",
    "create_application",
    "log_level_from",
    "resolve_config_dir",
    "setup_logging",
]
