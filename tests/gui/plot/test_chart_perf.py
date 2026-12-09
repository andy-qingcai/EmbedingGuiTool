"""LineChart paint cost: a full store and a rolling window repaint in budget.

The cheap pen is only allowed to change how the line *ends* are rasterised,
never what is drawn: :func:`test_a_lone_spike_survives_the_cheaper_pen` pins
the min-max column (the spike) that a pen optimised for speed must not lose.

Thresholds are deliberately loose: the timings exist to catch a return to
per-segment round caps (that pen took ~39 ms here and ~68 ms where the budget
was measured, against ~23 ms now), not to measure the machine.
"""

from __future__ import annotations

import time

import pytest
from PyQt6.QtGui import QColor, QImage

from egt.tools.plot.domain.store import SeriesStore
from egt.tools.plot.presentation.chart import LineChart, Trace, palette_color

pytestmark = pytest.mark.gui

SIZE = (900, 420)
ROWS = 200_000
_RED = QColor("#cf222e")


def make_store(series: int, rows: int) -> SeriesStore:
    """``series`` named rows of ``rows`` values, one band per series (no overlap)."""
    store = SeriesStore(max_rows=rows)
    columns = {
        f"s{index}": [index * 1000.0 + (row * (index + 1)) % 997 for row in range(rows)]
        for index in range(series)
    }
    store.extend(0, [row * 1_000_000 for row in range(rows)], columns)
    return store


def make_chart(qtbot, store: SeriesStore, traces: list[Trace]) -> LineChart:
    chart = LineChart()
    qtbot.addWidget(chart)
    chart.resize(*SIZE)
    chart.set_traces(traces)
    chart.set_store(store)
    return chart


def timed_grabs(chart: LineChart, repeats: int = 5) -> list[float]:
    """Seconds per frame: one warm-up grab, then ``repeats`` timed ones."""
    chart.grab()  # font metrics, first paths
    durations = []
    for _ in range(repeats):
        started = time.perf_counter()
        chart.grab()
        durations.append(time.perf_counter() - started)
    return durations


def exact_color_columns(
    image: QImage, color: QColor, top: int, bottom: int
) -> set[int]:
    """X positions with a pixel of exactly ``color`` between rows ``top`` and ``bottom``."""
    columns = set()
    for x in range(image.width()):
        for y in range(max(0, top), min(image.height(), bottom)):
            if image.pixelColor(x, y) == color:
                columns.add(x)
    return columns


@pytest.fixture(scope="module")
def full_store() -> SeriesStore:
    return make_store(3, ROWS)


def test_a_full_store_of_three_series_repaints_under_40_ms(qtbot, full_store) -> None:
    """200k rows x 3 series in the "all" view: the dot columns dominate, not caps."""
    chart = make_chart(
        qtbot, full_store, [Trace(f"s{index}", palette_color(index)) for index in range(3)]
    )
    chart.show_all()
    durations = timed_grabs(chart)
    print(
        "200k x 3 show_all 900x420:",
        f"min {min(durations) * 1000:.1f} ms",
        f"of {[round(seconds * 1000, 1) for seconds in durations]}",
    )
    assert min(durations) < 0.040, durations


def test_a_thousand_point_window_repaints_under_20_ms(qtbot, full_store) -> None:
    """The rolling window draws one column per row: well under the full-view cost."""
    chart = make_chart(
        qtbot, full_store, [Trace(f"s{index}", palette_color(index)) for index in range(3)]
    )
    chart.show_window(1000)
    durations = timed_grabs(chart)
    print(
        "1000-point window x 3:",
        f"min {min(durations) * 1000:.1f} ms",
        f"of {[round(seconds * 1000, 1) for seconds in durations]}",
    )
    assert min(durations) < 0.020, durations


def test_a_lone_spike_survives_the_cheaper_pen(qtbot) -> None:
    """One spike shares its pixel column with the baseline; min-max must keep it."""
    rows = 50_000
    spike_row = 25_000
    values = [0.0] * rows
    values[spike_row] = 100.0
    store = SeriesStore(max_rows=rows)
    store.extend(0, [row * 1_000_000 for row in range(rows)], {"a": values})
    chart = make_chart(qtbot, store, [Trace("a", _RED)])
    chart.show_all()
    image = chart.grab().toImage()

    frame = chart._frame
    assert frame is not None
    expected = chart._row_pixel(spike_row, frame)
    top_columns = exact_color_columns(image, _RED, frame.top, frame.top + frame.height // 4)
    bottom_columns = exact_color_columns(
        image, _RED, frame.top + frame.height * 3 // 4, frame.top + frame.height
    )
    assert top_columns, "the spike's maximum is still drawn"
    assert all(abs(x - expected) <= 2 for x in top_columns), (top_columns, expected)
    assert any(abs(x - expected) <= 2 for x in bottom_columns), (bottom_columns, expected)
