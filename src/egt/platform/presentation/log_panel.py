"""Bottom log dock: a ``QPlainTextEdit`` fed by a thread-safe logging handler.

Worker threads may log freely: the handler formats on the logging thread and
hands the line to the GUI thread through a queued Qt signal. A deleted panel is
no longer fed - :meth:`LogPanel.detach` must be called when the shell closes.
"""

from __future__ import annotations

import logging
from collections.abc import Callable

from PyQt6.QtCore import QObject, pyqtSignal
from PyQt6.QtWidgets import QDockWidget, QPlainTextEdit

#: Namespace logger whose level follows the shell's 调试日志 toggle.
EGT_LOGGER_NAME = "egt"

LOG_LINE_FORMAT = "%(asctime)s %(levelname)-7s %(name)s: %(message)s"
MAX_LOG_BLOCKS = 2000


class _RecordBridge(QObject):
    """Funnel that carries formatted log lines across threads into the GUI."""

    line_appended = pyqtSignal(str)


class QtLogHandler(logging.Handler):
    """logging.Handler that forwards formatted records via a Qt signal.

    Formatting happens in :meth:`emit` (on the logging thread) so only a plain
    string crosses the thread boundary.
    """

    def __init__(self, bridge: _RecordBridge) -> None:
        super().__init__()
        self._bridge = bridge
        self.setFormatter(logging.Formatter(LOG_LINE_FORMAT, datefmt="%H:%M:%S"))

    def emit(self, record: logging.LogRecord) -> None:  # noqa: A003 - stdlib name
        try:
            message = self.format(record)
        except Exception:  # noqa: BLE001 - never let a bad record kill logging
            self.handleError(record)
            return
        # Emitting from any thread is safe: Qt queues the delivery for us.
        self._bridge.line_appended.emit(message)


class LogPanel(QDockWidget):
    """Bottom dock panel titled 「日志」 showing the engine's log stream."""

    def __init__(self, parent: QObject | None = None) -> None:
        super().__init__("日志", parent)
        self.setObjectName("shell.log")
        self.setFeatures(
            QDockWidget.DockWidgetFeature.DockWidgetClosable
            | QDockWidget.DockWidgetFeature.DockWidgetMovable
            | QDockWidget.DockWidgetFeature.DockWidgetFloatable
        )
        self._view = QPlainTextEdit()
        self._view.setObjectName("shell.log_view")
        self._view.setReadOnly(True)
        self._view.setMaximumBlockCount(MAX_LOG_BLOCKS)
        self.setWidget(self._view)

        self._bridge = _RecordBridge(self)
        self._bridge.line_appended.connect(self._append_line)
        self._handler = QtLogHandler(self._bridge)
        self._attached_logger: logging.Logger | None = None

    # -- wiring -------------------------------------------------------------

    def attach(self, logger: logging.Logger | None = None) -> None:
        """Start receiving records from ``logger`` (the root logger by default)."""
        target = logging.getLogger() if logger is None else logger
        if self._attached_logger is target:
            return
        self.detach()
        target.addHandler(self._handler)
        self._attached_logger = target

    def detach(self) -> None:
        """Stop receiving records; safe to call repeatedly."""
        if self._attached_logger is not None:
            self._attached_logger.removeHandler(self._handler)
            self._attached_logger = None

    def set_log_level(self, level: int) -> None:
        """Apply ``level`` to the handler and to the ``egt`` namespace logger."""
        self._handler.setLevel(level)
        logging.getLogger(EGT_LOGGER_NAME).setLevel(level)

    # -- slots --------------------------------------------------------------

    def _append_line(self, line: str) -> None:
        self._view.appendPlainText(line)

    # -- test/inspection helpers -------------------------------------------

    def view(self) -> QPlainTextEdit:
        return self._view

    def text(self) -> str:
        """Current log text (handy for assertions)."""
        return self._view.toPlainText()


Unsubscribe = Callable[[], None]
