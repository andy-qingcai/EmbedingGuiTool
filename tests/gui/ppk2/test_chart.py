"""PowerChart tests: rendering, window/log toggles, gaps, hover, repaint cost."""

from __future__ import annotations

import math
import time

import numpy as np
import pytest
from PyQt6.QtCore import QPoint
from PyQt6.QtWidgets import QWidget

from egt.tools.ppk2.presentation.chart import PowerChart, format_current_ua, format_time_s
from egt.tools.ppk2.presentation.envelope import EnvelopeBuffer
from tests.gui.ppk2.fake_api import make_batch

pytestmark = pytest.mark.gui


def grab_pixels(widget: QWidget) -> np.ndarray:
    """The rendered widget as a byte array (works on the offscreen platform).

    The copy is load-bearing: ``constBits().asarray()`` returns a *view* that
    aliases the shared offscreen backing store, which the next ``grab()``
    re-renders in place.
    """
    image = widget.grab().toImage()
    return np.frombuffer(
        image.constBits().asarray(image.sizeInBytes()), dtype=np.uint8
    ).copy()


def make_chart(qtbot, size=(320, 220)) -> PowerChart:
    chart = PowerChart()
    qtbot.addWidget(chart)
    chart.resize(*size)
    return chart


def sine_envelope(seconds: float = 0.5, bucket_samples: int = 50) -> EnvelopeBuffer:
    """A smooth sine in the 650-950 uA range, one batch per 0.05 s."""
    buffer = EnvelopeBuffer(bucket_samples=bucket_samples)
    per_batch = bucket_samples * 100  # 0.05 s of samples
    for step in range(int(seconds * 100_000 / per_batch)):
        start = step * per_batch
        currents = [
            800.0 + 150.0 * math.sin((start + i) / 100_000.0 * 2 * math.pi * 20)
            for i in range(per_batch)
        ]
        buffer.append(make_batch(start, currents))
    return buffer


class TestFormatting:
    def test_current_units_are_adaptive(self) -> None:
        assert format_current_ua(0.5) == "500 nA"
        assert format_current_ua(1.0) == "1 µA"
        assert format_current_ua(12_300.0) == "12.3 mA"
        assert format_current_ua(2_500_000.0) == "2.5 A"
        assert format_current_ua(-0.5) == "-500 nA"

    def test_time_units_are_adaptive(self) -> None:
        assert format_time_s(0.2) == "200 ms"
        assert format_time_s(1.234) == "1.23 s"
        assert format_time_s(65.0).startswith("1m")


class TestRendering:
    def test_empty_chart_shows_the_placeholder(self, qtbot) -> None:
        chart = make_chart(qtbot)
        assert not chart.has_data
        pixmap = chart.grab()
        assert not pixmap.isNull()
        assert chart.hover_readout == ""

    def test_data_rendering_differs_from_the_placeholder(self, qtbot) -> None:
        empty = make_chart(qtbot)
        empty_pixels = grab_pixels(empty)
        chart = make_chart(qtbot)
        chart.set_envelope(sine_envelope())
        assert chart.has_data
        data_pixels = grab_pixels(chart)
        assert empty_pixels.shape == data_pixels.shape
        assert not np.array_equal(empty_pixels, data_pixels)

    def test_window_switching_keeps_rendering(self, qtbot) -> None:
        chart = make_chart(qtbot)
        chart.set_envelope(sine_envelope(2.0))
        for window in (1.0, 5.0, 30.0, None):
            chart.set_window_seconds(window)
            assert chart.window_seconds is window
            assert not chart.grab().isNull()
        assert chart.has_data

    def test_invalid_window_raises(self, qtbot) -> None:
        chart = make_chart(qtbot)
        with pytest.raises(ValueError):
            chart.set_window_seconds(0)
        with pytest.raises(ValueError):
            chart.set_window_seconds(-1)

    def test_log_scale_with_zero_and_negative_currents(self, qtbot) -> None:
        chart = make_chart(qtbot)
        buffer = EnvelopeBuffer(bucket_samples=10)
        buffer.append(make_batch(0, [-500.0, 0.0, 1.0, 10.0, 100.0] * 2))
        chart.set_envelope(buffer)
        chart.set_log_scale(True)
        assert chart.log_scale
        assert not chart.grab().isNull()  # clipped, never a crash
        chart.set_log_scale(False)
        assert not chart.grab().isNull()

    def test_gap_buckets_render_as_markers(self, qtbot) -> None:
        chart = make_chart(qtbot)
        buffer = EnvelopeBuffer(bucket_samples=10)
        buffer.append(make_batch(0, [5.0] * 10))
        buffer.append(make_batch(10, [float("nan")] * 10))  # whole bucket lost
        buffer.append(make_batch(20, [7.0] * 10))
        chart.set_envelope(buffer)
        assert not chart.grab().isNull()

    def test_clear_restores_the_placeholder(self, qtbot) -> None:
        chart = make_chart(qtbot)
        chart.set_envelope(sine_envelope())
        chart.clear()
        assert not chart.has_data
        assert not chart.grab().isNull()


class TestHover:
    def test_hover_inside_the_plot_reports_time_and_current(self, qtbot) -> None:
        chart = make_chart(qtbot)
        chart.set_envelope(sine_envelope(0.5, bucket_samples=50))
        chart.grab()  # establish the paint frame for the pixel -> data mapping
        frame = chart._frame
        assert frame is not None
        center = QPoint(frame.left + frame.width // 2, frame.top + frame.height // 2)
        chart._set_hover(center)
        readout = chart.hover_readout
        assert readout.startswith("t=")
        assert "µA" in readout

    def test_hover_outside_the_plot_clears_the_readout(self, qtbot) -> None:
        chart = make_chart(qtbot)
        chart.set_envelope(sine_envelope(0.5))
        chart.grab()
        chart._set_hover(QPoint(1, 1))
        assert chart.hover_readout == ""
        chart._set_hover(QPoint(chart.width() // 2, chart.height() // 2))
        chart._set_hover(None)
        assert chart.hover_readout == ""

    def test_hover_on_a_gap_reports_missing_data(self, qtbot) -> None:
        chart = make_chart(qtbot)
        buffer = EnvelopeBuffer(bucket_samples=10)
        buffer.append(make_batch(0, [5.0] * 20))
        buffer.append(make_batch(20, [float("nan")] * 10))
        chart.set_envelope(buffer)
        chart.grab()
        frame = chart._frame
        assert frame is not None
        gap_t = 25 / 100_000  # middle of the gap bucket
        x = frame.left + int((gap_t - frame.t0) / (frame.t1 - frame.t0) * frame.width)
        chart._set_hover(QPoint(x, frame.top + frame.height // 2))
        assert "数据缺失" in chart.hover_readout


class TestPerformance:
    def test_one_second_of_data_repaints_well_under_half_a_second(self, qtbot) -> None:
        buffer = EnvelopeBuffer()  # defaults: 50 samples/bucket -> 2000 buckets
        chart = make_chart(qtbot, size=(900, 420))
        chart.set_envelope(buffer)
        chart.set_window_seconds(None)
        start = time.perf_counter()
        for i in range(10):  # 10 x 0.1 s = 1 s = 100 000 samples
            currents = [1000.0 + (j % 97) for j in range(10_000)]
            buffer.append(make_batch(i * 10_000, currents))
        append_ms = (time.perf_counter() - start) * 1000
        start = time.perf_counter()
        chart.grab()  # forces a full synchronous repaint
        repaint_ms = (time.perf_counter() - start) * 1000
        total_ms = append_ms + repaint_ms
        print(
            f"PPK2 chart: 1 s of data (2000 buckets) -> "
            f"envelope append {append_ms:.1f} ms + repaint {repaint_ms:.1f} ms"
        )
        assert len(buffer.buckets) == 2000
        assert total_ms < 500
