"""Composition root: the only module that knows every concrete class.

Nothing imports ``egt.app``; it imports everything (enforced by
``tests/architecture``). Building the object graph here keeps every layer free
of construction concerns, and makes the mock backend a pure wiring decision
(``EGT_MOCK`` / ``--mock`` / ``--demo``) - everything on top of the swapped
backends is the same code a real device runs:

* serial - production: hardware + virtual port scanner, pyserial transports;
  mock: virtual endpoints only. Capture on disk either way (default on).
* PPK2 - production: ``Ppk2Gateway(PySerialPortFactory())``; mock: the same
  gateway on ``MockPortFactory.default_pair()``. Every measurement is captured
  to npz under ``<workspace>/sessions/ppk2_<timestamp>/``.
* plot - the same either way: it reads serial sessions through the serial
  tool's facade (so it opens ports only through the mock or real backends the
  serial tool was given) and files from disk.
* heatmap - the same either way, built like the plot tool: serial sessions
  through the serial tool's facade, files from disk.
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
from egt.tools.autotest.application.facade import SERVICE_KEY as AUTOTEST_SERVICE_KEY
from egt.tools.autotest.application.facade import AutotestApi
from egt.tools.autotest.application.service import AutotestService
from egt.tools.autotest.infrastructure.report_store import ReportWriter
from egt.tools.autotest.infrastructure.serial_source import SerialAutomationSource
from egt.tools.autotest.presentation.module import AutotestToolModule
from egt.tools.firmware.presentation.module import FirmwareToolModule
from egt.tools.hci.presentation.module import HciToolModule
from egt.tools.heatmap.application.facade import SERVICE_KEY as HEATMAP_SERVICE_KEY
from egt.tools.heatmap.application.facade import HeatmapApi
from egt.tools.heatmap.application.service import HeatmapService
from egt.tools.heatmap.infrastructure.file_source import FileSource as HeatmapFileSource
from egt.tools.heatmap.infrastructure.serial_source import (
    SerialFacadeSource as HeatmapSerialSource,
)
from egt.tools.heatmap.presentation.module import HeatmapToolModule
from egt.tools.plot.application.facade import SERVICE_KEY as PLOT_SERVICE_KEY
from egt.tools.plot.application.facade import PlotApi
from egt.tools.plot.application.service import PlotService
from egt.tools.plot.infrastructure.file_source import FileSource
from egt.tools.plot.infrastructure.serial_source import SerialFacadeSource
from egt.tools.plot.presentation.module import PlotToolModule
from egt.tools.ppk2.application.facade import SERVICE_KEY as PPK2_SERVICE_KEY
from egt.tools.ppk2.application.facade import Ppk2Api
from egt.tools.ppk2.application.ports import ProbeGateway
from egt.tools.ppk2.application.service import Ppk2Service
from egt.tools.ppk2.infrastructure.gateway import Ppk2Gateway
from egt.tools.ppk2.infrastructure.mock_device import MockPortFactory, mock_candidate_ports
from egt.tools.ppk2.infrastructure.npz_capture import NpzCaptureRepository
from egt.tools.ppk2.infrastructure.pyserial_ports import PySerialPortFactory
from egt.tools.ppk2.presentation.module import Ppk2ToolModule
from egt.tools.rtt.presentation.module import RttToolModule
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
from egt.tools.socket.presentation.module import SocketToolModule

_LOG = logging.getLogger(__name__)

ENV_MOCK = "EGT_MOCK"
ENV_CONFIG_DIR = "EGT_CONFIG_DIR"
ENV_LOG_LEVEL = "EGT_LOG_LEVEL"
ENV_OPEN = "EGT_OPEN"
ENV_DEMO = "EGT_DEMO"
ENV_EXIT_AFTER_MS = "EGT_EXIT_AFTER_MS"
ENTRY_POINT_GROUP = "egt.tools"
SERIAL_TOOL_ID = "serial"
PPK2_TOOL_ID = "ppk2"
PLOT_TOOL_ID = "plot"
HEATMAP_TOOL_ID = "heatmap"
AUTOTEST_TOOL_ID = "autotest"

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


#: The services of :class:`AppServices` in the order they are stopped, with the
#: name the log uses for each. The plot and heatmap tools read the serial one
#: and close a session through it, so they go first; the probe comes last.
SHUTDOWN_ORDER = (
    ("绘图", "plot_api"),
    ("热图", "heatmap_api"),
    ("产测自动化", "autotest_api"),
    ("串口", "serial_api"),
    ("功耗", "ppk2_api"),
)


@dataclass(frozen=True, slots=True)
class AppServices:
    """The fully wired object graph of one application run."""

    registry: ToolRegistry
    settings: SettingsService
    event_bus: EventBus
    serial_api: SerialToolApi
    ppk2_api: Ppk2Api
    plot_api: PlotApi
    heatmap_api: HeatmapApi
    autotest_api: AutotestApi
    workspace_dir: Path
    config_dir: Path
    services: Mapping[str, object]
    discovery_issues: tuple[DiscoveryIssue, ...]
    mock: bool

    def shutdown(self) -> None:
        """Stop every service, in dependency order, whatever the one before did.

        The plot and heatmap tools read the serial one and close a session
        through it, so they go first; the probe comes last. Each service is stopped even when
        the one before raised: a probe left measuring because another shutdown
        failed would never be told to stop. This runs on ``aboutToQuit``, where
        an exception would end the process - it is logged instead (Chinese, so
        it reaches the workbench log for as long as there is one).
        """
        for name, service in SHUTDOWN_ORDER:
            try:
                getattr(self, service).shutdown()
            except Exception:  # noqa: BLE001 - the next service must be stopped all the same
                _LOG.exception("停止%s服务失败（其余服务照常停止）", name)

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

    ppk2_gateway: ProbeGateway
    if mock:
        ppk2_gateway = Ppk2Gateway(
            MockPortFactory.default_pair(), candidates=mock_candidate_ports
        )
    else:
        ppk2_gateway = Ppk2Gateway(PySerialPortFactory())
    ppk2_api: Ppk2Api = Ppk2Service(
        ppk2_gateway, NpzCaptureRepository(workspace / "sessions", clock=clock), clock
    )

    # The plot tool opens ports only by asking the serial service, and reads
    # what it subscribes to: the same facade the serial tool publishes.
    plot_api: PlotApi = PlotService(
        serial_source=SerialFacadeSource(serial_api), file_source=FileSource(), clock=clock
    )

    # The heatmap tool is built the same way: it shares nothing with the plot
    # tool but the serial facade both read.
    heatmap_api: HeatmapApi = HeatmapService(
        serial_source=HeatmapSerialSource(serial_api),
        file_source=HeatmapFileSource(),
        clock=clock,
    )

    # The production-test tool sends and listens through the same serial
    # facade; every run writes its own report directory under sessions/.
    autotest_api: AutotestApi = AutotestService(
        SerialAutomationSource(serial_api),
        lambda: ReportWriter(workspace / "sessions"),
        clock=clock,
    )

    registry = ToolRegistry()
    # These tools need a service injected, so the composition root registers
    # them itself instead of leaving them to entry-point discovery.
    auto_capture = settings.get("serial.auto_capture", True)
    if not isinstance(auto_capture, bool):
        auto_capture = True  # a hand-edited wrong shape is taken as absent
    registry.register(SerialToolModule(serial_api, auto_capture=auto_capture))
    registry.register(Ppk2ToolModule(ppk2_api))
    registry.register(PlotToolModule(plot_api))
    registry.register(HeatmapToolModule(heatmap_api))
    registry.register(AutotestToolModule(autotest_api))
    registry.register(SocketToolModule())
    registry.register(FirmwareToolModule())
    registry.register(RttToolModule())
    registry.register(HciToolModule())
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
        ppk2_api=ppk2_api,
        plot_api=plot_api,
        heatmap_api=heatmap_api,
        autotest_api=autotest_api,
        workspace_dir=workspace,
        config_dir=config_root,
        services={
            SERVICE_KEY: serial_api,
            PPK2_SERVICE_KEY: ppk2_api,
            PLOT_SERVICE_KEY: plot_api,
            HEATMAP_SERVICE_KEY: heatmap_api,
            AUTOTEST_SERVICE_KEY: autotest_api,
        },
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
    "AUTOTEST_TOOL_ID",
    "HEATMAP_TOOL_ID",
    "PLOT_TOOL_ID",
    "PPK2_TOOL_ID",
    "SERIAL_TOOL_ID",
    "SHUTDOWN_ORDER",
    "AppServices",
    "build_services",
    "create_application",
    "log_level_from",
    "resolve_config_dir",
    "setup_logging",
]
