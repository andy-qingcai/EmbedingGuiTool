"""The picture: one frame as square cells, drawn with QPainter.

A frame of ``rows x cols`` values becomes a tiny image of one pixel per cell,
coloured through the colour map (pure Python), and that image is scaled by a
whole number - nearest neighbour, so the cells are squares of exactly
``k x k`` pixels, centred in what the margins leave of the widget. Around
them: index ticks, an optional grid and the colour bar. With no frame, a
sentence stands in.

Hovering a cell is reported by row, column and value. The widget never asks
anything of the application layer: the pane hands it the frame on show.
"""

from __future__ import annotations

import math
from functools import cache

from PyQt6.QtCore import QPoint, QRect, QSize, Qt, pyqtSignal
from PyQt6.QtGui import QColor, QFont, QImage, QPainter, QPen
from PyQt6.QtWidgets import QWidget

from egt.tools.heatmap.application.dtos import FrameData
from egt.tools.heatmap.presentation.colormap import (
    DEFAULT_COLORMAP,
    LEVELS,
    is_colormap,
    pixels,
    table,
)

#: Room around the cells: for the row indices, the column indices, the colour bar.
MARGIN_LEFT = 30
MARGIN_TOP = 18
MARGIN_RIGHT = 70
MARGIN_BOTTOM = 8
BAR_WIDTH = 14
BAR_GAP = 10
#: A grid line costs a pixel row of every cell it crosses: below that it would eat the cells.
MIN_CELL_FOR_GRID = 7
#: With more cells than that the lines are closer together than they are useful.
MAX_CELLS_FOR_GRID = 64
MIN_CELL_FOR_TICKS = 12
MIN_CELL_FOR_EVERY_TICK = 26
TICK_STEP = 4
_TICK_FONT_PT = 7.5

_PLACEHOLDER = "还没有帧"
_IMAGE_FORMAT = QImage.Format.Format_RGBA8888
_GRID_LINE = QColor(128, 128, 128, 150)


def format_value(value: float) -> str:
    """A number for the colour bar: plain for whole values, six digits otherwise."""
    if value == int(value) and abs(value) < 1e15:
        return str(int(value))
    return f"{value:.6g}"


def tick_indices(count: int, step: int) -> tuple[int, ...]:
    """Every ``step``-th index from 0, and always the last one."""
    return tuple(sorted({*range(0, count, step), count - 1}))


@cache
def _bar_image(name: str) -> QImage:
    """The colour map as a bar one pixel wide: the maximum at the top, the minimum at the bottom."""
    colours = table(name)
    raw = bytearray()
    for row in range(LEVELS):
        raw += bytes((*colours[LEVELS - 1 - row], 255))
    return QImage(bytes(raw), 1, LEVELS, 4, _IMAGE_FORMAT)


class GridLayout:
    """Where the picture went inside the widget, in the widget's own coordinates."""

    __slots__ = ("bar", "cell", "cells")

    def __init__(self, cell: int, cells: QRect, bar: QRect | None) -> None:
        self.cell = cell  # pixels per cell side
        self.cells = cells  # the cells; the top-left corner is cell (0, 0)
        self.bar = bar  # the colour bar; None when the widget is too narrow for one

    def cell_at(self, x: int, y: int) -> tuple[int, int] | None:
        """``(row, column)`` of the cell under the point, or ``None`` outside the cells."""
        if not self.cells.contains(QPoint(x, y)):
            return None
        column = (x - self.cells.left()) // self.cell
        row = (y - self.cells.top()) // self.cell
        return row, column

    def __eq__(self, other: object) -> bool:
        return isinstance(other, GridLayout) and (self.cell, self.cells, self.bar) == (
            other.cell,
            other.cells,
            other.bar,
        )

    def __repr__(self) -> str:
        return f"GridLayout(cell={self.cell}, cells={self.cells}, bar={self.bar})"


def grid_layout(width: int, height: int, rows: int, cols: int) -> GridLayout:
    """The biggest whole number of pixels per cell that fits, centred in the room left over."""
    room_width = max(0, width - MARGIN_LEFT - MARGIN_RIGHT)
    room_height = max(0, height - MARGIN_TOP - MARGIN_BOTTOM)
    cell = max(1, min(room_width // cols, room_height // rows))
    left = MARGIN_LEFT + (room_width - cell * cols) // 2
    top = MARGIN_TOP + (room_height - cell * rows) // 2
    cells = QRect(left, top, cell * cols, cell * rows)
    bar_left = cells.right() + BAR_GAP
    bar = QRect(bar_left, top, BAR_WIDTH, cells.height()) if bar_left + BAR_WIDTH <= width else None
    return GridLayout(cell, cells, bar)


class HeatGridView(QWidget):
    """One frame of a matrix as a picture of square cells."""

    #: The mouse moved onto a cell: its row, column and value (NaN = missing).
    cell_hovered = pyqtSignal(int, int, float)
    #: The mouse left the cells.
    cell_left = pyqtSignal()

    def __init__(self, parent: QWidget | None = None) -> None:
        super().__init__(parent)
        self.setMouseTracking(True)
        self._frame: FrameData | None = None
        self._image: QImage | None = None
        self._colormap = DEFAULT_COLORMAP
        self._auto_range = True
        self._minimum = 0.0
        self._maximum = 255.0
        self._range: tuple[float, float] | None = None
        self._grid_lines = True
        self._placeholder = _PLACEHOLDER
        self._layout: GridLayout | None = None
        self._hover: tuple[int, int] | None = None

    # ---- what is shown -----------------------------------------------------------------

    @property
    def frame(self) -> FrameData | None:
        return self._frame

    @property
    def colormap(self) -> str:
        return self._colormap

    @property
    def grid_lines(self) -> bool:
        return self._grid_lines

    @property
    def shown_range(self) -> tuple[float, float] | None:
        """The limits the colours of the frame on show are spread over; ``None`` without a frame."""
        return self._range

    def set_frame(self, frame: FrameData | None) -> None:
        """Show ``frame`` (``None``: the placeholder)."""
        self._frame = frame
        self._rebuild()
        self.update()

    def set_colormap(self, name: str) -> None:
        """Colour through another map; an unknown name raises ``ValueError`` and changes nothing."""
        if not is_colormap(name):
            raise ValueError(f"unknown colour map: {name!r}")
        self._colormap = name
        self._rebuild()
        self.update()

    def set_range(self, *, minimum: float, maximum: float, auto: bool) -> None:
        """Spread the colours over the frame's own limits (``auto``) or over fixed ones.

        A fixed range clips: values beyond its limits take the end colours.
        Non-finite limits raise ``ValueError`` here, not later inside a paint.
        """
        if not (math.isfinite(minimum) and math.isfinite(maximum)):
            raise ValueError(f"range limits must be finite, got {minimum!r}..{maximum!r}")
        self._auto_range = bool(auto)
        self._minimum = float(minimum)
        self._maximum = float(maximum)
        self._rebuild()
        self.update()

    def set_grid_lines(self, shown: bool) -> None:
        self._grid_lines = bool(shown)
        self.update()

    def set_placeholder(self, text: str) -> None:
        self._placeholder = text
        self.update()

    def cell_at(self, x: int, y: int) -> tuple[int, int] | None:
        """``(row, column)`` of the cell under the widget point, or ``None`` outside the cells."""
        layout = self._current_layout()
        return None if layout is None else layout.cell_at(x, y)

    # ---- QWidget ------------------------------------------------------------------------

    def sizeHint(self) -> QSize:
        return QSize(520, 380)

    def minimumSizeHint(self) -> QSize:
        # A strip: 120 px is a 24-row picture at 4 px a cell (32 rows: 3 px).
        return QSize(280, 120)

    def paintEvent(self, event) -> None:  # noqa: N802 - Qt override
        del event
        painter = QPainter(self)
        try:
            self._paint(painter)
        finally:
            painter.end()

    def leaveEvent(self, event) -> None:  # noqa: N802 - Qt override
        del event
        self._leave_cells()

    def mouseMoveEvent(self, event) -> None:  # noqa: N802 - Qt override
        position = event.position()
        cell = self.cell_at(round(position.x()), round(position.y()))
        if cell is None:
            self._leave_cells()
            return
        self._hover = cell
        frame = self._frame
        if frame is not None:
            row, column = cell
            if row >= frame.rows or column >= frame.cols:  # defensive: never index a mismatch
                self._leave_cells()
                return
            self.cell_hovered.emit(row, column, float(frame.cells[row * frame.cols + column]))

    def resizeEvent(self, event) -> None:  # noqa: N802 - Qt override
        self._layout = None  # the cached cell size belongs to the old geometry
        super().resizeEvent(event)

    # ---- internals ----------------------------------------------------------------------

    def _leave_cells(self) -> None:
        if self._hover is not None:
            self._hover = None
            self.cell_left.emit()

    def _current_layout(self) -> GridLayout | None:
        if self._frame is None:
            return None
        if self._layout is None:  # not painted yet
            self._layout = grid_layout(
                self.width(), self.height(), self._frame.rows, self._frame.cols
            )
        return self._layout

    def _rebuild(self) -> None:
        # Another frame can have another shape: the layout cached for the old
        # one must never be used to map a point into the new one (hovering a
        # stale 24 x 32 layout over a 2 x 2 frame indexed out of range).
        self._layout = None
        self._hover = None
        frame = self._frame
        if frame is None:
            self._image = None
            self._range = None
            return
        low, high = self._minimum, self._maximum
        if self._auto_range:
            low = 0.0 if frame.minimum is None else frame.minimum
            high = 0.0 if frame.maximum is None else frame.maximum
        self._range = (low, high)
        self._image = QImage(
            pixels(frame.cells, low, high, self._colormap),
            frame.cols,
            frame.rows,
            4 * frame.cols,
            _IMAGE_FORMAT,
        )

    def _paint(self, painter: QPainter) -> None:
        palette = self.palette()
        painter.fillRect(self.rect(), palette.color(palette.ColorRole.Base))
        image, frame = self._image, self._frame
        if image is None or frame is None:
            self._layout = None
            painter.setPen(QPen(palette.color(palette.ColorRole.Mid)))
            painter.drawText(self.rect(), Qt.AlignmentFlag.AlignCenter, self._placeholder)
            return
        layout = grid_layout(self.width(), self.height(), frame.rows, frame.cols)
        self._layout = layout
        painter.drawImage(layout.cells, image)  # nearest neighbour: cells stay squares
        text = palette.color(palette.ColorRole.Text)
        self._paint_ticks(painter, layout, text)
        self._paint_grid(painter, layout, text)
        self._paint_bar(painter, layout, text)

    def _paint_ticks(self, painter: QPainter, layout: GridLayout, text: QColor) -> None:
        assert self._frame is not None  # only called with a frame
        cell = layout.cell
        if cell < MIN_CELL_FOR_TICKS:
            return
        rows, cols = self._frame.rows, self._frame.cols
        step = 1 if cell >= MIN_CELL_FOR_EVERY_TICK else TICK_STEP
        painter.setFont(_tick_font(self))
        painter.setPen(QPen(text))
        height = painter.fontMetrics().height()
        origin = layout.cells.topLeft()
        flags = Qt.AlignmentFlag.AlignVCenter
        for column in tick_indices(cols, step):
            x = origin.x() + column * cell
            painter.drawText(
                QRect(x, 0, cell, origin.y()), flags | Qt.AlignmentFlag.AlignHCenter, str(column)
            )
        for row in tick_indices(rows, step):
            y = origin.y() + row * cell + cell // 2 - height // 2
            painter.drawText(
                QRect(0, y, origin.x() - 6, height), flags | Qt.AlignmentFlag.AlignRight, str(row)
            )

    def _paint_grid(self, painter: QPainter, layout: GridLayout, text: QColor) -> None:
        assert self._frame is not None  # only called with a frame
        rows, cols = self._frame.rows, self._frame.cols
        cells = layout.cells
        painter.setPen(QPen(text))
        painter.drawRect(cells.adjusted(0, 0, -1, -1))
        if not (
            self._grid_lines
            and layout.cell >= MIN_CELL_FOR_GRID
            and rows <= MAX_CELLS_FOR_GRID
            and cols <= MAX_CELLS_FOR_GRID
        ):
            return
        painter.setPen(QPen(_GRID_LINE))
        origin = cells.topLeft()
        right, bottom = cells.right(), cells.bottom()
        cell = layout.cell
        for column in range(1, cols):
            x = origin.x() + column * cell
            painter.drawLine(x, origin.y(), x, bottom)
        for row in range(1, rows):
            y = origin.y() + row * cell
            painter.drawLine(origin.x(), y, right, y)

    def _paint_bar(self, painter: QPainter, layout: GridLayout, text: QColor) -> None:
        bar, limits = layout.bar, self._range
        if bar is None or limits is None:
            return
        assert self._frame is not None  # only called with a frame
        low, high = limits
        painter.drawImage(bar, _bar_image(self._colormap))
        painter.setFont(_tick_font(self))
        painter.setPen(QPen(text))
        height = painter.fontMetrics().height()
        left = bar.left() + bar.width() + 6
        box = QRect(left, 0, max(1, self.width() - left), height)
        flags = Qt.AlignmentFlag.AlignVCenter | Qt.AlignmentFlag.AlignLeft

        def label(value: float, y: int) -> None:
            painter.drawText(box.translated(0, y), flags, format_value(value))

        if bar.height() >= 3 * height:
            label(high, bar.top())
            label((low + high) / 2, bar.top() + bar.height() // 2 - height // 2)
            label(low, bar.bottom() - height + 1)
        elif bar.height() >= 2 * height:
            label(high, bar.top())
            label(low, bar.bottom() - height + 1)


def _tick_font(view: QWidget) -> QFont:
    """The index labels' font: small."""
    font = QFont(view.font())
    font.setPointSizeF(_TICK_FONT_PT)
    return font
