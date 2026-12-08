"""Display stage, segment 3: the current chart (pure Qt, no chart library).

Draws the min/max envelope of an :class:`EnvelopeBuffer` with ``QPainter``:
one translucent vertical band per bucket plus the (min+max)/2 mid line, grid,
engineering-unit tick labels (nA / µA / mA / A adaptive), grey markers for
gap buckets and a hover readout. The X axis is time relative to the
measurement start (``start_index / SAMPLE_RATE_HZ``); the visible window
follows the newest data automatically, the Y axis auto-ranges over the
visible buckets (linear or log; values <= 0 are clipped in log mode).

Buckets narrower than one pixel are aggregated into pixel columns before
drawing, so a full 100 s ring repaints in the same cost as a 1 s window.
"""

from __future__ import annotations

import math

from PyQt6.QtCore import QPoint, QRect, Qt
from PyQt6.QtGui import QColor, QPainter, QPen
from PyQt6.QtWidgets import QWidget

from egt.tools.ppk2.domain.model import SAMPLE_RATE_HZ
from egt.tools.ppk2.presentation.envelope import Bucket, EnvelopeBuffer

_MARGIN_LEFT = 74
_MARGIN_TOP = 12
_MARGIN_RIGHT = 16
_MARGIN_BOTTOM = 28
#: Buckets narrower than a pixel are merged into at most this many columns.
_MAX_COLUMNS = 2000

_BACKGROUND = QColor("#ffffff")
_ENVELOPE_FILL = QColor(9, 105, 218, 70)
_MID_LINE = QColor(9, 105, 218, 200)
_GAP_FILL = QColor(110, 119, 129, 70)
_GRID = QColor(0, 0, 0, 26)
_TEXT = QColor(60, 65, 70)
_PLACEHOLDER = QColor(110, 119, 129)
_HOVER_BOX = QColor(255, 255, 255, 235)
_HOVER_BORDER = QColor(110, 119, 129)


def format_current_ua(value_ua: float) -> str:
    """Format a current given in µA with an adaptive unit (nA/µA/mA/A)."""
    value = float(value_ua)
    sign = "-" if value < 0 else ""
    value = abs(value)
    if value >= 1_000_000:
        return f"{sign}{value / 1e6:.3g} A"
    if value >= 1_000:
        return f"{sign}{value / 1e3:.3g} mA"
    if value >= 1:
        return f"{sign}{value:.3g} µA"
    return f"{sign}{value * 1e3:.3g} nA"


def format_time_s(seconds: float) -> str:
    """Format a relative time with a precision that fits its magnitude."""
    seconds = max(0.0, float(seconds))
    if seconds < 1:
        return f"{seconds * 1e3:.0f} ms"
    if seconds < 10:
        return f"{seconds:.2f} s"
    if seconds < 60:
        return f"{seconds:.1f} s"
    minutes, rest = divmod(seconds, 60)
    return f"{int(minutes)}m{rest:04.1f}s"


class _Frame:
    """Geometry of the last paint; lets hover events map pixels back to data."""

    __slots__ = ("left", "top", "width", "height", "t0", "t1", "lo", "hi", "log")

    def __init__(
        self,
        left: int,
        top: int,
        width: int,
        height: int,
        t0: float,
        t1: float,
        lo: float,
        hi: float,
        log: bool,
    ) -> None:
        self.left = left
        self.top = top
        self.width = width
        self.height = height
        self.t0 = t0
        self.t1 = t1
        self.lo = lo
        self.hi = hi
        self.log = log


class PowerChart(QWidget):
    """Self-drawn current envelope chart. Consumes an EnvelopeBuffer only."""

    def __init__(self, parent: QWidget | None = None) -> None:
        super().__init__(parent)
        self._envelope: EnvelopeBuffer | None = None
        self._window_seconds: float | None = None  # None = show everything
        self._log_scale = False
        self._hover_pos: QPoint | None = None
        self._hover_readout = ""
        self._frame: _Frame | None = None
        self.setMinimumSize(240, 140)
        self.setMouseTracking(True)

    # ---- inputs ------------------------------------------------------------------

    def set_envelope(self, envelope: EnvelopeBuffer | None) -> None:
        """Bind the buffer to draw from (display only; it never owns the data)."""
        self._envelope = envelope
        self.update()

    def set_window_seconds(self, seconds: float | None) -> None:
        """Visible time span; ``None`` shows the whole retained buffer."""
        if seconds is not None and seconds <= 0:
            raise ValueError(f"window must be positive or None, got {seconds!r}")
        self._window_seconds = seconds
        self.update()

    def set_log_scale(self, enabled: bool) -> None:
        """Log Y axis; values <= 0 are clipped to the plot bottom."""
        self._log_scale = bool(enabled)
        self.update()

    def refresh(self) -> None:
        """Repaint after the envelope grew (the pane calls this per batch)."""
        self.update()

    def clear(self) -> None:
        """Forget the envelope and show the placeholder again."""
        self._envelope = None
        self._hover_readout = ""
        self._frame = None
        self.update()

    # ---- introspection -------------------------------------------------------------

    @property
    def has_data(self) -> bool:
        return self._envelope is not None and len(self._envelope.buckets) > 0

    @property
    def log_scale(self) -> bool:
        return self._log_scale

    @property
    def window_seconds(self) -> float | None:
        return self._window_seconds

    @property
    def hover_readout(self) -> str:
        """The hover readout text ('' when the cursor is outside the plot)."""
        return self._hover_readout

    # ---- painting ------------------------------------------------------------------

    def paintEvent(self, event) -> None:  # noqa: N802 - Qt override
        painter = QPainter(self)
        try:
            painter.fillRect(self.rect(), _BACKGROUND)
            buckets = self._visible_buckets()
            if not buckets:
                self._frame = None
                self._hover_readout = ""
                self._draw_placeholder(painter)
                return
            self._draw_plot(painter, buckets)
        finally:
            painter.end()

    def _visible_buckets(self) -> list[Bucket]:
        buffer = self._envelope
        first = buffer.first_index if buffer is not None else None
        if buffer is None or first is None:
            return []
        end = buffer.latest_index + 1
        if end <= first:
            return []
        if self._window_seconds is not None:
            start = max(first, end - int(self._window_seconds * SAMPLE_RATE_HZ))
        else:
            start = first
        return buffer.window(start, end)

    def _draw_placeholder(self, painter: QPainter) -> None:
        painter.setPen(QPen(_PLACEHOLDER))
        painter.drawText(self.rect(), Qt.AlignmentFlag.AlignCenter, "开始测量后显示电流曲线")

    def _draw_plot(self, painter: QPainter, buckets: list[Bucket]) -> None:
        left = _MARGIN_LEFT
        top = _MARGIN_TOP
        width = max(1, self.width() - left - _MARGIN_RIGHT)
        height = max(1, self.height() - top - _MARGIN_BOTTOM)
        assert self._envelope is not None
        step_s = self._envelope.bucket_samples / SAMPLE_RATE_HZ
        t0 = buckets[0].start_index / SAMPLE_RATE_HZ
        t1 = buckets[-1].start_index / SAMPLE_RATE_HZ + step_s
        if t1 <= t0:
            t1 = t0 + max(step_s, 1e-6)
        lo, hi = self._value_range(buckets)
        if lo is None or hi is None:
            self._frame = None
            self._draw_placeholder(painter)
            return
        frame = _Frame(left, top, width, height, t0, t1, lo, hi, self._log_scale)
        self._frame = frame

        self._draw_grid(painter, frame)
        self._draw_envelope(painter, frame, buckets)
        self._draw_axes(painter, frame)
        self._draw_hover(painter, frame)

    def _value_range(self, buckets: list[Bucket]) -> tuple[float | None, float | None]:
        lo: float | None = None
        hi: float | None = None
        for bucket in buckets:
            if bucket.is_gap:
                continue
            bmin, bmax = bucket.min_ua, bucket.max_ua
            if self._log_scale:
                bmin = bmin if bmin is not None and bmin > 0 else None
                bmax = bmax if bmax is not None and bmax > 0 else None
            if bmin is not None and (lo is None or bmin < lo):
                lo = bmin
            if bmax is not None and (hi is None or bmax > hi):
                hi = bmax
        if lo is None or hi is None:
            return (None, None)
        if self._log_scale:
            if hi <= lo:
                lo, hi = lo / 10.0, hi * 10.0
        elif hi <= lo:
            pad = max(abs(hi) * 0.05, 1.0)
            lo, hi = lo - pad, hi + pad
        return (lo, hi)

    def _y_pixel(self, value: float, frame: _Frame) -> int:
        if frame.log:
            rlo = math.log10(max(frame.lo, 1e-12))
            rhi = math.log10(max(frame.hi, frame.lo * 10.0))
            rv = math.log10(value) if value > 0 else rlo
            frac = (rv - rlo) / (rhi - rlo) if rhi > rlo else 0.0
        else:
            span = frame.hi - frame.lo
            frac = (value - frame.lo) / span if span > 0 else 0.5
        frac = min(1.0, max(0.0, frac))
        return int(frame.top + frame.height - frac * frame.height)

    def _x_pixel(self, t: float, frame: _Frame) -> int:
        span = frame.t1 - frame.t0
        frac = (t - frame.t0) / span if span > 0 else 0.0
        return int(frame.left + frac * frame.width)

    def _draw_grid(self, painter: QPainter, frame: _Frame) -> None:
        painter.setPen(QPen(_GRID))
        values = self._y_ticks(frame)
        for value in values:
            y = self._y_pixel(value, frame)
            painter.drawLine(frame.left, y, frame.left + frame.width, y)
        for i in range(5):
            t = frame.t0 + (frame.t1 - frame.t0) * i / 4
            x = self._x_pixel(t, frame)
            painter.drawLine(x, frame.top, x, frame.top + frame.height)

    def _y_ticks(self, frame: _Frame) -> list[float]:
        if frame.log:
            ticks: list[float] = []
            exponent = math.floor(math.log10(max(frame.lo, 1e-12)))
            top_exponent = math.ceil(math.log10(max(frame.hi, frame.lo * 10.0)))
            for e in range(exponent, top_exponent + 1):
                ticks.append(10.0**e)
            if len(ticks) < 2:  # less than one decade visible: add multiples
                base = 10.0**exponent
                ticks = [base * k for k in range(1, 10)]
            return [t for t in ticks if frame.lo <= t <= frame.hi] or [frame.lo, frame.hi]
        return [frame.lo + (frame.hi - frame.lo) * i / 4 for i in range(5)]

    def _draw_envelope(self, painter: QPainter, frame: _Frame, buckets: list[Bucket]) -> None:
        columns = self._aggregate(buckets, frame.width)
        painter.setPen(Qt.PenStyle.NoPen)
        for _start_index, bmin, bmax, is_gap in columns:
            x = self._x_pixel(_start_index / SAMPLE_RATE_HZ, frame)
            if is_gap or bmin is None or bmax is None:
                painter.fillRect(x, frame.top, 1, frame.height, _GAP_FILL)
                continue
            y_top = self._y_pixel(bmax, frame)
            y_bottom = self._y_pixel(bmin, frame)
            painter.fillRect(x, y_top, 1, max(1, y_bottom - y_top + 1), _ENVELOPE_FILL)
            mid = (bmin + bmax) / 2.0
            painter.fillRect(x, self._y_pixel(mid, frame), 1, 1, _MID_LINE)

    def _aggregate(
        self, buckets: list[Bucket], width: int
    ) -> list[tuple[int, float | None, float | None, bool]]:
        """Merge buckets narrower than a pixel into at most ``width`` columns.

        Each column keeps the union min/max of its buckets, so spikes survive
        aggregation. Returns rows of (bucket_start_index, min, max, gap).
        """
        count = len(buckets)
        if count <= width:
            return [(b.start_index, b.min_ua, b.max_ua, b.is_gap) for b in buckets]
        size = min(width, _MAX_COLUMNS)
        mins: list[float | None] = [None] * size
        maxs: list[float | None] = [None] * size
        gaps = [True] * size
        starts: list[int | None] = [None] * size
        for i, bucket in enumerate(buckets):
            column = i * size // count
            gaps[column] = gaps[column] and bucket.is_gap
            if starts[column] is None:
                starts[column] = bucket.start_index
            if not bucket.is_gap and bucket.min_ua is not None and bucket.max_ua is not None:
                mins[column] = (
                    bucket.min_ua if mins[column] is None else min(mins[column], bucket.min_ua)
                )
                maxs[column] = (
                    bucket.max_ua if maxs[column] is None else max(maxs[column], bucket.max_ua)
                )
        return [
            (starts[column] or 0, mins[column], maxs[column], gaps[column])
            for column in range(size)
            if starts[column] is not None
        ]

    def _draw_axes(self, painter: QPainter, frame: _Frame) -> None:
        painter.setPen(QPen(_TEXT))
        font_metrics = painter.fontMetrics()
        for value in self._y_ticks(frame):
            label = format_current_ua(value)
            y = self._y_pixel(value, frame)
            painter.drawText(
                QRect(0, y - font_metrics.height() // 2, frame.left - 6, font_metrics.height()),
                Qt.AlignmentFlag.AlignRight | Qt.AlignmentFlag.AlignVCenter,
                label,
            )
        for i in range(5):
            t = frame.t0 + (frame.t1 - frame.t0) * i / 4
            x = self._x_pixel(t, frame)
            label = format_time_s(t)
            painter.drawText(
                QRect(x - 30, frame.top + frame.height + 4, 60, font_metrics.height()),
                Qt.AlignmentFlag.AlignCenter,
                label,
            )

    # ---- hover -----------------------------------------------------------------------

    def mouseMoveEvent(self, event) -> None:  # noqa: N802 - Qt override
        self._set_hover(event.position().toPoint())

    def leaveEvent(self, event) -> None:  # noqa: N802 - Qt override
        self._set_hover(None)

    def _set_hover(self, pos: QPoint | None) -> None:
        self._hover_pos = pos
        self._update_hover_readout()
        self.update()

    def _update_hover_readout(self) -> None:
        frame = self._frame
        pos = self._hover_pos
        if frame is None or pos is None:
            self._hover_readout = ""
            return
        if not (
            frame.left <= pos.x() <= frame.left + frame.width
            and frame.top <= pos.y() <= frame.top + frame.height
        ):
            self._hover_readout = ""
            return
        t = frame.t0 + (pos.x() - frame.left) / frame.width * (frame.t1 - frame.t0)
        index = int(t * SAMPLE_RATE_HZ)
        assert self._envelope is not None
        bucket = self._envelope.bucket_at(index)
        if bucket is None or bucket.is_gap:
            self._hover_readout = f"t={format_time_s(t)}  数据缺失"
        else:
            low = format_current_ua(bucket.min_ua or 0.0)
            high = format_current_ua(bucket.max_ua or 0.0)
            self._hover_readout = f"t={format_time_s(t)}  {low}–{high}"

    def _draw_hover(self, painter: QPainter, frame: _Frame) -> None:
        self._update_hover_readout()
        text = self._hover_readout
        if not text:
            return
        pos = self._hover_pos
        if pos is None:
            return
        metrics = painter.fontMetrics()
        box_w = metrics.horizontalAdvance(text) + 12
        box_h = metrics.height() + 8
        x = min(pos.x() + 12, frame.left + frame.width - box_w)
        y = max(frame.top + 4, pos.y() - box_h - 6)
        painter.setPen(QPen(_HOVER_BORDER))
        painter.fillRect(int(x), int(y), box_w, box_h, _HOVER_BOX)
        painter.drawRect(int(x), int(y), box_w, box_h)
        painter.setPen(QPen(_TEXT))
        painter.drawText(
            QRect(int(x) + 6, int(y) + 4, box_w - 8, box_h - 6),
            Qt.AlignmentFlag.AlignLeft | Qt.AlignmentFlag.AlignVCenter,
            text,
        )
