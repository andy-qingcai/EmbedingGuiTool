"""Command-line entry point: ``python -m egt`` or the ``egt`` console script."""

from __future__ import annotations

import argparse
import logging
import os
import sys
from collections.abc import Callable, Mapping, Sequence
from pathlib import Path

from PyQt6.QtCore import QTimer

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
from egt.app.demo import open_demo_sessions

_LOG = logging.getLogger(__name__)

EXIT_OK = 0
EXIT_STARTUP_FAILED = 2


def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(
        prog="egt",
        description="EGT 嵌入式工具箱：可插拔的跨平台嵌入式 GUI 工具集（首个工具：多串口调试）。",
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
        help="启动后自动打开三个模拟串口会话（隐含 --mock），用于无硬件演示",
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


def run(
    options: AppServices,
    *,
    open_tools: Sequence[str] = (),
    demo: bool = False,
    exit_after_ms: int | None = None,
    on_ready: Callable[[object], None] | None = None,
) -> int:
    """Show the main window and run the Qt event loop until the user quits.

    ``on_ready(window)`` runs once the window is shown and the requested tools
    and demo sessions are opened - before the event loop starts.
    """
    app = create_application()
    app.setApplicationName("EGT")
    app.setApplicationDisplayName("EGT 嵌入式工具箱")
    window = options.create_main_window()
    app.aboutToQuit.connect(options.serial_api.shutdown)
    window.show()
    for tool_id in open_tools:
        try:
            window.activate_tool(tool_id)
        except Exception as exc:  # noqa: BLE001 - one missing tool must not stop the rest
            _LOG.error("无法激活工具 %s: %s", tool_id, exc)
    if demo:
        open_demo_sessions(window, options)
    if on_ready is not None:
        on_ready(window)
    if exit_after_ms:
        QTimer.singleShot(exit_after_ms, app.quit)
    return app.exec()


def main(argv: Sequence[str] | None = None) -> int:
    args = build_parser().parse_args(argv)
    setup_logging(log_level_from(args.log_level or os.environ.get(ENV_LOG_LEVEL)))
    mock = args.mock or args.demo or os.environ.get(ENV_MOCK, "") == "1"
    try:
        services = build_services(mock=mock, workspace_dir=args.workspace)
        return run(
            services,
            open_tools=split_tool_ids(args.open or os.environ.get(ENV_OPEN, "")),
            demo=args.demo or os.environ.get(ENV_DEMO, "") == "1",
            exit_after_ms=exit_after_ms_from_environ(),
        )
    except Exception as exc:  # noqa: BLE001 - report the failure, never fake success
        print(f"EGT 启动失败：无法构建应用：{exc}", file=sys.stderr)
        _LOG.debug("startup failure", exc_info=exc)
        return EXIT_STARTUP_FAILED


if __name__ == "__main__":  # pragma: no cover
    raise SystemExit(main())
