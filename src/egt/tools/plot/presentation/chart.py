"""Display stage, segment 3: the line chart (pure Qt, no chart library).

Draws named series of a :class:`SeriesStore` with ``QPainter``: one polyline
per visible series, broken where a row has no value (NaN), a grid, tick labels
and a hover crosshair with a readout. The X axis is the row index (one parsed
line or frame per row); the visible window either follows the newest rows (a
fixed number of points, or everything retained) or is a range the user zoomed
or dragged to. The Y axis is one shared linear axis: automatic over the visible
rows of the visible series, until the user zooms or drags it.

Rows narrower than a pixel are aggregated into pixel columns before drawing
(:meth:`SeriesStore.aggregate` keeps each column's first / last / min / max, so
spikes survive), so a full 200k-row store repaints in about the cost of a small
window.

Interaction: the wheel zooms X around the cursor, Ctrl+wheel zooms Y around the
cursor, dragging with the left button pans both axes. A trackpad's two-finger
slide arrives as pixel deltas (no wheel angle): it pans in pixels, the way the
same mouse motion would. A pinch arrives as a native zoom gesture (X only,
around the gesture) and a two-finger pan as a native pan gesture. A double
click in the plot restores the automatic view. Any of these stops following the
newest rows; :meth:`LineChart.set_follow` resumes it.
"""

from __future__ import annotations

import math
from collections.abc import Callable, Sequence
from dataclasses import dataclass
from datetime import datetime

from PyQt6.QtCore import QEvent, QPoint, Qt
from PyQt6.QtGui import QColor, QPainter, QPainterPath, QPen
from PyQt6.QtWidgets import QWidget

from egt.tools.plot.domain.store import Column, SeriesStore

_MARGIN_LEFT = 78
_MARGIN_TOP = 10
_MARGIN_RIGHT = 14
_MARGIN_BOTTOM = 26
#: Fewest rows a zoomed-in view may span.
MIN_SPAN = 4.0
#: Pixel columns drawn at most however wide the widget is.
_MAX_DRAWN_COLUMNS = 2000
#: Longest series name shown in the hover readout.
_NAME_WIDTH = 16
#: Bounds on the factor one native zoom gesture may ask for (a trackpad can
#: report a large first value; the view is never thrown past these).
_GESTURE_ZOOM_MIN = 0.2
_GESTURE_ZOOM_MAX = 5.0
#: The gesture value is ``factor - 1``: clamp it so ``1 / (1 + value)`` stays
#: finite and inside the bounds above before the factor is clamped anyway.
_GESTURE_VALUE_MIN = -0.8
_GESTURE_VALUE_MAX = 4.0

_HINT = "滚轮缩放 · 触控板双指滑动平移 · 捏合缩放 · Ctrl+滚轮缩放 Y · 双击复位"

_BACKGROUND = QColor("#ffffff")
_GRID = QColor(0, 0, 0, 26)
_FRAME_PEN = QColor(0, 0, 0, 60)
_TEXT = QColor(60, 65, 70)
_PLACEHOLDER = QColor(110, 119, 129)
_CROSSHAIR = QColor(110, 119, 129, 160)
_HOVER_BOX = QColor(255, 255, 255, 235)
_HOVER_BORDER = QColor(110, 119, 129)

#: Default series colours, assigned in order of first appearance.
PALETTE = (
    "#0969da",
    "#cf222e",
    "#1a7f37",
    "#bf8700",
    "#8250df",
    "#e16f24",
    "#3192aa",
    "#bf3989",
    "#6e7781",
    "#2188ff",
    "#218c5c",
    "#a11d5c",
)


def palette_color(index: int) -> QColor:
    """The ``index``-th default colour (cycling through :data:`PALETTE`)."""
    return QColor(PALETTE[index % len(PALETTE)])


def format_value(value: float) -> str:
    """Up to six significant digits; plain notation unless the magnitude is extreme."""
    value = float(value)
    text = f"{value:.6g}"
    magnitude = abs(value)
    if "e" in text and 1e-4 <= magnitude < 1e15:
        decimals = max(0, 5 - math.floor(math.log10(magnitude)))
        text = f"{value:.{decimals}f}"
    return text


def format_time_ns(timestamp_ns: int | None) -> str:
    """Wall-clock time of a row as local ``HH:MM:SS.mmm``; ``''`` when unknown."""
    if not timestamp_ns or timestamp_ns <= 0:
        return ""
    moment = datetime.fromtimestamp(timestamp_ns / 1e9)
    return f"{moment:%H:%M:%S}.{moment.microsecond // 1000:03d}"


@dataclass(slots=True)
class Trace:
    """How one series is drawn."""

    name: str
    color: QColor
    visible: bool = True


@dataclass(frozen=True, slots=True)
class _Frame:
    """Geometry and ranges of the last paint; lets hover events map pixels back to rows."""

    left: int
    top: int
    width: int
    height: int
    x0: float  # row index at the left edge (inclusive)
    x1: float  # row index one past the right edge
    lo: float
    hi: float


@dataclass(frozen=True, slots=True)
class _Drag:
    """Where a drag started and the ranges it started from."""

    origin: QPoint
    x0: float
    x1: float
    y_lo: float
    y_hi: float


class LineChart(QWidget):
    """Self-drawn multi-series line chart. Reads a SeriesStore, never owns it."""

    def __init__(self, parent: QWidget | None = None) -> None:
        super().__init__(parent)
        self._store: SeriesStore | None = None
        self._traces: tuple[Trace, ...] = ()
        self._window_points = 1000
        self._follow_all = False  # False: the newest ``_window_points`` rows
        self._following = True
        self._frozen_following: bool | None = None  # set while frozen
        self._manual: tuple[float, float] = (0.0, 0.0)
        self._y_manual: tuple[float, float] | None = None
        self._frame: _Frame | None = None
        self._drag: _Drag | None = None
        self._hover_pos: QPoint | None = None
        self._hover_text = ""
        self._hover_row: int | None = None
        self._follow_listeners: list[Callable[[bool], None]] = []
        self._view_listeners: list[Callable[[], None]] = []
        self.setMinimumSize(240, 140)
        self.setMouseTracking(True)
        self.setCursor(Qt.CursorShape.OpenHandCursor)
        self.setToolTip(_HINT)

    # ---- inputs ------------------------------------------------------------------

    def set_store(self, store: SeriesStore | None) -> None:
        """Bind the store to draw from (the display's own copy of the rows)."""
        self._store = store
        self._frame = None
        self.update()

    def set_traces(self, traces: Sequence[Trace]) -> None:
        """Which series to draw, in which colour and order."""
        self._traces = tuple(traces)
        self.update()

    def show_window(self, points: int) -> None:
        """Follow the newest ``points`` rows."""
        if points < 1:
            raise ValueError(f"window must be >= 1 row, got {points!r}")
        self._window_points = int(points)
        self._follow_all = False
        self._set_following(True)
        self._view_changed()

    def show_all(self) -> None:
        """Follow the stream showing every retained row."""
        self._follow_all = True
        self._set_following(True)
        self._view_changed()

    def set_follow(self, follow: bool) -> None:
        """Resume following the newest rows, or stay on the range now in view."""
        if follow:
            self._set_following(True)
        else:
            self._manual = self.range_x()
            self._stop_following()
        self._view_changed()

    def set_follow_listener(self, listener: Callable[[bool], None] | None) -> None:
        """Be told when an interaction stops or resumes following."""
        self._follow_listeners = [] if listener is None else [listener]

    def set_view_listener(self, listener: Callable[[], None] | None) -> None:
        """Be told after the visible row range changed (zoom, drag, scroll, follow)."""
        self._view_listeners = [] if listener is None else [listener]

    def reset_zoom(self) -> None:
        """Back to the automatic view: following, and Y ranged over what is visible."""
        self._y_manual = None
        self._set_following(True)
        self._view_changed()

    def freeze(self) -> None:
        """Hold the view where it is while paused (data may keep arriving)."""
        if self._frozen_following is not None:
            return
        self._frozen_following = self._following
        if self._following:
            self._manual = self.range_x()
            self._set_following(False)
        self._view_changed()

    def unfreeze(self) -> None:
        """End a :meth:`freeze`: following resumes if it was on when the view froze.

        Not when the user chose a view meanwhile (a zoom, a drag, a scroll):
        that view is what they want to look at, so it stays.
        """
        was_following, self._frozen_following = self._frozen_following, None
        if was_following:
            self._set_following(True)
        self._view_changed()

    def zoom_x(self, factor: float, anchor: float | None = None) -> None:
        """Scale the visible row span by ``factor`` around ``anchor`` (0..1 of the width)."""
        store = self._store
        if store is None or store.row_count == 0 or not math.isfinite(factor) or factor <= 0:
            return
        x0, x1 = self.range_x()
        old_span = x1 - x0
        if old_span <= 0:
            return
        anchor = 0.5 if anchor is None else min(1.0, max(0.0, anchor))
        row = x0 + old_span * anchor
        span = min(old_span * factor, max(store.end_index - store.first_index, MIN_SPAN))
        span = max(span, MIN_SPAN)
        new_x0 = row - (row - x0) * (span / old_span)
        self._manual = self._clamp_range(new_x0, new_x0 + span)
        self._stop_following()
        self._view_changed()

    def zoom_y(self, factor: float, anchor: float | None = None) -> None:
        """Scale the visible value span by ``factor`` around ``anchor`` (0..1 from the top)."""
        frame = self._frame
        if frame is None or not math.isfinite(factor) or factor <= 0:
            return
        lo, hi = self._y_manual if self._y_manual is not None else (frame.lo, frame.hi)
        span = hi - lo
        if span <= 0:
            return
        anchor = 0.5 if anchor is None else min(1.0, max(0.0, anchor))
        value = hi - span * anchor
        self._y_manual = (value - (value - lo) * factor, value + (hi - value) * factor)
        self.update()

    def scroll_to(self, x0: float) -> None:
        """Move the view so that row ``x0`` sits at the left edge (the span stays)."""
        store = self._store
        if store is None or store.row_count == 0:
            return
        x0_now, x1_now = self.range_x()
        self._manual = self._clamp_range(x0, x0 + (x1_now - x0_now))
        self._stop_following()
        self._view_changed()

    def refresh(self) -> None:
        """Repaint after the store grew."""
        self.update()

    def clear(self) -> None:
        """Forget the data: the placeholder shows again."""
        self._store = None
        self._frame = None
        self._y_manual = None
        self._hover_text = ""
        self._hover_row = None
        self.update()

    # ---- introspection -------------------------------------------------------------

    @property
    def has_data(self) -> bool:
        return self._store is not None and self._store.row_count > 0

    @property
    def traces(self) -> tuple[Trace, ...]:
        return self._traces

    @property
    def window_points(self) -> int:
        return self._window_points

    @property
    def follow_all(self) -> bool:
        return self._follow_all

    @property
    def following(self) -> bool:
        return self._following

    @property
    def y_auto(self) -> bool:
        return self._y_manual is None

    @property
    def hover_text(self) -> str:
        return self._hover_text

    @property
    def hover_row(self) -> int | None:
        return self._hover_row

    def range_x(self) -> tuple[float, float]:
        """Rows ``[x0, x1)`` in view (computed now, whether or not painted since)."""
        store = self._store
        if store is None or store.row_count == 0:
            return (0.0, 0.0)
        return self._visible_range(store)

    def range_y(self) -> tuple[float, float] | None:
        """The value range in view, or ``None`` when nothing was painted yet."""
        if self._y_manual is not None:
            return self._y_manual
        return (self._frame.lo, self._frame.hi) if self._frame is not None else None

    def value_at(self, name: str, index: int) -> float | None:
        store = self._store
        return None if store is None else store.value_at(name, index)

    # ---- view state ------------------------------------------------------------------

    def _view_changed(self) -> None:
        for listener in tuple(self._view_listeners):
            listener()
        self.update()

    def _set_following(self, following: bool) -> None:
        if following == self._following:
            return
        self._following = following
        for listener in tuple(self._follow_listeners):
            listener(following)

    def _stop_following(self) -> None:
        """The user chose a view; following ends, and ending a pause does not bring it back."""
        if self._frozen_following:
            self._frozen_following = False  # chosen while paused: not resumed by unfreeze()
        self._set_following(False)

    def _visible_range(self, store: SeriesStore) -> tuple[float, float]:
        if self._following:
            end = store.end_index
            if self._follow_all:
                return (float(store.first_index), float(end))
            return (float(max(store.first_index, end - self._window_points)), float(end))
        return self._clamp_range(*self._manual)

    def _clamp_range(self, x0: float, x1: float) -> tuple[float, float]:
        """Keep a manual range inside the retained rows, its span unchanged."""
        store = self._store
        if store is None or store.row_count == 0:
            return (0.0, 0.0)
        first, end = float(store.first_index), float(store.end_index)
        span = min(max(x1 - x0, MIN_SPAN), max(end - first, MIN_SPAN))
        x0 = min(max(x0, first), max(first, end - span))
        return (x0, x0 + span)

    def _set_hover(self, pos: QPoint | None) -> None:
        self._hover_pos = pos
        if pos is None:
            self._hover_text = ""  # nothing is under a cursor that left
            self._hover_row = None
        self.update()

    # ---- painting ------------------------------------------------------------------

    def paintEvent(self, event) -> None:  # noqa: N802 - Qt override
        painter = QPainter(self)
        try:
            placeholder = self._draw_plot(painter)
            if placeholder is not None:
                self._frame = None
                self._hover_text = ""
                self._hover_row = None
                painter.setPen(QPen(_PLACEHOLDER))
                painter.drawText(
                    self.rect(),
                    Qt.AlignmentFlag.AlignCenter,
                    placeholder,
                )
        finally:
            painter.end()

    def _draw_plot(self, painter: QPainter) -> str | None:
        """Draw everything; returns the placeholder text when there is nothing to draw."""
        painter.fillRect(self.rect(), _BACKGROUND)
        store = self._store
        visible = [trace for trace in self._traces if trace.visible]
        if store is None or store.row_count == 0:
            return "打开串口或文件后显示曲线"
        if not visible:
            return "所有曲线都已隐藏（在曲线表里勾选「显示」）"
        left, top = _MARGIN_LEFT, _MARGIN_TOP
        width = max(1, self.width() - left - _MARGIN_RIGHT)
        height = max(1, self.height() - top - _MARGIN_BOTTOM)
        x0, x1 = self._visible_range(store)
        start = max(store.first_index, math.ceil(x0))
        end = min(store.end_index, math.ceil(x1))
        count = end - start
        if count <= 0:
            return "所选范围内没有数据"
        slots = min(_MAX_DRAWN_COLUMNS, width, count)
        columns: dict[str, list[Column | None]] = {}
        lo: float | None = None
        hi: float | None = None
        for trace in visible:
            cols = store.aggregate(trace.name, start, end, slots)
            if not cols:
                continue  # nothing retained for this series
            columns[trace.name] = cols
            for col in cols:
                if col is None:
                    continue
                lo = col[2] if lo is None else min(lo, col[2])
                hi = col[3] if hi is None else max(hi, col[3])
        if lo is None or hi is None:
            return "所选范围内没有数据"
        if self._y_manual is None:
            span = hi - lo
            if span <= 0:
                span = max(abs(hi) * 0.1, 1.0)
            lo, hi = lo - span * 0.08, hi + span * 0.08
        else:
            lo, hi = self._y_manual
        frame = _Frame(left, top, width, height, x0, x1, lo, hi)
        self._frame = frame

        self._draw_grid(painter, frame)
        painter.save()
        painter.setClipRect(left, top, width, height)
        for trace in visible:
            cols = columns.get(trace.name)
            if cols is not None:
                self._draw_series(painter, frame, trace, cols, start, count, slots)
        painter.restore()
        self._draw_axis_labels(painter, frame)
        self._draw_hover(painter, frame)
        return None

    @staticmethod
    def _y_pixel(value: float, frame: _Frame) -> int:
        span = frame.hi - frame.lo
        frac = (value - frame.lo) / span if span > 0 else 0.5
        y = frame.top + frame.height - frac * frame.height
        # Values far outside a manual range are pinned just past the plot: the
        # clip rect hides them, and the coordinates stay small for the raster.
        return int(round(min(max(y, frame.top - 8), frame.top + frame.height + 8)))

    def _draw_grid(self, painter: QPainter, frame: _Frame) -> None:
        painter.setPen(QPen(_GRID))
        for value in self._y_ticks(frame):
            y = self._y_pixel(value, frame)
            painter.drawLine(frame.left, y, frame.left + frame.width, y)
        for row in self._x_ticks(frame):
            x = self._row_pixel(row, frame)
            painter.drawLine(x, frame.top, x, frame.top + frame.height)
        painter.setPen(QPen(_FRAME_PEN))
        painter.drawRect(frame.left, frame.top, frame.width, frame.height)

    @staticmethod
    def _row_pixel(row: float, frame: _Frame) -> int:
        """The pixel column row ``row`` is drawn in (the middle of its slot)."""
        span = frame.x1 - frame.x0
        return int(round(frame.left + (row - frame.x0 + 0.5) / span * frame.width))

    def _draw_series(
        self,
        painter: QPainter,
        frame: _Frame,
        trace: Trace,
        cols: list[Column | None],
        start: int,
        count: int,
        slots: int,
    ) -> None:
        pen = QPen(trace.color, 1.4)
        # Flat caps and bevel joins: the path is a swarm of two-point subpaths
        # (one min-max column plus one connector each), so round caps make the
        # rasteriser build a cap per segment end - thousands of them - and
        # dominate the frame. Flat caps keep the 1.4 px stroke and its
        # geometry; only the half-pixel round ends are gone.
        pen.setCapStyle(Qt.PenCapStyle.FlatCap)
        pen.setJoinStyle(Qt.PenJoinStyle.BevelJoin)
        painter.setPen(pen)
        path = QPainterPath()
        rows_per_slot = count / slots
        previous_x: int | None = None
        previous_y = 0
        for slot, col in enumerate(cols):
            if col is None:
                previous_x = None  # a gap breaks the line
                continue
            x = self._row_pixel(start + (slot + 0.5) * rows_per_slot - 0.5, frame)
            if previous_x is not None:
                path.moveTo(previous_x, previous_y)
                path.lineTo(x, self._y_pixel(col[0], frame))
            path.moveTo(x, self._y_pixel(col[3], frame))
            path.lineTo(x, self._y_pixel(col[2], frame))
            previous_x = x
            previous_y = self._y_pixel(col[1], frame)
        painter.drawPath(path)

    # ---- ticks and labels -----------------------------------------------------------

    @staticmethod
    def _nice_step(raw: float, mantissas: Sequence[float]) -> float:
        if not math.isfinite(raw) or raw <= 0:
            return 1.0
        base = 10.0 ** math.floor(math.log10(raw))
        for mantissa in mantissas:
            if mantissa * base >= raw:
                return mantissa * base
        return mantissas[0] * base * 10.0

    def _y_ticks(self, frame: _Frame) -> list[float]:
        step = self._nice_step((frame.hi - frame.lo) / 5, (1.0, 2.0, 2.5, 5.0, 10.0))
        first = math.ceil(frame.lo / step) * step
        ticks = [first + index * step for index in range(int((frame.hi - first) / step) + 1)]
        inside = [value for value in ticks if value <= frame.hi + step * 1e-9]
        return inside or [frame.lo, frame.hi]

    def _x_step(self, frame: _Frame) -> int:
        """A 1-2-5 step of whole rows giving about six X ticks."""
        step = self._nice_step(max((frame.x1 - frame.x0) / 6, 1.0), (1.0, 2.0, 5.0, 10.0))
        return max(1, int(math.ceil(step - 1e-9)))

    def _x_ticks(self, frame: _Frame) -> list[int]:
        step = self._x_step(frame)
        first = math.ceil(frame.x0 / step) * step
        return list(range(first, math.floor(frame.x1) + 1, step))

    @staticmethod
    def _y_label(value: float, step: float) -> str:
        exponent = math.floor(math.log10(step))
        decimals = max(0, -exponent)
        if abs(step / 10.0**exponent - 2.5) < 1e-9:
            decimals += 1
        return f"{value:.{decimals}f}" if abs(value) < 1e15 else format_value(value)

    def _draw_axis_labels(self, painter: QPainter, frame: _Frame) -> None:
        painter.setPen(QPen(_TEXT))
        metrics = painter.fontMetrics()
        line_height = metrics.height()
        step = self._nice_step((frame.hi - frame.lo) / 5, (1.0, 2.0, 2.5, 5.0, 10.0))
        for value in self._y_ticks(frame):
            painter.drawText(
                0,
                self._y_pixel(value, frame) - line_height // 2,
                frame.left - 6,
                line_height,
                Qt.AlignmentFlag.AlignRight | Qt.AlignmentFlag.AlignVCenter,
                self._y_label(value, step),
            )
        for row in self._x_ticks(frame):
            painter.drawText(
                self._row_pixel(row, frame) - 48,
                frame.top + frame.height + 3,
                96,
                line_height,
                Qt.AlignmentFlag.AlignHCenter | Qt.AlignmentFlag.AlignTop,
                f"{row:,}",
            )

    # ---- hover -----------------------------------------------------------------------

    def _inside_plot(self, x: float, y: float) -> bool:
        frame = self._frame
        return (
            frame is not None
            and frame.left <= x <= frame.left + frame.width
            and frame.top <= y <= frame.top + frame.height
        )

    def _update_hover(self, frame: _Frame) -> None:
        self._hover_text = ""
        self._hover_row = None
        pos = self._hover_pos
        if pos is None or self._drag is not None:
            return
        if not self._inside_plot(pos.x(), pos.y()):
            return
        store = self._store
        if store is None:
            return
        row = int(
            math.floor(frame.x0 + (pos.x() - frame.left) / frame.width * (frame.x1 - frame.x0))
        )
        if not store.first_index <= row < store.end_index:
            return
        self._hover_row = row
        lines = [f"行 {row:,}  {format_time_ns(store.timestamp_at(row))}".rstrip()]
        for trace in self._traces:
            if not trace.visible:
                continue
            value = store.value_at(trace.name, row)
            shown = (
                trace.name
                if len(trace.name) <= _NAME_WIDTH
                else trace.name[: _NAME_WIDTH - 1] + "…"
            )
            lines.append(f"{shown}  {format_value(value) if value is not None else '–'}")
        self._hover_text = "\n".join(lines)

    def _draw_hover(self, painter: QPainter, frame: _Frame) -> None:
        self._update_hover(frame)
        text = self._hover_text
        pos = self._hover_pos
        if not text or pos is None:
            return
        store = self._store
        row = self._hover_row
        assert store is not None and row is not None
        x = self._row_pixel(row, frame)
        painter.setPen(QPen(_CROSSHAIR))
        painter.drawLine(x, frame.top, x, frame.top + frame.height)
        marker = QPen(_CROSSHAIR)
        marker.setWidth(5)
        marker.setCapStyle(Qt.PenCapStyle.RoundCap)
        painter.setPen(marker)
        for trace in self._traces:
            if not trace.visible:
                continue
            value = store.value_at(trace.name, row)
            if value is not None:
                marker.setColor(trace.color)
                painter.setPen(marker)
                painter.drawPoint(x, self._y_pixel(value, frame))

        metrics = painter.fontMetrics()
        line_height = metrics.height()
        lines = text.split("\n")
        box_w = max(metrics.horizontalAdvance(line) for line in lines) + 12
        box_h = line_height * len(lines) + 8
        box_x = pos.x() + 14
        if box_x + box_w > frame.left + frame.width:
            box_x = pos.x() - 14 - box_w
        box_x = int(max(frame.left + 2, box_x))
        box_y = int(
            min(
                max(frame.top + 4, pos.y() - box_h // 2),
                frame.top + frame.height - box_h - 4,
            )
        )
        painter.setPen(QPen(_HOVER_BORDER))
        painter.fillRect(box_x, box_y, box_w, box_h, _HOVER_BOX)
        painter.drawRect(box_x, box_y, box_w, box_h)
        painter.setPen(QPen(_TEXT))
        painter.drawText(
            box_x + 6,
            box_y + 4,
            box_w - 8,
            box_h - 6,
            Qt.AlignmentFlag.AlignLeft | Qt.AlignmentFlag.AlignTop,
            text,
        )

    # ---- interaction -----------------------------------------------------------------

    def _pan_pixels(self, dx: float, dy: float) -> bool:
        """Move the view as a mouse drag of ``(dx, dy)`` pixels would.

        The row range moves against the horizontal delta and the value range
        with the vertical one, so the content follows the fingers. Trackpad
        pixel scrolling and native pan gestures share this; no data, no frame
        or a zero/ill-finite delta is a no-op. Returns whether the view moved.
        """
        frame = self._frame
        if frame is None or not self.has_data:
            return False
        if not (math.isfinite(dx) and math.isfinite(dy)) or (dx == 0 and dy == 0):
            return False
        x0, x1 = self.range_x()
        span = x1 - x0
        if span <= 0:
            return False
        rows = dx / max(1, frame.width) * span
        self._manual = self._clamp_range(x0 - rows, x1 - rows)
        y_range = self.range_y()
        if y_range is not None:
            y_span = y_range[1] - y_range[0]
            if y_span > 0:
                shift = dy / max(1, frame.height) * y_span
                self._y_manual = (y_range[0] + shift, y_range[1] + shift)
        self._stop_following()
        self._view_changed()
        return True

    def _handle_native_gesture(self, event) -> bool:
        """Zoom or pan for a trackpad gesture inside the plot; False hands it on."""
        kind = event.gestureType()
        if kind not in (
            Qt.NativeGestureType.ZoomNativeGesture,
            Qt.NativeGestureType.PanNativeGesture,
        ):
            return False
        position = event.position()
        if not self._inside_plot(position.x(), position.y()) or not self.has_data:
            return False
        if kind == Qt.NativeGestureType.ZoomNativeGesture:
            value = float(event.value())
            if not math.isfinite(value):
                return False
            value = min(max(value, _GESTURE_VALUE_MIN), _GESTURE_VALUE_MAX)
            factor = min(max(1.0 / (1.0 + value), _GESTURE_ZOOM_MIN), _GESTURE_ZOOM_MAX)
            frame = self._frame
            anchor = 0.5
            if frame is not None and frame.width > 0:
                anchor = (position.x() - frame.left) / frame.width
            self.zoom_x(factor, anchor)
        else:
            delta = event.delta()
            if not self._pan_pixels(delta.x(), delta.y()):
                return False
        event.accept()
        return True

    def event(self, event) -> bool:  # noqa: N802 - Qt override
        if event.type() == QEvent.Type.NativeGesture and self._handle_native_gesture(event):
            return True
        return super().event(event)

    def mousePressEvent(self, event) -> None:  # noqa: N802 - Qt override
        position = event.position()
        if event.button() is Qt.MouseButton.LeftButton and self._inside_plot(
            position.x(), position.y()
        ):
            x0, x1 = self.range_x()
            y_range = self.range_y() or (0.0, 1.0)
            self._drag = _Drag(position.toPoint(), x0, x1, y_range[0], y_range[1])
            self.setCursor(Qt.CursorShape.ClosedHandCursor)
            event.accept()
            return
        super().mousePressEvent(event)

    def mouseMoveEvent(self, event) -> None:  # noqa: N802 - Qt override
        position = event.position()
        self._hover_pos = position.toPoint()
        drag, frame = self._drag, self._frame
        if drag is not None and frame is not None and self._store is not None:
            self._stop_following()
            span = drag.x1 - drag.x0
            dx_rows = (position.x() - drag.origin.x()) / max(1, frame.width) * span
            dy_frac = (position.y() - drag.origin.y()) / max(1, frame.height)
            self._manual = self._clamp_range(drag.x0 - dx_rows, drag.x1 - dx_rows)
            shift = dy_frac * (drag.y_hi - drag.y_lo)
            self._y_manual = (drag.y_lo + shift, drag.y_hi + shift)
            self._view_changed()
            return
        self.update()

    def mouseReleaseEvent(self, event) -> None:  # noqa: N802 - Qt override
        if event.button() is Qt.MouseButton.LeftButton:
            self._drag = None
            self.setCursor(Qt.CursorShape.OpenHandCursor)
            event.accept()
            return
        super().mouseReleaseEvent(event)

    def mouseDoubleClickEvent(self, event) -> None:  # noqa: N802 - Qt override
        position = event.position()
        if event.button() is Qt.MouseButton.LeftButton and self._inside_plot(
            position.x(), position.y()
        ):
            self._drag = None
            self.setCursor(Qt.CursorShape.OpenHandCursor)
            self.reset_zoom()
            event.accept()
            return
        super().mouseDoubleClickEvent(event)

    def leaveEvent(self, event) -> None:  # noqa: N802 - Qt override
        self.setCursor(Qt.CursorShape.OpenHandCursor)
        self._set_hover(None)

    def wheelEvent(self, event) -> None:  # noqa: N802 - Qt override
        position = event.position()
        if not self._inside_plot(position.x(), position.y()) or not self.has_data:
            super().wheelEvent(event)
            return
        # A trackpad slide carries pixels and no wheel angle: it pans, so the
        # content follows the fingers, and the wheel angle (when a device
        # reports both) does not additionally zoom.
        pixels = event.pixelDelta()
        if not pixels.isNull():
            if self._pan_pixels(pixels.x(), pixels.y()):
                event.accept()
                return
        delta = event.angleDelta().y()
        if delta == 0:
            event.ignore()
            return
        factor = 1 / 1.25 if delta > 0 else 1.25
        frame = self._frame
        width = frame.width if frame is not None else 1
        anchor_x = (position.x() - _MARGIN_LEFT) / max(1, width)
        if event.modifiers() & Qt.KeyboardModifier.ControlModifier:
            height = frame.height if frame is not None else 1
            anchor_y = 1 - (position.y() - _MARGIN_TOP) / max(1, height)
            self.zoom_y(factor, anchor_y)
        else:
            self.zoom_x(factor, anchor_x)
        event.accept()
