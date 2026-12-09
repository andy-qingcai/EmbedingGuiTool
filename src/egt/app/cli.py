"""Command-line entry point: ``python -m egt`` or the ``egt`` console script."""

from __future__ import annotations

import argparse
import logging
import os
import sys
from collections.abc import Callable, Mapping, Sequence
from pathlib import Path

from PyQt6.QtCore import QEvent, QObject, QTimer
from PyQt6.QtWidgets import QWidget

from egt import __version__
from egt.app.bootstrap import (
    ENV_DEMO,
    ENV_EXIT_AFTER_MS,
    ENV_LOG_LEVEL,
    ENV_MOCK,
    ENV_OPEN,
    AppServices,
    build_services,
    create_application,
    log_level_from,
    setup_logging,
)
from egt.app.demo import start_demo
from egt.platform.presentation.main_window import MainWindow
from egt.shared.logging_setup import default_log_file

_LOG = logging.getLogger(__name__)

EXIT_OK = 0
EXIT_STARTUP_FAILED = 2


def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(
        prog="egt",
        description=(
            "EGT 嵌入式工具箱：可插拔的跨平台嵌入式 GUI 工具集"
            "（内置：多串口调试、功耗分析 PPK2、绘图、热图、CRC 计算）。"
        ),
    )
    parser.add_argument("--version", action="version", version=f"egt {__version__}")
    parser.add_argument(
        "--mock",
        action="store_true",
        help="无硬件模式：只列出模拟设备（等价于 EGT_MOCK=1）",
    )
    parser.add_argument(
        "--demo",
        action="store_true",
        help=(
            "启动后自动打开四个模拟串口会话、开始一段模拟功耗测量、"
            "绘制传感器会话的曲线，并在热图工具里回放模拟矩阵设备"
            "（隐含 --mock），用于无硬件演示"
        ),
    )
    parser.add_argument(
        "--open",
        default="",
        metavar="TOOL[,TOOL...]",
        help="启动时激活的工具 id（如 serial,crc；等价于 EGT_OPEN）",
    )
    parser.add_argument(
        "--workspace",
        type=Path,
        default=None,
        metavar="DIR",
        help="数据落盘目录（默认为当前目录；等价于 EGT_WORKSPACE）",
    )
    parser.add_argument(
        "--log-level",
        default=None,
        choices=("debug", "info", "warning", "error"),
        help="日志级别（等价于 EGT_LOG_LEVEL，默认 info）",
    )
    return parser


def split_tool_ids(raw: str) -> tuple[str, ...]:
    return tuple(item.strip() for item in raw.split(",") if item.strip())


def exit_after_ms_from_environ(environ: Mapping[str, str] | None = None) -> int | None:
    """``EGT_EXIT_AFTER_MS``: test hook that quits the event loop after N ms."""
    source = os.environ if environ is None else environ
    raw = source.get(ENV_EXIT_AFTER_MS, "").strip()
    return int(raw) if raw.isdigit() else None


def resolve_modes(
    args: argparse.Namespace, environ: Mapping[str, str] | None = None
) -> tuple[bool, bool]:
    """``(mock, demo)`` of one launch; a flag and its environment variable mean the same.

    A demo always runs on the mock backends whichever way it was asked for
    (``--demo`` or ``EGT_DEMO=1``): on the production backends it would connect
    to a real PPK2 that happens to be attached and start measuring on it.
    """
    source = os.environ if environ is None else environ
    demo = bool(args.demo) or source.get(ENV_DEMO, "") == "1"
    mock = bool(args.mock) or demo or source.get(ENV_MOCK, "") == "1"
    return mock, demo


class QuitThroughWindow(QObject):
    """The application's quit goes through the main window's close.

    The OS's quit (Cmd+Q on macOS) and any ``QApplication.quit()`` end the event
    loop without closing the windows first, so no ``closeEvent`` would run and
    the tools would get no last word. One of them needs it: the PPK2 tool asks
    whether to cut the DUT's power, and a modal question after the loop has
    stopped would hang on exit. While the window is open, ``QEvent.Quit`` is
    answered by closing the window instead; if it accepts, the last window
    being closed asks to quit a second time, and that request passes through -
    intercepting it as well would keep the app alive forever.
    """

    def __init__(self, window: QWidget) -> None:
        super().__init__(window)
        self._window = window

    def eventFilter(self, watched: QObject, event: QEvent) -> bool:  # noqa: N802 - Qt naming
        if event.type() is QEvent.Type.Quit:
            if self._window.isVisible():
                QTimer.singleShot(0, self._window.close)
                return True  # handled for now: the window's closeEvent decides
            return False  # closed (or never shown): nothing left to ask, let it quit
        return False


def _activate_open_tools(window: MainWindow, tool_ids: Sequence[str]) -> None:
    """Activate the requested tools; one missing tool must not stop the rest.

    Success is logged at INFO so a frozen windowed build (which has no stderr)
    still leaves evidence in the log file that an entry-point plugin loaded and
    produced a pane.
    """
    for tool_id in tool_ids:
        try:
            window.activate_tool(tool_id)
        except Exception as exc:  # noqa: BLE001 - one missing tool must not stop the rest
            _LOG.error("无法激活工具 %s: %s", tool_id, exc)
            continue
        if tool_id in window.active_tools():
            _LOG.info("已激活工具 %s", tool_id)
        else:
            _LOG.error("工具 %s 激活后没有可显示的面板", tool_id)


def run(
    options: AppServices,
    *,
    open_tools: Sequence[str] = (),
    demo: bool = False,
    exit_after_ms: int | None = None,
    on_ready: Callable[[object], None] = None,
) -> int:
    """Show the main window and run the Qt event loop until the user quits.

    ``on_ready(window)`` runs once the window is shown and the requested tools
    and demo sessions are opened - before the event loop starts.
    """
    app = create_application()
    app.setApplicationName("EGT")
    app.setApplicationDisplayName("EGT 嵌入式工具箱")
    window = options.create_main_window()
    app.installEventFilter(QuitThroughWindow(window))
    # One connection: the order (the plot and heatmap tools close a session
    # they opened through the serial service, so they go first; the probe
    # comes last) and
    # the guarding of each step live in one place, AppServices.shutdown().
    # A plain function, not the bound method: PyQt keeps a weak reference to
    # the receiver of a bound method, and AppServices (a slots dataclass)
    # cannot be referred to weakly.
    def stop_everything() -> None:
        options.shutdown()

    app.aboutToQuit.connect(stop_everything)
    window.show()
    _activate_open_tools(window, open_tools)
    if demo:
        start_demo(window, options)
    if on_ready is not None:
        on_ready(window)
    if exit_after_ms:
        QTimer.singleShot(exit_after_ms, app.quit)
    return app.exec()


def main(argv: Sequence[str] | None = None) -> int:
    args = build_parser().parse_args(argv)
    setup_logging(
        log_level_from(args.log_level or os.environ.get(ENV_LOG_LEVEL)),
        log_file=default_log_file(),
    )
    mock, demo = resolve_modes(args)
    _LOG.info("EGT %s 启动（%s）", __version__, "演示/模拟后端" if mock else "生产后端")
    try:
        services = build_services(mock=mock, workspace_dir=args.workspace)
        return run(
            services,
            open_tools=split_tool_ids(args.open or os.environ.get(ENV_OPEN, "")),
            demo=demo,
            exit_after_ms=exit_after_ms_from_environ(),
        )
    except Exception as exc:  # noqa: BLE001 - report the failure, never fake success
        print(f"EGT 启动失败：无法构建应用：{exc}", file=sys.stderr)
        _LOG.debug("startup failure", exc_info=exc)
        return EXIT_STARTUP_FAILED


if __name__ == "__main__":  # pragma: no cover
    raise SystemExit(main())
