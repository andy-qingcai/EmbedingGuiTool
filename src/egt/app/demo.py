"""No-hardware demo: three simulated endpoints opened side by side.

``egt --demo`` (implies the mock backends) activates the serial tool, opens one
session per simulated device - each in a different display format - and types a
line into the echo device. It does only what a user could click: the serial
tool's public module API and the ``SerialToolApi`` facade. Nothing here touches
transports or widgets directly.
"""

from __future__ import annotations

import logging
from dataclasses import dataclass

from PyQt6.QtCore import QTimer

from egt.app.bootstrap import SERIAL_TOOL_ID, AppServices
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
