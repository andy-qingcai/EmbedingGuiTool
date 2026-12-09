"""No-hardware demo: four simulated endpoints side by side, a power trace and a heatmap.

``egt --demo`` (implies the mock backends) activates the serial tool, opens one
session per simulated device - each in a different display format - and types a
line into the echo device; it also activates the PPK2 tool and starts a
measurement on the simulated probe, shows the sensor session as curves in
the plot tool, and opens the simulated matrix device in the heatmap tool. It
does only what a user could click: the tools' public module API and the
``SerialToolApi`` / ``Ppk2Api`` / ``PlotApi`` / ``HeatmapApi`` facades. Nothing
here touches transports or widgets directly.
"""

from __future__ import annotations

import logging
import threading
import time
from collections.abc import Callable
from dataclasses import dataclass

from PyQt6.QtCore import QObject, QTimer, pyqtSignal

from egt.app.bootstrap import (
    HEATMAP_TOOL_ID,
    PLOT_TOOL_ID,
    PPK2_TOOL_ID,
    SERIAL_TOOL_ID,
    AppServices,
)
from egt.tools.heatmap.domain.spec import FrameSpec
from egt.tools.heatmap.presentation.module import HeatmapToolModule
from egt.tools.plot.presentation.module import PlotToolModule
from egt.tools.ppk2.application.dtos import ProbeInfo, ProbeState
from egt.tools.ppk2.domain.model import MeasurementMode
from egt.tools.serial.application.facade import SerialToolApi
from egt.tools.serial.domain.config import SerialConfig
from egt.tools.serial.domain.errors import EgtError
from egt.tools.serial.domain.stream import FramingMode
from egt.tools.serial.presentation.formatters import DisplayMode
from egt.tools.serial.presentation.module import SerialToolModule

_LOG = logging.getLogger(__name__)

#: Sessions open asynchronously. Per-session options and the greeting line are
#: applied this many milliseconds later, once the simulated devices stream.
DEMO_SETTLE_MS = 600


@dataclass(frozen=True, slots=True)
class DemoSession:
    """One session of the demo."""

    endpoint: str
    label: str
    display: DisplayMode
    framing: FramingMode = FramingMode.LINE


DEMO_SESSIONS: tuple[DemoSession, ...] = (
    DemoSession("sim://sensor", "传感器（模拟）", DisplayMode.TEXT),
    DemoSession("sim://binary", "二进制帧（模拟）", DisplayMode.HEX, FramingMode.CHUNK),
    DemoSession("sim://echo", "回显设备（模拟）", DisplayMode.MIXED),
)

DEMO_ECHO_ENDPOINT = "sim://echo"
DEMO_GREETING = "EGT demo: 你好，回显设备\r\n"
#: The session the plot tool draws in the demo (``T=..,H=..,N=..`` lines).
DEMO_PLOT_ENDPOINT = "sim://sensor"
#: The device the heatmap tool opens in the demo, and its frame format:
#: ``AA 55 | seq u8 | 24 rows x 32 cols uint8 | xor u8``.
DEMO_MATRIX_ENDPOINT = "sim://matrix"
DEMO_MATRIX_SPEC = FrameSpec(header_hex="AA 55", rows=24, cols=32, cell_offset=1, frame_length=772)


def _apply_demo_options(
    api: SerialToolApi, opened: list[tuple[str, DemoSession]], greeting: str
) -> None:
    """Choose the framing per session and type the greeting into the echo device."""
    for session_id, demo in opened:
        try:
            api.set_framing(session_id, demo.framing)
            if demo.endpoint == DEMO_ECHO_ENDPOINT:
                api.send(session_id, greeting.encode("utf-8"))
        except EgtError as exc:  # closed meanwhile, or not open yet: nothing to demo
            _LOG.info("演示步骤跳过（%s）：%s", session_id, exc)


def open_demo_sessions(
    window,
    services: AppServices,
    *,
    settle_ms: int = DEMO_SETTLE_MS,
    greeting: str = DEMO_GREETING,
) -> tuple[str, ...]:
    """Activate the serial tool and open the demo sessions; returns their ids.

    ``settle_ms=0`` applies the per-session options at once (tests); otherwise
    they follow once the sessions had time to open. Only sessions the facade
    accepted are returned.
    """
    tool = services.registry.get(SERIAL_TOOL_ID)
    if not isinstance(tool, SerialToolModule):
        _LOG.warning("串口工具未注册，无法打开演示会话")
        return ()
    window.activate_tool(SERIAL_TOOL_ID)

    opened: list[tuple[str, DemoSession]] = []
    for demo in DEMO_SESSIONS:
        config = SerialConfig(endpoint=demo.endpoint, label=demo.label)
        session_id = tool.open_session(config, capture=True, display_mode=demo.display)
        if session_id is not None:
            opened.append((session_id, demo))

    QTimer.singleShot(
        max(0, settle_ms), lambda: _apply_demo_options(services.serial_api, opened, greeting)
    )
    return tuple(session_id for session_id, _demo in opened)


#: How long the demo waits for the (simulated) probe to answer before giving up.
POWER_DEMO_TIMEOUT_MS = 8000
POWER_DEMO_POLL_MS = 50


class _GuiHop(QObject):
    """Carries a helper thread's result to the GUI thread as a queued signal.

    ``QTimer.singleShot`` called from a plain Python thread never fires (that
    thread has no Qt event loop); a signal connected on the GUI thread does.
    """

    delivered = pyqtSignal(object)


def start_power_demo(
    window,
    services: AppServices,
    *,
    mode: MeasurementMode = MeasurementMode.AMPERE,
    timeout_ms: int = POWER_DEMO_TIMEOUT_MS,
    on_done: Callable[[bool], None] | None = None,
) -> None:
    """Activate the PPK2 tool and start a measurement on the first probe found.

    Discovery and the connect handshake are asynchronous, and discovery blocks
    for as long as the probes take to answer: it runs on a helper thread and a
    ``QTimer`` hops back to the GUI thread, so the window never freezes. The
    demo never powers the DUT (that needs the user's confirmation); it measures
    in AMPERE mode, which is a purely passive operation. ``on_done(ok)`` reports
    whether a measurement was started, on the GUI thread.
    """
    window.activate_tool(PPK2_TOOL_ID)
    state = {"settled": False}

    def finish(ok: bool) -> None:
        if state["settled"]:
            return
        state["settled"] = True
        if not ok:
            _LOG.warning("PPK2 演示未启动：没有可连接的模拟探针")
        if on_done is not None:
            on_done(ok)

    def await_connected() -> None:
        timer = QTimer(window)
        timer.setInterval(POWER_DEMO_POLL_MS)
        deadline = time.monotonic() + max(0, timeout_ms) / 1000.0

        def tick() -> None:
            snapshot = services.ppk2_api.snapshot()
            if snapshot.state is ProbeState.CONNECTED:
                timer.stop()
                try:
                    services.ppk2_api.set_mode(mode)
                    services.ppk2_api.start_measurement()
                except Exception:  # noqa: BLE001 - a demo step is never fatal
                    _LOG.exception("PPK2 演示：启动测量失败")
                    finish(False)
                else:
                    finish(True)
            elif snapshot.state is ProbeState.ERROR or time.monotonic() > deadline:
                timer.stop()
                finish(False)

        timer.timeout.connect(tick)
        timer.start()

    def discovered(devices: list[ProbeInfo]) -> None:
        if state["settled"]:
            return
        if not devices:
            finish(False)
            return
        try:
            services.ppk2_api.connect(devices[0].device)
        except Exception:  # noqa: BLE001 - a demo step is never fatal
            _LOG.exception("PPK2 演示：连接失败")
            finish(False)
            return
        await_connected()

    hop = _GuiHop(window)
    hop.delivered.connect(discovered)  # created and connected on the GUI thread

    def work() -> None:
        try:
            devices = services.ppk2_api.list_devices()
        except Exception:  # noqa: BLE001 - reported through the same hop
            _LOG.exception("PPK2 演示：枚举探针失败")
            devices = []
        hop.delivered.emit(devices)

    threading.Thread(target=work, daemon=True, name="egt-demo-ppk2").start()


def start_plot_demo(window, services: AppServices) -> bool:
    """Activate the plot tool and draw the simulated sensor session's curves.

    The session was opened by :func:`open_demo_sessions` and is looked up by
    its endpoint, so one the facade refused is simply not plotted. No port is
    opened here: the plot tool only reads a session that already exists.
    Returns whether a session was attached.
    """
    tool = services.registry.get(PLOT_TOOL_ID)
    if not isinstance(tool, PlotToolModule):
        _LOG.warning("绘图工具未注册，无法演示曲线")
        return False
    window.activate_tool(PLOT_TOOL_ID)
    sensor = next(
        (
            snapshot.session_id
            for snapshot in services.serial_api.sessions()
            if snapshot.config.endpoint == DEMO_PLOT_ENDPOINT
        ),
        None,
    )
    if sensor is None:
        _LOG.warning("演示：%s 会话未打开，绘图面板留空", DEMO_PLOT_ENDPOINT)
        return False
    try:
        services.plot_api.attach_serial(sensor)
    except Exception:  # noqa: BLE001 - a demo step is never fatal
        _LOG.exception("绘图演示：连接传感器会话失败")
        return False
    return True


def start_heatmap_demo(window, services: AppServices) -> bool:
    """Activate the heatmap tool and open the simulated matrix device in it.

    The tool opens the session itself - through the serial service, as after
    a click on "打开串口…" - so the session is the tool's own: recorded to
    disk like any other, and closed when the tool is shut down. The frame
    format is applied for this run only; what the user saved is not touched.
    Returns whether the session was opened.
    """
    tool = services.registry.get(HEATMAP_TOOL_ID)
    if not isinstance(tool, HeatmapToolModule):
        _LOG.warning("热图工具未注册，无法演示热图")
        return False
    window.activate_tool(HEATMAP_TOOL_ID)
    if HEATMAP_TOOL_ID not in window.active_tools():
        # The shell has already reported why. Opening a port for a pane that is
        # not there would leave a recorded session nobody can see or close.
        _LOG.error("热图工具激活失败，演示不打开模拟矩阵设备")
        return False
    try:
        services.heatmap_api.set_spec(DEMO_MATRIX_SPEC)
        source_id = services.heatmap_api.open_serial(DEMO_MATRIX_ENDPOINT, label="热图阵列（模拟）")
    except Exception as exc:  # noqa: BLE001 - a demo step is never fatal
        _LOG.exception("热图演示：打开模拟矩阵设备失败")
        window.report_error("热图演示：打开模拟矩阵设备失败（详见日志）", str(exc))
        return False
    return source_id is not None


#: The demo's steps, in order, and the name each is reported under. The PPK2
#: pane goes first: the serial sessions split off the newest pane in the area,
#: so every pane ends up side by side.
DEMO_STEPS = (
    ("功耗测量", start_power_demo),
    ("串口会话", open_demo_sessions),
    ("曲线", start_plot_demo),
    ("热图", start_heatmap_demo),
)


def start_demo(window, services: AppServices) -> None:
    """Run every demo step; one that raises is reported and skipped.

    The window is up by now, and the demo is a convenience: a step that fails
    must not take the application down with it, nor keep the next step from
    running. (A step that merely finds nothing to show logs that itself and
    returns.) The failure reaches the window's status bar and the log.
    """
    for what, step in DEMO_STEPS:
        try:
            step(window, services)
        except Exception:  # noqa: BLE001 - a demo step is never fatal
            _LOG.exception("演示：%s未能启动", what)
            window.report_error(f"演示未完整启动：{what}（详见日志）")
