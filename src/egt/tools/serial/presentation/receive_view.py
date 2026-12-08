"""Display stage, segment 4a: the receive log widget (Qt rendering).

Rendering decisions (measured, see ``docs/serial-tool.md``): batch inserts go
through one ``QTextCursor`` with per-direction ``QTextCharFormat`` - about 20 ms
for 5000 records, versus >400 ms for the same batch via ``appendHtml``. Colors
are therefore per-record, applied to every line the formatter produced.

Pause semantics: while paused the buffer keeps accumulating (nothing is lost)
but nothing is rendered; un-pausing re-renders the whole buffer. Display is
thus decoupled from load: the buffer never blocks ingestion.
"""

from __future__ import annotations

from collections.abc import Sequence

from PyQt6.QtGui import QColor, QFontDatabase, QTextCharFormat, QTextCursor
from PyQt6.QtWidgets import QPlainTextEdit, QWidget

from egt.tools.serial.domain.stream import Direction, StreamRecord
from egt.tools.serial.presentation.formatters import (
    DisplayMode,
    FormatOptions,
    RecordFormatter,
    create_formatter,
)
from egt.tools.serial.presentation.record_buffer import ReceiveBuffer

#: Fallback display bound independent of the buffer (last resort against a stuck GUI).
MAX_BLOCKS = 50_000

_DIRECTION_COLORS: dict[Direction, QColor] = {
    Direction.RX: QColor("#1a7f37"),  # green: device -> us
    Direction.TX: QColor("#0969da"),  # blue: us -> device
    Direction.SYS: QColor("#9a6700"),  # amber: tool notices
}


class ReceiveView(QPlainTextEdit):
    """Read-only monospace log of one session's records."""

    def __init__(self, options: FormatOptions | None = None, parent: QWidget | None = None) -> None:
        super().__init__(parent)
        self._options = options or FormatOptions()
        self._mode = DisplayMode.TEXT
        self._buffer = ReceiveBuffer()
        self._formatter: RecordFormatter = create_formatter(self._mode, self._options)
        self._paused = False
        self._auto_scroll = True
        self._formats: dict[Direction, QTextCharFormat] = {}

        self.setReadOnly(True)
        self.setLineWrapMode(QPlainTextEdit.LineWrapMode.NoWrap)
        self.setMaximumBlockCount(MAX_BLOCKS)
        self.setFont(QFontDatabase.systemFont(QFontDatabase.SystemFont.FixedFont))
        self.setStyleSheet("QPlainTextEdit { background: #ffffff; }")
        self.verticalScrollBar().valueChanged.connect(self._on_scroll_changed)

    # ---- data in -------------------------------------------------------------

    def append_records(self, records: Sequence[StreamRecord]) -> None:
        """Add records to the buffer; render them unless paused.

        Records trimmed away by the buffer stay on screen until the widget's
        block limit evicts them - the buffer bound protects re-renders, the
        block count protects the widget.
        """
        self._buffer.append(records)
        if self._paused:
            return
        self._insert_lines(self._format_records(records))

    # ---- display options (all trigger a full re-render from the buffer) ------

    def set_mode(self, mode: DisplayMode) -> None:
        self.set_options(self._options.with_changes(), mode=mode)

    def set_options(self, options: FormatOptions, mode: DisplayMode | None = None) -> None:
        """Replace rendering options and re-render everything already buffered."""
        self._options = options
        if mode is not None:
            self._mode = mode
        self._formatter = create_formatter(self._mode, options)
        self._rerender_all()

    def set_show_timestamp(self, show: bool) -> None:
        self.set_options(self._options.with_changes(show_timestamp=show))

    def set_show_direction(self, show: bool) -> None:
        self.set_options(self._options.with_changes(show_direction=show))

    # ---- pause / resume --------------------------------------------------------

    def set_paused(self, paused: bool) -> None:
        """Paused: buffer accumulates, screen freezes. Resuming re-renders all."""
        if self._paused == paused:
            return
        self._paused = paused
        if not paused:
            self._rerender_all()

    def set_auto_scroll(self, follow: bool) -> None:
        """Master switch for stick-to-bottom scrolling (user checkbox)."""
        self._auto_scroll = follow
        if follow:
            scrollbar = self.verticalScrollBar()
            scrollbar.setValue(scrollbar.maximum())

    def is_paused(self) -> bool:
        return self._paused

    # ---- housekeeping ----------------------------------------------------------

    def clear(self) -> None:  # noqa: A003 - Qt widget override by design
        """Clear the display and the display buffer (cumulative counters are kept)."""
        self._buffer.clear()
        super().clear()

    def to_text(self) -> str:
        """The visible log as plain text (for export)."""
        return self.toPlainText()

    @property
    def buffer(self) -> ReceiveBuffer:
        """The underlying bounded buffer (for status display of drop counts)."""
        return self._buffer

    @property
    def dropped_records(self) -> int:
        """Records that were buffered but evicted by the buffer limits."""
        return self._buffer.dropped

    @property
    def mode(self) -> DisplayMode:
        return self._mode

    # ---- internals ---------------------------------------------------------------

    def _format_records(self, records: Sequence[StreamRecord]) -> list[tuple[str, Direction]]:
        entries: list[tuple[str, Direction]] = []
        for record in records:
            for line in self._formatter.format(record):
                entries.append((line, record.direction))
        return entries

    def _rerender_all(self) -> None:
        super().clear()
        self._insert_lines(self._format_records(self._buffer.records))

    def _insert_lines(self, entries: list[tuple[str, Direction]]) -> None:
        if not entries:
            return
        sticky = self._auto_scroll
        cursor = self.textCursor()
        cursor.movePosition(QTextCursor.MoveOperation.End)
        for line, direction in entries:
            cursor.insertText(line + "\n", self._char_format(direction))
        self.setTextCursor(cursor)
        if sticky:
            scrollbar = self.verticalScrollBar()
            scrollbar.setValue(scrollbar.maximum())

    def _char_format(self, direction: Direction) -> QTextCharFormat:
        fmt = self._formats.get(direction)
        if fmt is None:
            fmt = QTextCharFormat()
            fmt.setForeground(_DIRECTION_COLORS.get(direction, _DIRECTION_COLORS[Direction.SYS]))
            self._formats[direction] = fmt
        return fmt

    def _on_scroll_changed(self, value: int) -> None:
        scrollbar = self.verticalScrollBar()
        self._auto_scroll = value >= scrollbar.maximum() - 2
