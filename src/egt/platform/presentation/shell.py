"""Platform presentation layer: what a GUI session of the workbench imports.

``shell`` aggregates the concrete shell types so the composition root (and
tools, for typing only) have a single import point. The plugin contract itself
lives in :mod:`egt.platform.presentation.api`.
"""

from __future__ import annotations

from egt.platform.presentation.host_adapter import ToolHostAdapter
from egt.platform.presentation.log_panel import LogPanel, QtLogHandler
from egt.platform.presentation.main_window import (
    DEFAULT_SIZE,
    KEY_GEOMETRY,
    KEY_STATE,
    TOOLBOX_DOCK_ID,
    WINDOW_TITLE,
    DockPaneHandle,
    MainWindow,
)

__all__ = [
    "DEFAULT_SIZE",
    "KEY_GEOMETRY",
    "KEY_STATE",
    "TOOLBOX_DOCK_ID",
    "WINDOW_TITLE",
    "DockPaneHandle",
    "LogPanel",
    "MainWindow",
    "QtLogHandler",
    "ToolHostAdapter",
]
