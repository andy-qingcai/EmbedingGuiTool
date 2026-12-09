"""LineChart tests: rendering, colours, hidden traces, zoom, pan, hover, repaint cost.

Mouse events are built and sent directly (``QApplication.sendEvent``): the
offscreen platform's cursor-based ``qtbot.mouseMove`` is unreliable there, and
these tests must drive exactly the handlers a real mouse drives.
"""

from __future__ import annotations

import math
import time

import numpy as np
import pytest
from PyQt6.QtCore import QEvent, QPoint, QPointF, Qt
from PyQt6.QtGui import (
    QColor,
    QMouseEvent,
    QNativeGestureEvent,
    QPointingDevice,
    QWheelEvent,
)
from PyQt6.QtWidgets import QApplication, QWidget

from egt.tools.plot.domain.store import SeriesStore
from egt.tools.plot.presentation.chart import (
    _MARGIN_BOTTOM,
    _MARGIN_LEFT,
    _MARGIN_RIGHT,
    _MARGIN_TOP,
    _MAX_DRAWN_COLUMNS,
    MIN_SPAN,
    PALETTE,
    LineChart,
    Trace,
    format_time_ns,
    format_value,
    palette_color,
)

pytestmark = pytest.mark.gui

SIZE = (420, 260)
_RED = QColor("#cf222e")
_BLUE = QColor("#0969da")
_GREEN = QColor("#1a7f37")
_T0 = 1_700_000_000_000_000_000


# ---- helpers ----------------------------------------------------------------------


def grab_pixels(widget: QWidget) -> np.ndarray:
    """The rendered widget as an ``(height, width, channels)`` byte array."""
    image = widget.grab().toImage()
    channels = image.bytesPerLine() // image.width()
    raw = np.frombuffer(image.constBits().asarray(image.sizeInBytes()), dtype=np.uint8)
    # The copy is load-bearing: the buffer aliases the offscreen backing store.
    rows = raw.reshape(image.height(), image.bytesPerLine())[:, : image.width() * channels]
    return rows.reshape(image.height(), image.width(), channels).copy()


def positions(pixels: np.ndarray, color: QColor) -> tuple[np.ndarray, np.ndarray]:
    """``(ys, xs)`` of every pixel drawn in exactly ``color`` (BGR byte order)."""
    wanted = np.array([color.blue(), color.green(), color.red()], dtype=np.uint8)
    assert pixels.shape[2] == 4
    mask = np.all(pixels[:, :, :3] == wanted, axis=2)
    return np.nonzero(mask)


def count_color(pixels: np.ndarray, color: QColor) -> int:
    ys, _xs = positions(pixels, color)
    return int(len(ys))


def make_store(columns: dict[str, list[float]], *, max_rows: int = 200_000) -> SeriesStore:
    store = SeriesStore(max_rows=max_rows)
    count = len(next(iter(columns.values())))
    store.extend(0, [_T0 + index * 1_000_000 for index in range(count)], columns)
    return store


def make_chart(
    qtbot,
    store: SeriesStore | None = None,
    traces: list[Trace] | None = None,
    size: tuple[int, int] = SIZE,
) -> LineChart:
    chart = LineChart()
    qtbot.addWidget(chart)
    chart.resize(*size)
    chart.set_traces(traces or [])
    chart.set_store(store)
    return chart


def plot_width(chart: LineChart) -> int:
    return max(1, chart.width() - _MARGIN_LEFT - _MARGIN_RIGHT)


def plot_height(chart: LineChart) -> int:
    return max(1, chart.height() - _MARGIN_TOP - _MARGIN_BOTTOM)


def send_mouse(
    chart: LineChart,
    kind: QEvent.Type,
    pos: QPoint,
    *,
    button: Qt.MouseButton = Qt.MouseButton.LeftButton,
    buttons: Qt.MouseButton | None = None,
    modifiers: Qt.KeyboardModifier = Qt.KeyboardModifier.NoModifier,
) -> None:
    pressed = button if kind == QEvent.Type.MouseButtonPress else buttons
    event = QMouseEvent(
        kind,
        QPointF(pos),
        QPointF(chart.mapToGlobal(pos)),
        button,
        pressed if pressed is not None else Qt.MouseButton.NoButton,
        modifiers,
    )
    QApplication.sendEvent(chart, event)


def hover(chart: LineChart, pos: QPoint) -> None:
    send_mouse(chart, QEvent.Type.MouseMove, pos, button=Qt.MouseButton.NoButton)


def wheel(chart: LineChart, pos: QPoint, delta: int, *, ctrl: bool = False) -> None:
    modifiers = Qt.KeyboardModifier.ControlModifier if ctrl else Qt.KeyboardModifier.NoModifier
    event = QWheelEvent(
        QPointF(pos),
        QPointF(chart.mapToGlobal(pos)),
        QPoint(0, 0),
        QPoint(0, delta),
        Qt.MouseButton.NoButton,
        modifiers,
        Qt.ScrollPhase.NoScrollPhase,
        False,
    )
    QApplication.sendEvent(chart, event)


def pixel_wheel(
    chart: LineChart, pos: QPoint, dx: int, dy: int = 0, *, angle: int = 0
) -> None:
    """A trackpad-style wheel event: pixel deltas, usually with no wheel angle."""
    event = QWheelEvent(
        QPointF(pos),
        QPointF(chart.mapToGlobal(pos)),
        QPoint(dx, dy),
        QPoint(0, angle),
        Qt.MouseButton.NoButton,
        Qt.KeyboardModifier.NoModifier,
        Qt.ScrollPhase.NoScrollPhase,
        False,
    )
    QApplication.sendEvent(chart, event)


def native_gesture(
    chart: LineChart,
    kind: Qt.NativeGestureType,
    pos: QPoint,
    *,
    value: float = 0.0,
    delta: QPointF | None = None,
) -> None:
    """Send the platform gesture a trackpad produces (pinch / two-finger pan)."""
    event = QNativeGestureEvent(
        kind,
        QPointingDevice.primaryPointingDevice(),
        2,
        QPointF(pos),
        QPointF(pos),
        QPointF(chart.mapToGlobal(pos)),
        value,
        delta if delta is not None else QPointF(),
    )
    QApplication.sendEvent(chart, event)


def double_click(chart: LineChart, pos: QPoint) -> None:
    send_mouse(
        chart,
        QEvent.Type.MouseButtonDblClick,
        pos,
        button=Qt.MouseButton.LeftButton,
        buttons=Qt.MouseButton.LeftButton,
    )


def drag(chart: LineChart, start: QPoint, end: QPoint) -> None:
    send_mouse(chart, QEvent.Type.MouseButtonPress, start)
    send_mouse(
        chart,
        QEvent.Type.MouseMove,
        end,
        button=Qt.MouseButton.NoButton,
        buttons=Qt.MouseButton.LeftButton,
    )
    send_mouse(chart, QEvent.Type.MouseButtonRelease, end, button=Qt.MouseButton.NoButton)


def centre(chart: LineChart) -> QPoint:
    return QPoint(_MARGIN_LEFT + plot_width(chart) // 2, _MARGIN_TOP + plot_height(chart) // 2)


# ---- formatting ---------------------------------------------------------------------


class TestFormatting:
    def test_values_keep_six_significant_digits(self) -> None:
        assert format_value(25.3) == "25.3"
        assert format_value(1 / 3) == "0.333333"
        assert format_value(1e-7) == "1e-07"
        assert format_value(-1_234_567.0) == "-1234567"
        assert format_value(0) == "0"

    def test_time_is_local_clock_text_or_empty(self) -> None:
        assert format_time_ns(None) == ""
        assert format_time_ns(0) == ""
        text = format_time_ns(1_700_000_000_123_000_000)
        assert len(text) == 12 and text[2] == ":" and text[8] == "."


class TestPalette:
    def test_colours_cycle_through_the_palette(self) -> None:
        assert palette_color(0) == QColor(PALETTE[0])
        assert palette_color(len(PALETTE)) == palette_color(0)
        assert len(set(PALETTE)) == len(PALETTE)


# ---- rendering ----------------------------------------------------------------------


class TestRendering:
    def test_no_store_shows_the_placeholder(self, qtbot) -> None:
        chart = make_chart(qtbot)
        assert not chart.has_data
        assert chart.grab().toImage().size().width() == SIZE[0]
        assert chart.hover_text == ""
        assert chart.range_x() == (0.0, 0.0)

    def test_empty_store_shows_the_placeholder(self, qtbot) -> None:
        chart = make_chart(qtbot, SeriesStore(), [Trace("a", _RED)])
        assert not chart.has_data
        chart.grab()

    def test_visible_series_is_drawn_in_its_colour(self, qtbot) -> None:
        chart = make_chart(qtbot, make_store({"a": [1.0, 2.0, 3.0]}), [Trace("a", _RED)])
        chart.show_all()
        assert count_color(grab_pixels(chart), _RED) > 0
        assert count_color(grab_pixels(chart), _BLUE) == 0

    def test_hidden_series_is_not_drawn(self, qtbot) -> None:
        store = make_store({"a": [1.0, 2.0, 3.0], "b": [3.0, 2.0, 1.0]})
        chart = make_chart(qtbot, store, [Trace("a", _RED), Trace("b", _BLUE, visible=False)])
        chart.show_all()
        pixels = grab_pixels(chart)
        assert count_color(pixels, _RED) > 0
        assert count_color(pixels, _BLUE) == 0

    def test_each_series_uses_its_own_colour(self, qtbot) -> None:
        store = make_store({"a": [1.0, 2.0, 3.0], "b": [3.0, 2.0, 1.0]})
        chart = make_chart(qtbot, store, [Trace("a", _RED), Trace("b", _GREEN)])
        chart.show_all()
        pixels = grab_pixels(chart)
        assert count_color(pixels, _RED) > 0
        assert count_color(pixels, _GREEN) > 0

    def test_series_without_rows_draws_nothing(self, qtbot) -> None:
        chart = make_chart(qtbot, make_store({"a": [1.0, 2.0]}), [Trace("missing", _RED)])
        chart.show_all()
        assert count_color(grab_pixels(chart), _RED) == 0

    def test_everything_hidden_says_so_and_keeps_the_store(self, qtbot) -> None:
        store = make_store({"a": [1.0, 2.0]})
        chart = make_chart(qtbot, store, [Trace("a", _RED, visible=False)])
        chart.show_all()
        assert count_color(grab_pixels(chart), _RED) == 0
        assert chart.has_data
        assert chart.range_x() == (0.0, 2.0)

    def test_constant_series_lies_in_the_middle_of_the_plot(self, qtbot) -> None:
        chart = make_chart(qtbot, make_store({"a": [5.0] * 200}), [Trace("a", _RED)])
        chart.show_all()
        ys, _xs = positions(grab_pixels(chart), _RED)
        middle = _MARGIN_TOP + plot_height(chart) / 2
        assert len(ys) > 100
        assert float(np.abs(ys - middle).max()) <= 3.0

    def test_y_axis_follows_the_rows_in_view(self, qtbot) -> None:
        """Rows 0..99 are 0, rows 100..199 are 100: zooming in re-ranges Y."""
        store = make_store({"a": [0.0] * 100 + [100.0] * 100})
        chart = make_chart(qtbot, store, [Trace("a", _RED)])
        chart.show_all()
        pixels = grab_pixels(chart)
        lo, hi = chart.range_y()
        assert lo is not None and hi is not None and lo < 0 < 100 < hi
        ys, _xs = positions(pixels, _RED)
        top, bottom = _MARGIN_TOP, _MARGIN_TOP + plot_height(chart)
        assert float(ys.min()) < top + plot_height(chart) * 0.2  # the 100s near the top
        assert float(ys.max()) > bottom - plot_height(chart) * 0.2  # the 0s near the bottom

        chart.scroll_to(0)
        chart.zoom_x(0.25, anchor=0.0)  # rows [0, 50): all zero
        assert chart.range_x() == (0.0, 50.0)
        pixels = grab_pixels(chart)
        lo_zoomed, hi_zoomed = chart.range_y()
        assert lo_zoomed is not None and hi_zoomed is not None
        assert lo_zoomed < 0 < hi_zoomed and hi_zoomed < 50
        ys, _xs = positions(pixels, _RED)
        middle = _MARGIN_TOP + plot_height(chart) / 2
        assert float(np.abs(ys - middle).max()) <= 3.0

    def test_gap_breaks_the_line_instead_of_bridging_it(self, qtbot) -> None:
        solid = make_chart(qtbot, make_store({"a": [1.0] * 9}), [Trace("a", _RED)])
        solid.show_all()
        broken = make_chart(
            qtbot,
            make_store({"a": [1.0, 1.0, math.nan, 1.0, 1.0, math.nan, 1.0, 1.0, 1.0]}),
            [Trace("a", _RED)],
        )
        broken.show_all()
        assert count_color(grab_pixels(broken), _RED) < count_color(grab_pixels(solid), _RED)

    def test_narrow_rows_are_aggregated_and_lone_spikes_survive(self, qtbot) -> None:
        # 50 000 rows over about 330 pixel columns: some 150 rows fall into each
        # column, so a spike shares its column with 149 baseline values. Only
        # that column's min-max shows it: a vertical line of its own.
        spikes = (5_000, 20_000, 35_000)
        values = [0.0] * 50_000
        for index in spikes:
            values[index] = 100.0
        store = make_store({"a": values})
        chart = make_chart(qtbot, store, [Trace("a", _RED)])
        chart.show_all()
        ys, xs = positions(grab_pixels(chart), _RED)
        height = plot_height(chart)
        high = ys < _MARGIN_TOP + height * 0.25
        assert float(ys.min()) < _MARGIN_TOP + height * 0.25  # the spikes reach up here
        assert float(ys.max()) > _MARGIN_TOP + height * 0.75  # the baseline lies down here
        high_columns = sorted(set(xs[high].tolist()))
        # The columns the spikes are drawn in, computed the way the chart maps
        # a slot to its pixel column: high pixels belong there and nowhere else.
        frame = chart._frame
        assert frame is not None
        start, end = chart.range_x()
        count = end - start
        slots = min(_MAX_DRAWN_COLUMNS, frame.width, count)
        spike_columns = {
            chart._row_pixel(start + (slot + 0.5) * count / slots - 0.5, frame)
            for slot, column in enumerate(store.aggregate("a", int(start), int(end), slots))
            if column is not None and column[3] == 100.0
        }
        assert len(spike_columns) == 3 and high_columns  # a 1.4 px pen touches its neighbours
        assert all(any(abs(x - spike) <= 1 for spike in spike_columns) for x in high_columns)
        # every pixel column of the plot carries the series: no column is skipped
        columns_drawn = len(set(xs.tolist()))
        assert columns_drawn >= plot_width(chart) - 3

    def test_evicted_rows_keep_their_indices_on_the_axis(self, qtbot) -> None:
        store = SeriesStore(max_rows=64)
        store.extend(0, [_T0] * 100, {"a": [1.0] * 100})
        chart = make_chart(qtbot, store, [Trace("a", _RED)])
        chart.show_all()
        first, end = chart.range_x()
        assert first == store.first_index and end == 100.0 and first > 0


# ---- window -------------------------------------------------------------------------


class TestWindow:
    def test_window_shows_the_newest_rows(self, qtbot) -> None:
        chart = make_chart(qtbot, make_store({"a": [1.0] * 2000}), [Trace("a", _RED)])
        chart.show_window(100)
        assert chart.range_x() == (1900.0, 2000.0)
        assert chart.following and chart.window_points == 100 and not chart.follow_all

    def test_window_wider_than_the_store_shows_everything(self, qtbot) -> None:
        chart = make_chart(qtbot, make_store({"a": [1.0] * 50}), [Trace("a", _RED)])
        chart.show_window(1000)
        assert chart.range_x() == (0.0, 50.0)

    def test_show_all_and_back(self, qtbot) -> None:
        chart = make_chart(qtbot, make_store({"a": [1.0] * 2000}), [Trace("a", _RED)])
        chart.show_all()
        assert chart.range_x() == (0.0, 2000.0) and chart.follow_all
        chart.show_window(10)
        assert chart.range_x() == (1990.0, 2000.0)

    def test_window_must_be_positive(self, qtbot) -> None:
        chart = make_chart(qtbot)
        with pytest.raises(ValueError):
            chart.show_window(0)

    def test_following_grows_with_the_store(self, qtbot) -> None:
        store = make_store({"a": [1.0] * 100})
        chart = make_chart(qtbot, store, [Trace("a", _RED)])
        chart.show_all()
        store.extend(100, [_T0 + index for index in range(20)], {"a": [1.0] * 20})
        chart.refresh()
        assert chart.range_x() == (0.0, 120.0)


# ---- zoom and pan -------------------------------------------------------------------


class TestZoomAndPan:
    def test_wheel_zooms_x_around_the_cursor_and_stops_following(self, qtbot) -> None:
        chart = make_chart(qtbot, make_store({"a": [1.0] * 1000}), [Trace("a", _RED)])
        told: list[bool] = []
        chart.set_follow_listener(told.append)
        chart.show_all()
        chart.grab()
        wheel(chart, centre(chart), 120)
        assert chart.range_x() == (100.0, 900.0)
        assert not chart.following
        assert told == [False]

    def test_zoom_anchored_at_an_edge_stays_inside_the_rows(self, qtbot) -> None:
        chart = make_chart(qtbot, make_store({"a": [1.0] * 1000}), [Trace("a", _RED)])
        chart.show_all()
        chart.zoom_x(0.8, anchor=0.0)
        assert chart.range_x() == (0.0, 800.0)
        chart.show_all()
        chart.zoom_x(0.8, anchor=1.0)
        assert chart.range_x() == (200.0, 1000.0)

    def test_zooming_out_past_the_end_shows_everything(self, qtbot) -> None:
        chart = make_chart(qtbot, make_store({"a": [1.0] * 1000}), [Trace("a", _RED)])
        chart.show_window(100)
        chart.zoom_x(1.25, anchor=0.5)
        assert chart.range_x() == (875.0, 1000.0)
        chart.zoom_x(100.0, anchor=0.5)
        assert chart.range_x() == (0.0, 1000.0)
        assert not chart.following  # only the follow control resumes following

    def test_zooming_in_stops_at_the_minimum_span(self, qtbot) -> None:
        chart = make_chart(qtbot, make_store({"a": [1.0] * 1000}), [Trace("a", _RED)])
        chart.show_all()
        for _ in range(40):
            chart.zoom_x(0.1, anchor=0.5)
        x0, x1 = chart.range_x()
        assert x1 - x0 == pytest.approx(MIN_SPAN)

    def test_scroll_to_moves_the_range_keeping_its_span(self, qtbot) -> None:
        chart = make_chart(qtbot, make_store({"a": [1.0] * 1000}), [Trace("a", _RED)])
        chart.show_all()
        chart.zoom_x(0.8, anchor=0.5)  # (100, 900)
        chart.scroll_to(0)
        assert chart.range_x() == (0.0, 800.0)
        chart.scroll_to(500)  # clamped to the end
        assert chart.range_x() == (200.0, 1000.0)
        assert not chart.following

    def test_dragging_pans_x_by_the_dragged_distance(self, qtbot) -> None:
        chart = make_chart(qtbot, make_store({"a": [1.0] * 1000}), [Trace("a", _RED)])
        chart.show_all()
        chart.zoom_x(0.8, anchor=0.0)  # (0, 800)
        chart.scroll_to(100)  # (100, 900)
        chart.grab()
        start = centre(chart)
        drag(chart, start, QPoint(start.x() + 40, start.y()))
        expected = 100 - 40 / plot_width(chart) * 800
        assert chart.range_x()[0] == pytest.approx(expected)
        assert not chart.following

    def test_dragging_vertically_makes_y_manual(self, qtbot) -> None:
        store = make_store({"a": [0.0, 50.0, 100.0, 50.0] * 10})
        chart = make_chart(qtbot, store, [Trace("a", _RED)])
        chart.show_all()
        chart.grab()
        assert chart.y_auto
        before = chart.range_y()
        assert before is not None
        start = centre(chart)
        drag(chart, start, QPoint(start.x(), start.y() + 20))
        assert not chart.y_auto
        after = chart.range_y()
        assert after is not None and after[0] > before[0]  # content moved down
        assert after[1] - after[0] == pytest.approx(before[1] - before[0])

    def test_ctrl_wheel_zooms_y_and_reset_restores_the_automatic_view(self, qtbot) -> None:
        chart = make_chart(qtbot, make_store({"a": list(range(100))}), [Trace("a", _RED)])
        chart.show_all()
        chart.grab()
        before = chart.range_y()
        assert before is not None
        wheel(chart, centre(chart), 120, ctrl=True)
        after = chart.range_y()
        assert after is not None
        assert after[1] - after[0] < (before[1] - before[0]) * 0.9
        assert chart.following  # a Y zoom does not touch the X view
        wheel(chart, centre(chart), -120)  # X zoom: now not following
        assert not chart.following
        chart.reset_zoom()
        assert chart.y_auto and chart.following
        assert chart.range_x() == (0.0, 100.0)

    @pytest.mark.parametrize("factor", [0, -1, float("nan"), float("inf")], ids=repr)
    def test_zoom_y_ignores_a_factor_that_is_not_a_positive_finite_number(
        self, qtbot, factor
    ) -> None:
        chart = make_chart(qtbot, make_store({"a": list(range(100))}), [Trace("a", _RED)])
        chart.show_all()
        chart.grab()
        before = chart.range_y()
        assert before is not None
        chart.zoom_y(factor)
        assert chart.range_y() == before and chart.y_auto

    def test_follow_off_freezes_the_range_as_new_rows_arrive(self, qtbot) -> None:
        store = make_store({"a": [1.0] * 100})
        chart = make_chart(qtbot, store, [Trace("a", _RED)])
        chart.show_all()
        chart.set_follow(False)
        store.extend(100, [_T0 + 1], {"a": [1.0]})
        chart.refresh()
        assert chart.range_x() == (0.0, 100.0)
        chart.set_follow(True)
        assert chart.range_x() == (0.0, 101.0)

    def test_freeze_holds_the_view_and_unfreeze_resumes_following(self, qtbot) -> None:
        store = make_store({"a": [1.0] * 100})
        chart = make_chart(qtbot, store, [Trace("a", _RED)])
        chart.show_all()
        chart.freeze()
        chart.freeze()  # idempotent
        assert not chart.following
        store.extend(100, [_T0 + 1], {"a": [1.0]})
        chart.refresh()
        assert chart.range_x() == (0.0, 100.0)
        chart.unfreeze()
        assert chart.following
        assert chart.range_x() == (0.0, 101.0)
        chart.unfreeze()  # nothing left to resume: no error, still following
        assert chart.following

    def test_freeze_keeps_a_view_that_was_panned(self, qtbot) -> None:
        chart = make_chart(qtbot, make_store({"a": [1.0] * 1000}), [Trace("a", _RED)])
        chart.show_all()
        chart.zoom_x(0.5, anchor=0.0)  # (0, 500), not following
        chart.freeze()
        chart.unfreeze()
        assert not chart.following
        assert chart.range_x() == (0.0, 500.0)

    @pytest.mark.parametrize(
        "choose",
        [
            pytest.param(lambda chart: chart.zoom_x(0.5), id="zoom"),
            pytest.param(lambda chart: chart.scroll_to(100), id="scroll"),
            pytest.param(lambda chart: chart.set_follow(False), id="follow-off"),
            pytest.param(
                lambda chart: drag(chart, centre(chart), centre(chart) + QPoint(-40, 0)),
                id="drag",
            ),
        ],
    )
    def test_a_view_chosen_while_frozen_is_kept_when_the_view_thaws(
        self, qtbot, choose
    ) -> None:
        # Pausing holds the picture; looking at something in it (a zoom, a
        # drag, a scroll) is a choice of view, and ending the pause keeps it.
        store = make_store({"a": [1.0] * 1000})
        chart = make_chart(qtbot, store, [Trace("a", _RED)])
        chart.show_all()
        chart.grab()  # a frame, for the drag
        chart.freeze()
        choose(chart)
        chosen = chart.range_x()
        store.extend(1000, [_T0 + index * 1_000_000 for index in range(100)], {"a": [1.0] * 100})
        chart.refresh()
        chart.unfreeze()
        assert not chart.following
        assert chart.range_x() == chosen  # not jumped to the newest rows

    def test_resetting_the_view_while_frozen_follows_after_the_thaw(self, qtbot) -> None:
        chart = make_chart(qtbot, make_store({"a": [1.0] * 1000}), [Trace("a", _RED)])
        chart.show_all()
        chart.set_follow(False)  # following was off when the view froze
        chart.freeze()
        chart.reset_zoom()  # ...and the user asks for the automatic view meanwhile
        chart.unfreeze()
        assert chart.following

    def test_follow_listener_hears_each_change_once(self, qtbot) -> None:
        chart = make_chart(qtbot, make_store({"a": [1.0] * 100}), [Trace("a", _RED)])
        told: list[bool] = []
        chart.set_follow_listener(told.append)
        chart.zoom_x(0.5)
        chart.zoom_x(0.5)
        chart.set_follow(False)
        chart.set_follow(True)
        chart.set_follow(True)
        assert told == [False, True]
        chart.set_follow_listener(None)
        chart.set_follow(False)
        assert told == [False, True]

    def test_interaction_on_an_empty_chart_does_nothing(self, qtbot) -> None:
        chart = make_chart(qtbot)
        chart.zoom_x(0.5)
        chart.scroll_to(10)
        wheel(chart, centre(chart), 120)
        wheel(chart, centre(chart), 120, ctrl=True)
        chart.grab()
        drag(chart, centre(chart), QPoint(10, 10))
        assert chart.range_x() == (0.0, 0.0)
        assert chart.y_auto and chart.following


# ---- trackpad and native gestures -----------------------------------------------------
# A trackpad's two-finger slide is a wheel event with only pixel deltas; the
# pinch and pan gestures arrive as native gesture events. Both must move the
# view the way the equivalent mouse drag does (content follows the fingers).


class TestTrackpadAndGestures:
    def test_a_horizontal_pixel_slide_pans_x_without_zooming(self, qtbot) -> None:
        chart = make_chart(qtbot, make_store({"a": [1.0] * 1000}), [Trace("a", _RED)])
        chart.show_window(200)  # (800, 1000), following
        chart.grab()
        x0, x1 = chart.range_x()
        before_y = chart.range_y()
        pixel_wheel(chart, centre(chart), 40)
        after_x0, after_x1 = chart.range_x()
        assert after_x1 - after_x0 == pytest.approx(x1 - x0)  # no zoom
        assert after_x0 == pytest.approx(x0 - 40 / plot_width(chart) * (x1 - x0))
        assert not chart.following
        assert chart.range_y() == before_y  # a pan keeps the vertical range in place

    def test_a_vertical_pixel_slide_pans_y_and_makes_it_manual(self, qtbot) -> None:
        chart = make_chart(
            qtbot, make_store({"a": [float(row) for row in range(100)]}), [Trace("a", _RED)]
        )
        chart.show_window(200)
        chart.grab()
        before = chart.range_y()
        assert before is not None and chart.y_auto
        pixel_wheel(chart, centre(chart), 0, 20)
        after = chart.range_y()
        assert not chart.y_auto
        assert after is not None
        assert after[1] - after[0] == pytest.approx(before[1] - before[0])
        assert after[0] == pytest.approx(
            before[0] + 20 / plot_height(chart) * (before[1] - before[0])
        )

    def test_a_pinch_zooms_x_around_the_gesture(self, qtbot) -> None:
        chart = make_chart(qtbot, make_store({"a": [1.0] * 1000}), [Trace("a", _RED)])
        chart.show_all()
        chart.grab()
        position = centre(chart)
        anchor = (position.x() - _MARGIN_LEFT) / plot_width(chart)
        native_gesture(chart, Qt.NativeGestureType.ZoomNativeGesture, position, value=0.25)
        x0, x1 = chart.range_x()
        assert x1 - x0 == pytest.approx(800.0)  # 1 / (1 + 0.25) of the span
        assert x0 == pytest.approx(1000 * anchor - 1000 * anchor * 0.8)
        assert x1 == pytest.approx(1000 * anchor + (1000 - 1000 * anchor) * 0.8)
        assert not chart.following
        before = chart.range_x()
        native_gesture(
            chart, Qt.NativeGestureType.ZoomNativeGesture, position, value=float("nan")
        )
        assert chart.range_x() == before  # an ill-finite value changes nothing

    def test_pixels_win_over_a_wheel_angle_on_the_same_event(self, qtbot) -> None:
        # A device may report both: the pixels pan, the angle does not zoom too.
        chart = make_chart(qtbot, make_store({"a": [1.0] * 1000}), [Trace("a", _RED)])
        chart.show_window(200)
        chart.grab()
        x0, x1 = chart.range_x()
        pixel_wheel(chart, centre(chart), 40, angle=120)
        after_x0, after_x1 = chart.range_x()
        assert after_x1 - after_x0 == pytest.approx(x1 - x0)
        assert after_x0 == pytest.approx(x0 - 40 / plot_width(chart) * (x1 - x0))

    def test_gestures_and_pixel_wheels_on_an_empty_chart_do_nothing(self, qtbot) -> None:
        chart = make_chart(qtbot)
        chart.grab()  # no frame either: the placeholder is all there is
        position = centre(chart)
        pixel_wheel(chart, position, 40)
        native_gesture(chart, Qt.NativeGestureType.ZoomNativeGesture, position, value=0.5)
        native_gesture(
            chart, Qt.NativeGestureType.PanNativeGesture, position, delta=QPointF(40, 0)
        )
        assert chart.range_x() == (0.0, 0.0)
        assert chart.following and chart.y_auto

    def test_a_native_pan_gesture_pans_like_a_drag(self, qtbot) -> None:
        chart = make_chart(qtbot, make_store({"a": [1.0] * 1000}), [Trace("a", _RED)])
        chart.show_window(200)  # (800, 1000)
        chart.grab()
        x0, x1 = chart.range_x()
        native_gesture(
            chart,
            Qt.NativeGestureType.PanNativeGesture,
            centre(chart),
            delta=QPointF(40, 0),
        )
        after_x0, after_x1 = chart.range_x()
        assert after_x1 - after_x0 == pytest.approx(x1 - x0)
        assert after_x0 == pytest.approx(x0 - 40 / plot_width(chart) * (x1 - x0))
        assert not chart.following

    def test_gestures_and_wheels_outside_the_plot_change_nothing(self, qtbot) -> None:
        chart = make_chart(qtbot, make_store({"a": [1.0] * 1000}), [Trace("a", _RED)])
        chart.show_window(200)
        chart.grab()
        before = chart.range_x()
        outside = QPoint(2, 2)  # in the left margin, not the plot
        wheel(chart, outside, 120)
        pixel_wheel(chart, outside, 40)
        native_gesture(
            chart, Qt.NativeGestureType.ZoomNativeGesture, outside, value=0.5
        )
        native_gesture(
            chart,
            Qt.NativeGestureType.PanNativeGesture,
            outside,
            delta=QPointF(40, 0),
        )
        assert chart.range_x() == before
        assert chart.following and chart.y_auto

    def test_double_click_restores_the_automatic_view(self, qtbot) -> None:
        chart = make_chart(qtbot, make_store({"a": [1.0] * 1000}), [Trace("a", _RED)])
        chart.show_all()
        chart.grab()
        chart.zoom_x(0.5)
        chart.zoom_y(0.5)
        assert not chart.following and not chart.y_auto
        chart.grab()
        double_click(chart, centre(chart))
        assert chart.following and chart.y_auto
        assert chart.range_x() == (0.0, 1000.0)

    def test_the_chart_offers_the_hand_cursor_and_says_how_to_interact(self, qtbot) -> None:
        chart = make_chart(qtbot, make_store({"a": [1.0] * 100}), [Trace("a", _RED)])
        chart.show_all()
        chart.grab()
        assert chart.cursor().shape() is Qt.CursorShape.OpenHandCursor
        assert "双击复位" in chart.toolTip() and "捏合" in chart.toolTip()
        start = centre(chart)
        send_mouse(chart, QEvent.Type.MouseButtonPress, start)
        assert chart.cursor().shape() is Qt.CursorShape.ClosedHandCursor
        send_mouse(chart, QEvent.Type.MouseButtonRelease, start, button=Qt.MouseButton.LeftButton)
        assert chart.cursor().shape() is Qt.CursorShape.OpenHandCursor


# ---- hover --------------------------------------------------------------------------


class TestHover:
    def test_hover_reports_the_row_its_time_and_each_value(self, qtbot) -> None:
        store = make_store({"a": [10.0, 11.0, 12.0, 13.0, 14.0], "b": [1.0] * 5})
        chart = make_chart(qtbot, store, [Trace("a", _RED), Trace("b", _BLUE)])
        chart.show_all()
        chart.grab()
        hover(chart, centre(chart))
        chart.grab()
        assert chart.hover_row == 2
        assert chart.hover_text.split("\n")[0].startswith(
            f"行 2  {format_time_ns(_T0 + 2_000_000)}"
        )
        assert "a  12" in chart.hover_text
        assert "b  1" in chart.hover_text

    def test_hover_over_a_gap_says_so(self, qtbot) -> None:
        chart = make_chart(qtbot, make_store({"a": [0.0, math.nan, 2.0]}), [Trace("a", _RED)])
        chart.show_all()
        chart.grab()
        x = LineChart._row_pixel(1, chart._frame)
        hover(chart, QPoint(x, centre(chart).y()))
        chart.grab()
        assert chart.hover_row == 1
        assert chart.hover_text.split("\n")[1] == "a  –"

    def test_hover_names_hidden_traces_no_more(self, qtbot) -> None:
        store = make_store({"a": [1.0, 2.0], "b": [3.0, 4.0]})
        chart = make_chart(qtbot, store, [Trace("a", _RED), Trace("b", _BLUE, visible=False)])
        chart.show_all()
        chart.grab()
        hover(chart, centre(chart))
        chart.grab()
        assert "a  " in chart.hover_text
        assert "b" not in chart.hover_text

    def test_hover_outside_the_plot_and_leaving_clear_it(self, qtbot) -> None:
        chart = make_chart(qtbot, make_store({"a": [1.0, 2.0]}), [Trace("a", _RED)])
        chart.show_all()
        chart.grab()
        hover(chart, QPoint(2, 2))  # in the left margin
        assert chart.hover_text == "" and chart.hover_row is None
        hover(chart, centre(chart))
        chart.grab()
        assert chart.hover_row is not None
        chart.leaveEvent(None)
        assert chart.hover_text == ""

    def test_long_names_are_cut_in_the_readout(self, qtbot) -> None:
        name = "temperature_sensor_number_one"
        chart = make_chart(qtbot, make_store({name: [1.0, 2.0]}), [Trace(name, _RED)])
        chart.show_all()
        chart.grab()
        hover(chart, centre(chart))
        chart.grab()
        assert name not in chart.hover_text
        assert name[:15] + "…" in chart.hover_text


# ---- cost ----------------------------------------------------------------------------


class TestRepaintCost:
    def test_a_full_store_of_eight_series_repaints_quickly(self, qtbot) -> None:
        count = 200_000
        store = make_store(
            # one band per series, so no series hides another (they overlap in
            # a real capture; here each must stay countable)
            {
                f"s{index}": [index * 1000.0 + (row * (index + 1)) % 997 for row in range(count)]
                for index in range(8)
            }
        )
        chart = make_chart(qtbot, store, [Trace(f"s{i}", palette_color(i)) for i in range(8)])
        chart.show_all()
        chart.grab()  # warm-up (font metrics, first paths)
        durations = []
        for _ in range(3):
            started = time.perf_counter()
            chart.grab()
            durations.append(time.perf_counter() - started)
        assert min(durations) < 0.6, durations
        assert count_color(grab_pixels(chart), palette_color(0)) > 0
