"""HeatGridView tests: pixels, square cells, grid lines, colour bar, the range in force,
missing values, hover mapping, the placeholder - all offscreen, read back from the widget."""

from __future__ import annotations

import math
import statistics
import time
from array import array

import pytest
from PyQt6.QtCore import QEvent, QPoint, QPointF, QRect, Qt
from PyQt6.QtGui import QColor, QMouseEvent, QPalette
from PyQt6.QtWidgets import QApplication, QWidget

from egt.tools.heatmap.application.dtos import FrameData
from egt.tools.heatmap.domain.cells import cell_range
from egt.tools.heatmap.presentation.colormap import MISSING_RGB, table
from egt.tools.heatmap.presentation.grid import (
    BAR_WIDTH,
    MARGIN_LEFT,
    MARGIN_RIGHT,
    MARGIN_TOP,
    HeatGridView,
    format_value,
    grid_layout,
    tick_indices,
)

pytestmark = pytest.mark.gui

SIZE = (400, 300)
FIRE = table("fire")
VIRIDIS = table("viridis")
BLACK = QColor(0, 0, 0)
WHITE = QColor(255, 255, 225)  # the top of the fire map
MISSING = QColor(*MISSING_RGB)
NAN = math.nan


# ---- helpers ----------------------------------------------------------------------


def frame(values: list[float], rows: int, cols: int) -> FrameData:
    """A frame whose range is what the runtime would compute for it."""
    cells = array("d", values)
    low, high = cell_range(cells) or (None, None)
    return FrameData(0, 1, rows, cols, cells, low, high)


def make_view(qtbot, shown: FrameData | None = None, *, size: tuple[int, int] = SIZE):
    view = HeatGridView()
    qtbot.addWidget(view)
    view.resize(*size)
    if shown is not None:
        view.set_frame(shown)
    view.grab()  # paint once, so the layout is known
    return view


def layout_of(view: QWidget, shown: FrameData) -> object:
    return grid_layout(view.width(), view.height(), shown.rows, shown.cols)


def centre(layout, row: int, column: int) -> tuple[int, int]:
    return (
        layout.cells.left() + column * layout.cell + layout.cell // 2,
        layout.cells.top() + row * layout.cell + layout.cell // 2,
    )


def pixel(widget: QWidget, x: int, y: int) -> QColor:
    return widget.grab().toImage().pixelColor(x, y)


def ink(widget: QWidget, area: QRect) -> int:
    """How many pixels of ``area`` are not the widget's background."""
    image = widget.grab().toImage()
    background = widget.palette().color(QPalette.ColorRole.Base)
    return sum(
        image.pixelColor(x, y) != background
        for y in range(area.top(), area.bottom() + 1)
        for x in range(area.left(), area.right() + 1)
    )


def send(view: QWidget, event: QEvent) -> None:
    QApplication.sendEvent(view, event)


def hover(view: QWidget, x: int, y: int) -> None:
    local = QPointF(x, y)
    event = QMouseEvent(
        QEvent.Type.MouseMove,
        local,
        QPointF(view.mapToGlobal(QPoint(x, y))),
        Qt.MouseButton.NoButton,
        Qt.MouseButton.NoButton,
        Qt.KeyboardModifier.NoModifier,
    )
    send(view, event)


def leave(view: QWidget) -> None:
    send(view, QEvent(QEvent.Type.Leave))


# ---- the layout --------------------------------------------------------------------


class TestGridLayout:
    def test_the_cells_take_the_biggest_whole_square_that_fits(self) -> None:
        layout = grid_layout(400, 300, 8, 8)
        assert layout.cell == 34  # limited by the height: (300 - 18 - 8) // 8
        assert (layout.cells.x(), layout.cells.y()) == (44, 19)
        assert (layout.cells.width(), layout.cells.height()) == (272, 272)

    def test_a_wide_matrix_keeps_square_cells(self) -> None:
        layout = grid_layout(400, 300, 2, 4)
        assert layout.cell == 75  # limited by the width
        assert (layout.cells.width(), layout.cells.height()) == (300, 150)

    def test_a_flat_widget_gives_one_pixel_per_cell(self) -> None:
        layout = grid_layout(50, 20, 8, 8)
        assert layout.cell == 1

    def test_the_colour_bar_sits_right_of_the_cells(self) -> None:
        layout = grid_layout(760, 520, 24, 32)
        cells, bar = layout.cells, layout.bar
        assert bar is not None
        assert layout.cell == 20
        assert (bar.x(), bar.y(), bar.width(), bar.height()) == (
            cells.right() + 10,
            cells.y(),
            BAR_WIDTH,
            cells.height(),
        )
        assert bar.right() < 760 - MARGIN_RIGHT + BAR_WIDTH

    def test_no_colour_bar_when_the_cells_reach_the_edge(self) -> None:
        assert grid_layout(50, 300, 8, 8).bar is None
        assert grid_layout(SIZE[0], SIZE[1], 8, 8).bar is not None

    def test_the_margins_leave_room_for_indices_and_the_bar(self) -> None:
        layout = grid_layout(400, 300, 8, 8)
        assert layout.cells.left() >= MARGIN_LEFT and layout.cells.top() >= MARGIN_TOP
        assert layout.cells.right() + MARGIN_RIGHT <= 400
        assert layout.cells.bottom() + 8 <= 300

    def test_cell_at_names_the_cell_under_a_point(self) -> None:
        layout = grid_layout(400, 300, 8, 8)
        for row in range(8):
            for column in range(8):
                assert layout.cell_at(*centre(layout, row, column)) == (row, column)

    def test_outside_the_cells_is_no_cell(self) -> None:
        layout = grid_layout(400, 300, 8, 8)
        cells = layout.cells
        assert layout.cell_at(cells.left() - 1, cells.top()) is None
        assert layout.cell_at(cells.right() + 1, cells.top()) is None
        assert layout.cell_at(cells.left(), cells.top() - 1) is None
        assert layout.cell_at(cells.left(), cells.bottom() + 1) is None

    def test_layouts_compare_by_what_they_say(self) -> None:
        assert grid_layout(400, 300, 8, 8) == grid_layout(400, 300, 8, 8)
        assert grid_layout(400, 300, 8, 8) != grid_layout(400, 300, 2, 4)
        assert "cell=34" in repr(grid_layout(400, 300, 8, 8))


class TestTickIndices:
    @pytest.mark.parametrize(
        ("count", "step", "expected"),
        [
            (32, 4, (0, 4, 8, 12, 16, 20, 24, 28, 31)),
            (8, 1, (0, 1, 2, 3, 4, 5, 6, 7)),
            (1, 4, (0,)),
            (5, 4, (0, 4)),  # the last one is on the step
            (6, 4, (0, 4, 5)),
        ],
    )
    def test_every_step_th_and_always_the_last(
        self, count: int, step: int, expected: tuple
    ) -> None:
        assert tick_indices(count, step) == expected


class TestFormatValue:
    @pytest.mark.parametrize(
        ("value", "expected"),
        [
            (0.0, "0"),
            (255, "255"),
            (137.5, "137.5"),
            (-3.25, "-3.25"),
            (0.1 + 0.2, "0.3"),
            (1e30, "1e+30"),
            (2**40, "1099511627776"),
        ],
    )
    def test_plain_for_whole_values_and_six_digits_otherwise(
        self, value: float, expected: str
    ) -> None:
        assert format_value(value) == expected


# ---- pixels ------------------------------------------------------------------------


class TestPixels:
    def test_each_cell_takes_its_colour_from_the_map(self, qtbot) -> None:
        shown = frame([0.0, 255.0, 128.0, NAN], 2, 2)
        view = make_view(qtbot, shown)
        layout = layout_of(view, shown)
        assert pixel(view, *centre(layout, 0, 0)) == BLACK
        assert pixel(view, *centre(layout, 0, 1)) == WHITE
        assert pixel(view, *centre(layout, 1, 0)) == QColor(*FIRE[128])
        assert pixel(view, *centre(layout, 1, 1)) == MISSING

    def test_cells_are_squares_of_whole_pixels(self, qtbot) -> None:
        shown = frame([0.0, 255.0, 255.0, 0.0], 2, 2)
        view = make_view(qtbot, shown)
        view.set_grid_lines(False)
        layout = layout_of(view, shown)
        cells, cell = layout.cells, layout.cell
        assert cell >= 2
        # A cell is one colour all over; the first pixel beyond it is the next cell.
        assert pixel(view, cells.left() + 1, cells.top() + 1) == BLACK
        assert pixel(view, cells.left() + cell - 1, cells.top() + cell - 1) == BLACK
        assert pixel(view, cells.left() + cell, cells.top() + 1) == WHITE
        assert pixel(view, cells.left() + 1, cells.top() + cell) == WHITE
        assert pixel(view, cells.right() - 1, cells.bottom() - 1) == BLACK

    def test_the_automatic_range_is_the_frame_s_own(self, qtbot) -> None:
        shown = frame([10.0, 20.0, 15.0, 17.5], 1, 4)
        view = make_view(qtbot, shown)
        layout = layout_of(view, shown)
        assert view.shown_range == (10.0, 20.0)
        assert pixel(view, *centre(layout, 0, 0)) == BLACK
        assert pixel(view, *centre(layout, 0, 1)) == WHITE
        assert pixel(view, *centre(layout, 0, 2)) == QColor(*FIRE[127])

    def test_a_fixed_range_clips_at_both_ends(self, qtbot) -> None:
        shown = frame([0.0, 100.0, 200.0, 300.0], 1, 4)
        view = make_view(qtbot, shown)
        view.set_range(minimum=100.0, maximum=200.0, auto=False)
        layout = layout_of(view, shown)
        assert view.shown_range == (100.0, 200.0)
        assert pixel(view, *centre(layout, 0, 0)) == BLACK  # 0 is below the range
        assert pixel(view, *centre(layout, 0, 1)) == BLACK
        assert pixel(view, *centre(layout, 0, 2)) == WHITE
        assert pixel(view, *centre(layout, 0, 3)) == WHITE  # 300 is above it

    def test_a_non_finite_range_is_refused_at_the_setter(self, qtbot) -> None:
        shown = frame([0.0, 255.0, 0.0, 255.0], 2, 2)
        view = make_view(qtbot, shown)
        for minimum, maximum in ((NAN, 1.0), (0.0, math.inf)):
            with pytest.raises(ValueError):
                view.set_range(minimum=minimum, maximum=maximum, auto=False)
        assert view.shown_range == (0.0, 255.0)  # nothing changed

    def test_the_automatic_range_can_be_chosen_again(self, qtbot) -> None:
        shown = frame([0.0, 100.0, 200.0, 300.0], 1, 4)
        view = make_view(qtbot, shown)
        view.set_range(minimum=100.0, maximum=200.0, auto=False)
        view.set_range(minimum=0.0, maximum=1.0, auto=True)
        layout = layout_of(view, shown)
        assert view.shown_range == (0.0, 300.0)
        assert pixel(view, *centre(layout, 0, 0)) == BLACK
        assert pixel(view, *centre(layout, 0, 3)) == WHITE

    def test_a_flat_frame_is_all_at_the_bottom_of_the_map(self, qtbot) -> None:
        shown = frame([7.0] * 4, 2, 2)
        view = make_view(qtbot, shown)
        layout = layout_of(view, shown)
        assert view.shown_range == (7.0, 7.0)
        for row in range(2):
            for column in range(2):
                assert pixel(view, *centre(layout, row, column)) == BLACK

    def test_a_frame_of_missing_values_only_has_no_range(self, qtbot) -> None:
        shown = frame([NAN] * 4, 2, 2)
        view = make_view(qtbot, shown)
        layout = layout_of(view, shown)
        assert shown.minimum is None and shown.maximum is None
        assert view.shown_range == (0.0, 0.0)
        for row in range(2):
            for column in range(2):
                assert pixel(view, *centre(layout, row, column)) == MISSING

    def test_another_map_recolours_the_same_frame(self, qtbot) -> None:
        shown = frame([0.0, 255.0, 128.0, NAN], 2, 2)
        view = make_view(qtbot, shown)
        layout = layout_of(view, shown)
        view.set_colormap("viridis")
        assert view.colormap == "viridis"
        assert pixel(view, *centre(layout, 0, 0)) == QColor(*VIRIDIS[0])
        assert pixel(view, *centre(layout, 0, 1)) == QColor(253, 231, 37)
        assert pixel(view, *centre(layout, 1, 1)) == MISSING  # whatever the map

    @pytest.mark.parametrize("name", ["nope", "", "Fire", None, 3])
    def test_an_unknown_map_is_refused_and_changes_nothing(self, qtbot, name: object) -> None:
        shown = frame([0.0, 255.0, 0.0, 0.0], 2, 2)
        view = make_view(qtbot, shown)
        with pytest.raises(ValueError, match="colour map"):
            view.set_colormap(name)  # type: ignore[arg-type]
        assert view.colormap == "fire"
        assert pixel(view, *centre(layout_of(view, shown), 0, 1)) == WHITE


class TestGridLines:
    def test_lines_are_drawn_between_the_cells(self, qtbot) -> None:
        shown = frame([0.0, 255.0, 0.0, 255.0], 2, 2)
        view = make_view(qtbot, shown)
        assert view.grid_lines is True
        cells, cell = (lambda layout: (layout.cells, layout.cell))(layout_of(view, shown))
        vertical = pixel(view, cells.left() + cell, cells.top() + 2)  # over the white cell
        horizontal = pixel(view, cells.left() + 2, cells.top() + cell)  # over the black one
        assert vertical != WHITE and horizontal != BLACK
        assert vertical != horizontal  # the line lets the cell show through
        assert pixel(view, cells.left() + 1, cells.top() + 1) == BLACK  # the cells themselves

    def test_lines_can_be_switched_off(self, qtbot) -> None:
        shown = frame([0.0, 255.0, 0.0, 255.0], 2, 2)
        view = make_view(qtbot, shown)
        view.set_grid_lines(False)
        assert view.grid_lines is False
        cells, cell = (lambda layout: (layout.cells, layout.cell))(layout_of(view, shown))
        assert pixel(view, cells.left() + cell, cells.top() + 2) == WHITE
        assert pixel(view, cells.left() + 2, cells.top() + cell) == BLACK

    def test_no_lines_when_the_cells_are_too_small(self, qtbot) -> None:
        shown = frame([255.0 * (column % 2) for _ in range(60) for column in range(60)], 60, 60)
        view = make_view(qtbot, shown)
        layout = layout_of(view, shown)
        assert layout.cell < 7 and view.grid_lines is True
        cells, cell = layout.cells, layout.cell
        assert pixel(view, cells.left() + cell, cells.top() + 2) == WHITE

    def test_no_lines_with_more_than_64_cells_along_an_edge(self, qtbot) -> None:
        shown = frame([255.0 * (column % 2) for _ in range(2) for column in range(65)], 2, 65)
        view = make_view(qtbot, shown, size=(600, 100))
        layout = layout_of(view, shown)
        assert layout.cell >= 7
        cells, cell = layout.cells, layout.cell
        assert pixel(view, cells.left() + cell, cells.top() + 2) == WHITE


class TestFrameAndIndices:
    def test_a_frame_goes_around_the_cells(self, qtbot) -> None:
        shown = frame([255.0, 255.0, 0.0, 0.0], 2, 2)  # the top row is white
        view = make_view(qtbot, shown)
        cells = layout_of(view, shown).cells
        text = view.palette().color(QPalette.ColorRole.Text)
        assert text != WHITE
        edge = (
            (cells.left(), cells.top()),
            (cells.right(), cells.top()),
            (cells.center().x(), cells.top()),
            (cells.left(), cells.bottom()),
            (cells.right(), cells.bottom()),
        )
        for point in edge:
            assert pixel(view, *point) == text, point
        assert pixel(view, cells.left() + 1, cells.top() + 1) == WHITE  # inside

    def test_indices_are_labelled_only_while_the_cells_are_big_enough(self, qtbot) -> None:
        big = frame([0.0, 255.0, 0.0, 255.0], 2, 2)
        view = make_view(qtbot, big)
        assert layout_of(view, big).cell >= 12

        def left_margin(view: HeatGridView, shown: FrameData) -> QRect:
            # where the row indices go: left of the cells, where nothing else is drawn
            return QRect(0, 0, layout_of(view, shown).cells.left(), view.height())

        assert ink(view, left_margin(view, big)) > 0

        small = frame([float(column) for _ in range(32) for column in range(32)], 32, 32)
        view = make_view(qtbot, small, size=(300, 260))
        assert layout_of(view, small).cell < 12
        assert ink(view, left_margin(view, small)) == 0


class TestColourBar:
    def test_the_bar_runs_from_the_maximum_at_the_top_to_the_minimum_at_the_bottom(
        self, qtbot
    ) -> None:
        shown = frame([0.0, 255.0, 0.0, 255.0], 2, 2)
        view = make_view(qtbot, shown)
        bar = layout_of(view, shown).bar
        assert bar is not None
        assert pixel(view, bar.left() + 2, bar.top()) == WHITE
        assert pixel(view, bar.left() + 2, bar.bottom()) == BLACK
        mid = pixel(view, bar.left() + 2, bar.top() + bar.height() // 2)
        # The middle of the bar is the middle of the map (one source row more or less).
        assert mid == QColor(*FIRE[127]) or mid == QColor(*FIRE[128])


# ---- placeholder and hover ---------------------------------------------------------


class TestPlaceholder:
    def test_without_a_frame_the_picture_is_empty(self, qtbot) -> None:
        view = make_view(qtbot)
        assert view.frame is None and view.shown_range is None
        assert view.grab().isNull() is False

    def test_taking_the_frame_away_clears_the_picture(self, qtbot) -> None:
        shown = frame([0.0] * 4, 2, 2)
        view = make_view(qtbot, shown)
        background = pixel(view, 2, 2)
        assert pixel(view, *centre(layout_of(view, shown), 0, 0)) == BLACK
        view.set_frame(None)
        assert view.frame is None and view.shown_range is None
        assert pixel(view, *centre(layout_of(view, shown), 0, 0)) == background

    def test_the_placeholder_text_can_be_replaced(self, qtbot) -> None:
        view = make_view(qtbot)
        view.set_placeholder("等待数据…")
        assert view.grab().isNull() is False

    def test_the_widget_has_a_sensible_size(self, qtbot) -> None:
        view = make_view(qtbot)
        assert view.minimumSizeHint().width() >= 200
        assert view.sizeHint().width() > view.minimumSizeHint().width()


class TestHover:
    def test_moving_over_a_cell_reports_row_column_and_value(self, qtbot) -> None:
        shown = frame([1.0, 2.0, 3.0, NAN, 5.0, 6.0, 7.0, 8.0, 9.0, 10.0, 11.0, 12.0], 3, 4)
        view = make_view(qtbot, shown)
        seen: list[tuple[int, int, float]] = []
        view.cell_hovered.connect(lambda row, column, value: seen.append((row, column, value)))
        layout = layout_of(view, shown)
        hover(view, *centre(layout, 2, 3))
        hover(view, *centre(layout, 0, 0))
        assert seen == [(2, 3, 12.0), (0, 0, 1.0)]

    def test_a_missing_value_is_reported_as_nan(self, qtbot) -> None:
        shown = frame([1.0, NAN, 3.0, 4.0], 2, 2)
        view = make_view(qtbot, shown)
        seen: list[float] = []
        view.cell_hovered.connect(lambda _row, _column, value: seen.append(value))
        hover(view, *centre(layout_of(view, shown), 0, 1))
        assert len(seen) == 1 and math.isnan(seen[0])

    def test_leaving_the_cells_is_reported_once(self, qtbot) -> None:
        shown = frame([1.0] * 4, 2, 2)
        view = make_view(qtbot, shown)
        gone: list[int] = []
        view.cell_left.connect(lambda: gone.append(1))
        layout = layout_of(view, shown)
        hover(view, 2, 2)  # outside the cells: nothing was hovered, nothing is reported
        assert gone == []
        hover(view, *centre(layout, 0, 0))
        hover(view, 2, 2)  # from a cell to the margin
        leave(view)
        leave(view)
        assert gone == [1]

    def test_nothing_is_reported_without_a_frame(self, qtbot) -> None:
        view = make_view(qtbot)
        seen: list[int] = []
        view.cell_hovered.connect(lambda *_args: seen.append(1))
        hover(view, 200, 150)
        assert seen == []

    def test_a_new_frame_shape_does_not_use_the_old_layout(self, qtbot) -> None:
        # Applying a 2 x 2 spec over a 24 x 32 picture: before the next paint,
        # a point inside the old cells must not be read through the old layout
        # (row 17, column 29 indexed a 4-cell frame: IndexError -> abort).
        big = frame([255.0] * (24 * 32), 24, 32)
        small = frame([1.0, 2.0, 3.0, 4.0], 2, 2)
        view = make_view(qtbot, big)
        old_layout = layout_of(view, big)
        view.set_frame(small)
        seen: list[tuple[int, int, float]] = []
        view.cell_hovered.connect(lambda row, column, value: seen.append((row, column, value)))
        hover(view, *centre(old_layout, 0, 0))  # inside the old cells, outside the new ones
        hover(view, *centre(layout_of(view, small), 1, 1))  # the new layout works
        assert seen == [(1, 1, 4.0)]

    def test_cell_at_agrees_with_the_layout_before_the_first_paint(self, qtbot) -> None:
        shown = frame([1.0] * 16, 4, 4)
        view = HeatGridView()
        qtbot.addWidget(view)
        view.resize(*SIZE)
        view.set_frame(shown)
        assert view._layout is None  # noqa: SLF001 - nothing painted yet
        assert view.cell_at(2, 2) is None
        assert view.cell_at(*centre(grid_layout(*SIZE, 4, 4), 3, 2)) == (3, 2)
        assert view.cell_at(2, 2) is None  # and nothing was drawn on the way


class TestCost:
    @pytest.mark.parametrize(("rows", "cols"), [(24, 32), (32, 32), (128, 128)])
    def test_a_frame_is_turned_into_a_picture_well_within_a_frame_time(
        self, qtbot, rows: int, cols: int
    ) -> None:
        shown = frame([float(index % 256) for index in range(rows * cols)], rows, cols)
        view = make_view(qtbot, shown)
        costs: list[float] = []
        for index in range(15):
            other = FrameData(
                index,
                index,
                rows,
                cols,
                shown.cells,
                shown.minimum,
                shown.maximum,
            )
            started = time.perf_counter()
            view.set_frame(other)
            view.grab()
            costs.append(time.perf_counter() - started)
        # 30 frames per second leaves 33 ms; the measured median is about 2 ms on
        # this machine - loose enough for a loaded CI, tight enough to fail if the
        # per-frame work ever becomes per-pixel Python again.
        assert statistics.median(costs) < 0.033
