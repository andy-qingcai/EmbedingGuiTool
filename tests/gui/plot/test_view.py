"""PlotPane tests: rows, traces, source controls, parser bar, display options, errors.

The pane is driven the way the module drives it: the fake api delivers its
events synchronously to a small adapter that forwards them to the pane.
"""

from __future__ import annotations

import gc
import logging
import weakref
from dataclasses import dataclass, field

import pytest
from PyQt6.QtCore import QPoint, QRect, Qt
from PyQt6.QtGui import QColor
from PyQt6.QtWidgets import QApplication, QWidget

from egt.platform.application.settings import SettingsService
from egt.tools.plot.application import messages
from egt.tools.plot.application.ports import SourceError
from egt.tools.plot.domain.spec import ParseKind, ParserSpec
from egt.tools.plot.domain.store import SeriesStore
from egt.tools.plot.presentation import view
from egt.tools.plot.presentation.chart import MIN_SPAN
from egt.tools.plot.presentation.view import (
    DEFAULT_WINDOW_POINTS,
    NOTICE_MS,
    SETTING_PARSER,
    SETTING_SERIES_COLORS,
    SETTING_SERIES_HIDDEN,
    SETTING_WINDOW_MODE,
    SETTING_WINDOW_POINTS,
    PlotPane,
)
from tests.gui.plot.fake_api import FakePlotApi, make_batch, serial_info
from tests.gui.plot.test_chart import centre, drag
from tests.support.settings_store import CountingStore

pytestmark = pytest.mark.gui

LEFT = Qt.MouseButton.LeftButton


# ---- helpers ----------------------------------------------------------------------


class Wire:
    """What the module's bridge does, without the queue: events straight into the pane.

    The pane is held *weakly*, as the heatmap tests do: the pane holds the api,
    the api its listeners, so a strong wire would close the cycle pane -> api
    -> wire -> pane - garbage once the test lets go, and a collection inside
    the pane's own paintEvent destroys the widget under its painter (a
    SIGSEGV that comes and goes). ``test_the_wire_keeps_the_pane_alive_by_no_cycle``
    pins it.
    """

    def __init__(self, pane: PlotPane) -> None:
        self._pane: weakref.ReferenceType[PlotPane] = weakref.ref(pane)

    def _live(self) -> PlotPane | None:
        return self._pane()

    def on_rows(self, batch) -> None:  # noqa: ANN001 - PlotListener
        pane = self._live()
        if pane is not None:
            pane.apply_batch(batch)

    def on_snapshot(self, snapshot) -> None:  # noqa: ANN001 - PlotListener
        pane = self._live()
        if pane is not None:
            pane.apply_snapshot(snapshot)

    def on_stats(self, snapshot) -> None:  # noqa: ANN001 - PlotListener
        pane = self._live()
        if pane is not None:
            pane.apply_stats(snapshot)


@dataclass
class Harness:
    api: FakePlotApi
    settings: SettingsService
    pane: PlotPane = field(init=False)
    colours: list[QColor | None] = field(default_factory=list)
    colour_requests: list[QColor] = field(default_factory=list)
    files: list[str | None] = field(default_factory=list)
    serials: list[tuple[str, int, str | None] | None] = field(default_factory=list)
    images: list[str | None] = field(default_factory=list)
    confirmations: list[tuple[str, str]] = field(default_factory=list)
    confirm_answers: list[bool] = field(default_factory=list)


def make_pane(
    qtbot, *, settings: SettingsService | None = None, sync: bool = True, **keywords
) -> Harness:
    harness = Harness(api=FakePlotApi(**keywords), settings=settings or SettingsService())

    # The pickers close over the lists, not over the harness: the harness holds
    # the pane, so a picker that held the harness would make pane <-> harness a
    # cycle - garbage after the test, collected whenever, possibly mid-paint.
    colours, requests = harness.colours, harness.colour_requests
    files, serials, images = harness.files, harness.serials, harness.images
    confirmations, answers = harness.confirmations, harness.confirm_answers

    def colour_picker(initial: QColor) -> QColor | None:
        requests.append(initial)
        return colours.pop(0) if colours else None

    pane = PlotPane(
        harness.api,
        settings=harness.settings,
        color_picker=colour_picker,
        file_picker=lambda _parent: files.pop(0) if files else None,
        serial_picker=lambda *_args: serials.pop(0) if serials else None,
        image_picker=lambda _parent: images.pop(0) if images else None,
        confirmer=lambda title, message: (
            confirmations.append((title, message)),
            answers.pop(0) if answers else True,
        )[1],
    )
    harness.pane = pane
    qtbot.addWidget(pane)
    pane.resize(680, 760)
    pane.show()
    harness.api.subscribe(Wire(pane))
    if sync:
        pane.rebuild()
    return harness


def test_the_wire_keeps_the_pane_alive_by_no_cycle(qtbot) -> None:
    """The test wiring holds nothing strong: the pane is collectable once let go.

    The pane's own Qt signal connections (a swatch lambda closes over ``self``)
    do form cycles, so it is collected here rather than at refcount zero -
    which is why the conftest collects at a point where nothing is painted.
    What this test rejects is the *test wiring* keeping the pane: the wire
    must hold it weakly, and the pickers must not close over the harness.
    """
    harness = make_pane(qtbot)
    seen: weakref.ReferenceType[PlotPane] = weakref.ref(harness.pane)
    wire = harness.api._listeners[0]  # noqa: SLF001 - the wire the harness subscribed
    del harness
    gc.collect()  # the pane's own signal cycles go here, at a point where nothing is painted
    assert seen() is None  # a wire holding the pane strongly would keep it alive for ever
    assert wire._live() is None  # noqa: SLF001


def choose(combo, data: object) -> None:  # noqa: ANN001 - test helper
    index = combo.findData(data)
    assert index >= 0, f"{data!r} is not offered"
    combo.setCurrentIndex(index)


def click(qtbot, widget: QWidget) -> None:
    qtbot.mouseClick(widget, LEFT)


def table_text(pane: PlotPane, row: int, column: int) -> str:
    item = pane.series_table.item(row, column)
    assert item is not None
    return item.text()


def sensor_lines(lines: int) -> str:
    return "".join(f"T={25 + i}.3,H={60 + i}.2,N={i}\n" for i in range(lines))


def choose_session(harness: Harness, source_id: str) -> None:
    combo = harness.pane.session_combo
    combo.activated.emit(combo.findData(source_id))


# ---- rows ---------------------------------------------------------------------------


class TestRows:
    def test_rebuild_reads_the_rows_that_were_already_there(self, qtbot) -> None:
        harness = make_pane(qtbot)
        harness.api.feed_text(sensor_lines(20), notify=False)  # never delivered to the pane
        assert harness.pane.row_count == 0
        harness.pane.rebuild()
        assert harness.pane.row_count == 20
        assert harness.pane.series_names == ("T", "H", "N")
        assert harness.pane.value_at("T", 3) == 28.3
        assert harness.pane.value_at("N", 19) == 19.0

    def test_a_batch_adds_only_the_rows_the_copy_lacks(self, qtbot) -> None:
        harness = make_pane(qtbot)
        harness.pane.apply_batch(make_batch(0, [1.0, 2.0, 3.0]))
        assert harness.pane.row_count == 3
        harness.pane.apply_batch(make_batch(0, [1.0, 2.0, 3.0]))  # a duplicate changes nothing
        assert harness.pane.row_count == 3
        harness.pane.apply_batch(make_batch(2, [3.0, 4.0, 5.0]))  # overlap: only the new tail
        assert harness.pane.row_count == 5
        assert harness.pane.value_at("ch1", 4) == 5.0

    def test_rows_that_skipped_past_the_display_are_read_back(self, qtbot) -> None:
        harness = make_pane(qtbot)
        harness.api.feed_text(sensor_lines(10), notify=False)
        harness.api.feed_text(sensor_lines(5))  # rows 10..15 do arrive
        assert harness.pane.row_count == 15  # rows 0..10 came from the facade
        assert harness.pane.value_at("N", 0) == 0.0

    def test_a_copy_rebuilt_after_eviction_starts_where_the_rows_start(self, qtbot) -> None:
        harness = make_pane(qtbot)
        harness.api.store = SeriesStore(max_rows=64)
        harness.api.push_values([float(index) for index in range(100)], notify=False)
        assert harness.api.store.first_index > 0
        harness.pane.rebuild()
        assert harness.pane.first_index == harness.api.store.first_index
        assert harness.pane.row_count == harness.api.store.row_count

    def test_a_new_source_restarts_the_copy_from_zero(self, qtbot) -> None:
        harness = make_pane(qtbot)
        harness.api.feed_text(sensor_lines(8))
        harness.api.seed(sources=[serial_info("s1", "sensor")])
        choose_session(harness, "s1")
        assert harness.pane.row_count == 0
        harness.api.feed_text(sensor_lines(3))
        assert harness.pane.row_count == 3

    def test_detaching_keeps_the_rows_on_screen(self, qtbot) -> None:
        harness = make_pane(qtbot)
        harness.api.seed(source=serial_info("s1", "sensor"))
        harness.api.feed_text(sensor_lines(8))
        click(qtbot, harness.pane.detach_button)
        assert harness.pane.row_count == 8
        assert harness.pane.source_label.text() == "未选择数据源"
        assert not harness.pane.detach_button.isEnabled()

    def test_clear_empties_the_copy_and_the_table(self, qtbot) -> None:
        harness = make_pane(qtbot)
        harness.api.feed_text(sensor_lines(8))
        click(qtbot, harness.pane.clear_button)
        assert harness.pane.row_count == 0
        assert harness.pane.series_names == ()
        assert harness.pane.series_table.rowCount() == 0  # the page shows its headers alone
        assert not harness.pane.clear_button.isEnabled()

    def test_a_parser_change_restarts_the_copy(self, qtbot) -> None:
        harness = make_pane(qtbot)
        harness.api.feed_text(sensor_lines(8))
        click(qtbot, harness.pane.apply_parser_button)  # the same spec, re-applied
        assert harness.pane.row_count == 0

    def test_an_overflow_rebuilds_the_copy_and_the_notice_fades(self, qtbot) -> None:
        harness = make_pane(qtbot)
        harness.api.feed_text(sensor_lines(30), notify=False)  # the display missed it all
        assert harness.pane.row_count == 0
        harness.pane.show_overflow(4)
        assert harness.pane.row_count == 30
        assert "丢弃了 4 个显示事件" in harness.pane.notice_text
        qtbot.waitUntil(lambda: harness.pane.notice_text == "", timeout=NOTICE_MS + 2000)

    def test_chunks_the_worker_dropped_are_counted_in_the_status_line(self, qtbot) -> None:
        harness = make_pane(qtbot)
        harness.api.seed(dropped_chunks=4)
        assert "丢弃块 4" in harness.pane.stats_label.text()
        assert "文本行 0" in harness.pane.stats_label.text()

    def test_the_values_past_the_curve_cap_are_counted_in_the_status_line(self, qtbot) -> None:
        # The store keeps 32 curves; what the 33rd column onwards held is not
        # drawn, and the line says how much of it was lost to the cap.
        harness = make_pane(qtbot)
        harness.api.feed_text(",".join(str(index) for index in range(40)) + "\n")
        harness.api.emit_stats()
        assert len(harness.pane.series_names) == 32
        assert "未绘制 8 个数值" in harness.pane.stats_label.text()


# ---- traces and the table ----------------------------------------------------------------


class TestTraces:
    def test_series_list_in_order_of_arrival_with_distinct_colours(self, qtbot) -> None:
        harness = make_pane(qtbot)
        harness.api.feed_text(sensor_lines(3))
        pane = harness.pane
        assert pane.series_table.rowCount() == 3
        assert [table_text(pane, row, 2) for row in range(3)] == ["T", "H", "N"]
        colours = [pane.trace(name).color.name() for name in pane.series_names]
        assert len(set(colours)) == 3

    def test_the_table_shows_last_min_max_from_the_stats(self, qtbot) -> None:
        harness = make_pane(qtbot)
        harness.api.feed_text(sensor_lines(3))
        harness.api.emit_stats()
        pane = harness.pane
        assert [table_text(pane, 0, column) for column in (3, 4, 5)] == ["27.3", "25.3", "27.3"]
        assert [table_text(pane, 2, column) for column in (3, 4, 5)] == ["2", "0", "2"]
        assert pane.stats_label.text().startswith("行 3（保留 3，环形丢弃 0）")

    def test_an_unchecked_series_is_hidden_and_remembered(self, qtbot) -> None:
        harness = make_pane(qtbot)
        harness.api.feed_text(sensor_lines(2))
        pane = harness.pane
        shown = pane.series_table.item(1, 0)
        assert shown is not None
        shown.setCheckState(Qt.CheckState.Unchecked)
        assert pane.trace("H").visible is False
        assert pane.trace("T").visible is True
        assert harness.settings.get(SETTING_SERIES_HIDDEN) == ["H"]
        again = make_pane(qtbot, settings=harness.settings)
        again.api.feed_text(sensor_lines(2))
        assert again.pane.trace("H").visible is False
        assert again.pane.trace("T").visible is True

    def test_rechecking_a_series_shows_it_again(self, qtbot) -> None:
        harness = make_pane(qtbot)
        harness.api.feed_text(sensor_lines(2))
        pane = harness.pane
        shown = pane.series_table.item(0, 0)
        assert shown is not None
        shown.setCheckState(Qt.CheckState.Unchecked)
        shown.setCheckState(Qt.CheckState.Checked)
        assert pane.trace("T").visible is True
        assert harness.settings.get(SETTING_SERIES_HIDDEN) == []

    def test_the_remembered_hidden_names_are_bounded_and_those_on_show_come_first(
        self, qtbot, monkeypatch
    ) -> None:
        # Hidden names are remembered so a series stays hidden next run; the
        # list cannot grow with every series ever hidden.
        monkeypatch.setattr(view, "MAX_REMEMBERED_SERIES", 3)
        harness = make_pane(qtbot)
        harness.api.feed_text(sensor_lines(2))
        pane = harness.pane
        pane._hidden.update(f"old{index}" for index in range(10))  # hidden in earlier runs
        shown = pane.series_table.item(1, 0)
        assert shown is not None
        shown.setCheckState(Qt.CheckState.Unchecked)  # H, on show now
        remembered = harness.settings.get(SETTING_SERIES_HIDDEN)
        assert len(remembered) == 3
        assert "H" in remembered and remembered == sorted(remembered)

    def test_picking_a_colour_recolours_the_series_and_is_remembered(self, qtbot) -> None:
        harness = make_pane(qtbot)
        harness.api.feed_text(sensor_lines(2))
        before = harness.pane.trace("T").color
        harness.colours.append(QColor("#123456"))
        harness.pane._swatches["T"].click()
        assert harness.colour_requests == [before]
        assert harness.pane.trace("T").color.name() == "#123456"
        assert harness.settings.get(SETTING_SERIES_COLORS) == {"T": "#123456"}
        again = make_pane(qtbot, settings=harness.settings)
        again.api.feed_text(sensor_lines(2))
        assert again.pane.trace("T").color.name() == "#123456"
        assert again.pane.trace("H").color.name() != "#123456"

    def test_cancelling_the_colour_dialog_changes_nothing(self, qtbot) -> None:
        harness = make_pane(qtbot)
        harness.api.feed_text(sensor_lines(2))
        before = harness.pane.trace("T").color.name()
        harness.pane._swatches["T"].click()  # the picker answers None
        assert harness.pane.trace("T").color.name() == before
        assert harness.settings.get(SETTING_SERIES_COLORS) is None

    def test_series_that_disappear_leave_the_table(self, qtbot) -> None:
        harness = make_pane(qtbot)
        harness.api.feed_text(sensor_lines(2))
        choose(harness.pane.kind_combo, ParseKind.KEY_VALUE)
        click(qtbot, harness.pane.apply_parser_button)
        harness.api.feed_text("x=1\n")  # the new parser restarted the rows: only x exists
        assert harness.pane.series_names == ("x",)
        assert harness.pane.series_table.rowCount() == 1


# ---- source controls ------------------------------------------------------------------------


class TestSourceControls:
    def test_alive_sessions_are_listed_and_a_closed_one_leaves_the_list(self, qtbot) -> None:
        # The service offers alive sessions only (an opening one counts as
        # alive), so a listed entry carries no state of its own.
        harness = make_pane(qtbot)
        harness.api.seed(sources=[serial_info("s1", "sensor"), serial_info("s2", "gps")])
        combo = harness.pane.session_combo
        assert [combo.itemText(index) for index in range(1, combo.count())] == ["sensor", "gps"]
        assert combo.isEnabled()
        harness.api.seed(
            sources=[serial_info("s1", "sensor"), serial_info("s2", "gps", is_open=False)]
        )
        assert [combo.itemText(index) for index in range(1, combo.count())] == ["sensor"]

    def test_the_combo_shows_the_current_source_in_whatever_order_things_arrive(
        self, qtbot
    ) -> None:
        # The list of sessions and the current source come in different
        # snapshots. With the list first and the attach after it, the combo
        # used to keep its placeholder over an attached source.
        harness = make_pane(qtbot)
        harness.api.seed(sources=[serial_info("s1", "sensor"), serial_info("s2", "gps")])
        combo = harness.pane.session_combo
        assert combo.currentText() == "选择已有串口会话…"
        choose_session(harness, "s1")  # the same list again, a new current source
        assert combo.currentText() == "sensor"
        harness.api.lose_source()  # closed elsewhere: it leaves the list
        assert combo.itemText(1) == "gps" and combo.count() == 2
        assert combo.currentText() == "选择已有串口会话…"

        later = make_pane(qtbot)  # the attach first, the list after it
        later.api.seed(source=serial_info("s9", "imu"))
        later.api.seed(sources=[serial_info("s9", "imu")])
        assert later.pane.session_combo.currentText() == "imu"

    def test_choosing_a_session_attaches_and_names_the_source(self, qtbot) -> None:
        harness = make_pane(qtbot)
        harness.api.seed(sources=[serial_info("s1", "sensor")])
        choose_session(harness, "s1")
        assert harness.api.requests.count("attach_serial") == 1
        assert harness.pane.source_label.text() == "sensor"
        assert harness.pane.state_label.text() == ""
        assert harness.pane.detach_button.isEnabled()

    def test_choosing_the_placeholder_or_the_current_session_does_nothing(self, qtbot) -> None:
        harness = make_pane(qtbot)
        harness.api.seed(sources=[serial_info("s1", "sensor")], source=serial_info("s1", "sensor"))
        harness.pane.session_combo.activated.emit(0)
        choose_session(harness, "s1")
        assert "attach_serial" not in harness.api.requests

    def test_a_session_that_vanished_is_reported_not_crashed(self, qtbot) -> None:
        harness = make_pane(qtbot)
        harness.api.seed(sources=[serial_info("s1", "sensor")])
        harness.api.sources.clear()
        choose_session(harness, "s1")
        assert harness.pane.error_text == messages.source_not_found("s1")

    def test_a_device_port_another_session_holds_is_refused_and_nothing_is_opened(
        self, qtbot
    ) -> None:
        harness = make_pane(qtbot)
        harness.api.busy = {"COM3"}
        harness.serials.append(("COM3", 115200, None))
        click(qtbot, harness.pane.open_serial_button)
        assert harness.pane.error_text == messages.serial_port_busy("COM3")
        assert harness.api.opened == []

    def test_without_a_serial_service_no_session_can_be_opened(self, qtbot) -> None:
        harness = make_pane(qtbot, with_serial=False)
        assert harness.pane.session_combo.count() == 1
        assert not harness.pane.session_combo.isEnabled()
        harness.serials.append(("COM9", 115200, None))
        click(qtbot, harness.pane.open_serial_button)
        assert harness.pane.error_text != ""
        assert harness.api.opened == []

    def test_open_serial_goes_through_the_picker(self, qtbot) -> None:
        harness = make_pane(qtbot)
        harness.serials.append(("COM9", 230400, "lab"))
        click(qtbot, harness.pane.open_serial_button)
        assert harness.api.opened == [("COM9", 230400, "lab")]
        assert harness.pane.source_label.text() == "lab"
        assert harness.pane.state_label.text() == "由绘图工具打开"
        assert harness.api.snapshot().owned is True

    def test_cancelling_the_port_dialog_opens_nothing(self, qtbot) -> None:
        harness = make_pane(qtbot)
        click(qtbot, harness.pane.open_serial_button)
        assert harness.api.opened == []

    def test_a_port_that_fails_to_open_is_explained_and_keeps_the_rows(self, qtbot) -> None:
        harness = make_pane(qtbot)
        harness.api.feed_text(sensor_lines(5))
        harness.api.open_error = SourceError("串口 COM9 打开失败：busy")
        harness.serials.append(("COM9", 115200, None))
        click(qtbot, harness.pane.open_serial_button)
        assert harness.pane.error_text == "串口 COM9 打开失败：busy"
        assert harness.pane.row_count == 5  # a refused request renumbers nothing

    def test_an_unexpected_failure_is_still_shown(self, qtbot) -> None:
        harness = make_pane(qtbot)
        harness.api.open_error = RuntimeError("boom")
        harness.serials.append(("COM9", 115200, None))
        click(qtbot, harness.pane.open_serial_button)
        assert harness.pane.error_text == "打开串口失败：boom"

    def test_a_file_is_loaded_with_the_chosen_encoding(self, qtbot) -> None:
        harness = make_pane(qtbot)
        harness.pane.encoding_combo.setCurrentText("gbk")
        harness.files.append("/tmp/log/a.csv")
        click(qtbot, harness.pane.open_file_button)
        snapshot = harness.api.snapshot()
        assert snapshot.source is not None
        assert snapshot.source.display_name == "a.csv"
        assert snapshot.source.encoding == "gbk"
        assert snapshot.loading is True
        assert harness.pane.state_label.text() == "读取中…"
        assert not harness.pane.open_file_button.isEnabled()
        assert harness.pane.open_file_button.text() == "读取中…"
        assert not harness.pane.session_combo.isEnabled()
        harness.api.finish_loading()
        assert harness.pane.open_file_button.isEnabled()
        assert harness.pane.open_file_button.text() == "打开文件…"
        assert harness.pane.source_label.text() == "a.csv"
        assert harness.settings.get("plot.last.encoding") == "gbk"

    def test_cancelling_the_file_dialog_loads_nothing(self, qtbot) -> None:
        harness = make_pane(qtbot)
        click(qtbot, harness.pane.open_file_button)
        assert "load_file" not in harness.api.requests

    def test_a_refused_file_is_reported_inline_and_keeps_the_rows(self, qtbot) -> None:
        harness = make_pane(qtbot)
        harness.api.feed_text(sensor_lines(4))
        harness.api.load_error = SourceError("文件过大：a.csv 有 90.0 MB，上限 32 MB")
        harness.files.append("/tmp/a.csv")
        click(qtbot, harness.pane.open_file_button)
        assert harness.pane.error_text.startswith("文件过大：a.csv")
        assert harness.pane.row_count == 4

    def test_an_async_file_error_reaches_the_error_label(self, qtbot) -> None:
        harness = make_pane(qtbot)
        harness.files.append("/tmp/missing.csv")
        click(qtbot, harness.pane.open_file_button)
        harness.api.finish_loading(error="文件不存在：/tmp/missing.csv")
        assert harness.pane.error_text == "文件不存在：/tmp/missing.csv"
        assert harness.pane.open_file_button.isEnabled()


# ---- parser bar ------------------------------------------------------------------------------

SPECS = [
    ("auto", ParserSpec()),
    (
        "delimited-semicolon-no-header",
        ParserSpec(kind=ParseKind.DELIMITED, delimiter=";", header=False),
    ),
    ("delimited-tab-header", ParserSpec(kind=ParseKind.DELIMITED, delimiter="\t", header=True)),
    ("delimited-automatic", ParserSpec(kind=ParseKind.DELIMITED)),
    ("key-value", ParserSpec(kind=ParseKind.KEY_VALUE)),
    ("regex", ParserSpec(kind=ParseKind.REGEX, pattern=r"(?P<t>\d+\.?\d*),\s*(?P<h>\d+)")),
    (
        "binary",
        ParserSpec.binary(
            frame_header_hex="AA 55", frame_length=13, field_format="BB8sB", field_names="s p x"
        ),
    ),
    ("binary-big-endian", ParserSpec.binary(frame_length=4, byte_order=">", field_format="HH")),
    (
        "carrying-other-kinds",
        ParserSpec.binary(
            frame_header_hex="AA 55",
            frame_length=13,
            field_format="BB8sB",
            field_names="len seq xor",
        ).replacing(delimiter="|", header=True, pattern=r"(?P<t>\d+)"),
    ),
]


class TestParserBar:
    @pytest.mark.parametrize(("name", "spec"), SPECS, ids=[name for name, _spec in SPECS])
    def test_every_spec_round_trips_through_the_bar(self, qtbot, name, spec) -> None:
        harness = make_pane(qtbot)
        harness.pane.fill_parser_bar(spec)
        assert harness.pane.parser_spec() == spec

    @pytest.mark.parametrize(("name", "spec"), SPECS, ids=[name for name, _spec in SPECS])
    def test_every_spec_survives_the_settings(self, qtbot, name, spec) -> None:
        harness = make_pane(qtbot)
        harness.settings.set(SETTING_PARSER, spec.to_dict())
        assert harness.pane.stored_parser() == spec
        again = make_pane(qtbot, settings=harness.settings, sync=False)
        assert again.pane.parser_spec() == spec  # offered in the bar from the start

    @pytest.mark.parametrize(
        ("kind", "shown"),
        [
            (ParseKind.AUTO, ()),
            (ParseKind.KEY_VALUE, ()),
            (ParseKind.DELIMITED, ("delimiter", "header")),
            (ParseKind.REGEX, ("pattern",)),
            (ParseKind.BINARY, ("hex", "length", "format", "order", "names")),
        ],
    )
    def test_only_the_fields_of_the_chosen_kind_are_shown(self, qtbot, kind, shown) -> None:
        harness = make_pane(qtbot)
        pane = harness.pane
        choose(pane.kind_combo, kind)
        widgets = {
            "delimiter": pane.delimiter_combo,
            "header": pane.header_combo,
            "pattern": pane.pattern_edit,
            "hex": pane.frame_header_edit,
            "length": pane.frame_length_spin,
            "format": pane.field_format_edit,
            "order": pane.byte_order_combo,
            "names": pane.field_names_edit,
        }
        assert set(shown) <= set(widgets)
        for name, widget in widgets.items():
            assert widget.isHidden() == (name not in shown), f"{name} for {kind}"

    def test_what_was_typed_for_the_other_kinds_survives_switching_and_applying(
        self, qtbot
    ) -> None:
        # ParserSpec carries the fields of the kinds not in use; applying one
        # kind must not throw away what the user typed for another.
        harness = make_pane(qtbot)
        pane = harness.pane
        pane.fill_parser_bar(ParserSpec(kind=ParseKind.DELIMITED, delimiter=";", header=False))
        choose(pane.kind_combo, ParseKind.REGEX)
        pane.pattern_edit.setText(r"(?P<x>\d+)")
        click(qtbot, pane.apply_parser_button)
        applied = harness.api.parser
        assert applied.kind is ParseKind.REGEX and applied.pattern == r"(?P<x>\d+)"
        assert (applied.delimiter, applied.header) == (";", False)

        choose(pane.kind_combo, ParseKind.DELIMITED)  # back: still offered
        assert pane.delimiter_combo.currentData() == ";"
        assert pane.header_combo.currentData() is False
        click(qtbot, pane.apply_parser_button)
        assert harness.api.parser.replacing(kind=ParseKind.REGEX) == applied

    def test_a_typed_delimiter_is_taken_literally(self, qtbot) -> None:
        harness = make_pane(qtbot)
        pane = harness.pane
        choose(pane.kind_combo, ParseKind.DELIMITED)
        choose(pane.delimiter_combo, "custom")
        pane.delimiter_combo.setEditText("|")
        assert pane.parser_spec().delimiter == "|"

    def test_a_known_delimiter_fills_its_own_item(self, qtbot) -> None:
        harness = make_pane(qtbot)
        pane = harness.pane
        pane.fill_parser_bar(ParserSpec(kind=ParseKind.DELIMITED, delimiter=";"))
        assert pane.delimiter_combo.currentData() == ";"
        pane.fill_parser_bar(ParserSpec(kind=ParseKind.DELIMITED, delimiter="|"))
        assert pane.delimiter_combo.currentData() == "custom"
        assert pane.delimiter_combo.currentText() == "|"

    def test_applying_a_parser_sends_it_and_saves_it(self, qtbot) -> None:
        harness = make_pane(qtbot)
        pane = harness.pane
        choose(pane.kind_combo, ParseKind.REGEX)
        pane.pattern_edit.setText(r"(?P<x>\d+)")
        click(qtbot, pane.apply_parser_button)
        assert harness.api.parser == ParserSpec(kind=ParseKind.REGEX, pattern=r"(?P<x>\d+)")
        assert harness.settings.get(SETTING_PARSER) == harness.api.parser.to_dict()

    def test_an_unusable_parser_is_explained_and_changes_nothing(self, qtbot) -> None:
        harness = make_pane(qtbot)
        harness.api.feed_text(sensor_lines(4))
        pane = harness.pane
        choose(pane.kind_combo, ParseKind.REGEX)
        pane.pattern_edit.setText("(?P<a>x)(?P<b>")  # does not compile
        click(qtbot, pane.apply_parser_button)
        assert pane.error_text != ""
        assert harness.api.parser == ParserSpec()
        assert pane.row_count == 4
        assert harness.settings.get(SETTING_PARSER) is None

    def test_typing_is_not_clobbered_by_routine_snapshots(self, qtbot) -> None:
        harness = make_pane(qtbot)
        pane = harness.pane
        choose(pane.kind_combo, ParseKind.REGEX)
        pane.pattern_edit.setText(r"(?P<a>\d+)")
        click(qtbot, pane.apply_parser_button)
        pane.pattern_edit.setText(r"(?P<b>\d+)")  # typed, not applied
        harness.api.emit_stats()
        harness.api.seed(dropped_chunks=1)  # a structural push with the same parser
        assert pane.pattern_edit.text() == r"(?P<b>\d+)"
        harness.api.seed(parser=ParserSpec(kind=ParseKind.REGEX, pattern=r"(?P<c>\d+)"))
        assert pane.pattern_edit.text() == r"(?P<c>\d+)"  # applied elsewhere: the bar follows

    def test_an_unusable_saved_parser_is_ignored(self, qtbot) -> None:
        harness = make_pane(qtbot)
        harness.settings.set(
            SETTING_PARSER, ParserSpec(kind=ParseKind.REGEX, pattern="(").to_dict()
        )
        assert harness.pane.stored_parser() is None


# ---- parser page layout -----------------------------------------------------------------------
# The pane docks as a strip across the window: its height is the user's, and no
# parse kind may make the pane demand more of it (a window pushed past the
# screen cannot be resized back by every user).

TEXT_KINDS = (ParseKind.AUTO, ParseKind.DELIMITED, ParseKind.KEY_VALUE, ParseKind.REGEX)
ESSENTIAL_BINARY_FIELDS = (
    "kind_combo",
    "frame_length_spin",
    "field_format_edit",
    "byte_order_combo",
)


def settle(pane: PlotPane) -> None:
    """Run the layout requests that choosing a kind posted (no sleep involved)."""
    for _ in range(4):
        QApplication.processEvents()


def inside_viewport(pane: PlotPane, widget: QWidget) -> bool:
    viewport = pane.parser_scroll.viewport()
    corner = widget.mapTo(viewport, QPoint(0, 0))
    return viewport.rect().contains(QRect(corner, widget.size()))


class TestParserLayout:
    def test_no_parse_kind_raises_the_side_panels_minimum_height(self, qtbot) -> None:
        # The pane's minimum is a fixed frame around the taller of the chart and
        # the side panel, so a side panel of one height for every kind keeps
        # the pane (and with it the window) at one minimum height.
        harness = make_pane(qtbot)
        pane = harness.pane
        pane.side_tabs.setCurrentIndex(2)
        smallest = pane.side_tabs.minimumSizeHint().height()
        for kind in ParseKind:
            choose(pane.kind_combo, kind)
            settle(pane)
            assert pane.side_tabs.minimumSizeHint().height() == smallest, kind

    @pytest.mark.parametrize("kind", TEXT_KINDS, ids=[kind.value for kind in TEXT_KINDS])
    def test_a_text_kind_fits_the_strip_whole(self, qtbot, kind) -> None:
        harness = make_pane(qtbot)
        pane = harness.pane
        pane.resize(pane.minimumSizeHint())
        pane.side_tabs.setCurrentIndex(2)
        choose(pane.kind_combo, kind)
        settle(pane)
        assert pane.parser_scroll.verticalScrollBar().maximum() == 0

    def test_the_binary_essentials_are_in_view_even_in_the_smallest_strip(self, qtbot) -> None:
        harness = make_pane(qtbot)
        pane = harness.pane
        pane.resize(pane.minimumSizeHint())
        pane.side_tabs.setCurrentIndex(2)
        choose(pane.kind_combo, ParseKind.BINARY)
        settle(pane)
        for name in (*ESSENTIAL_BINARY_FIELDS, "apply_parser_button"):
            assert inside_viewport(pane, getattr(pane, name)), name

    def test_a_tall_pane_shows_every_field_of_every_kind_without_scrolling(self, qtbot) -> None:
        harness = make_pane(qtbot)  # 760 px tall
        pane = harness.pane
        pane.side_tabs.setCurrentIndex(2)
        for kind in ParseKind:
            choose(pane.kind_combo, kind)
            settle(pane)
            assert pane.parser_scroll.verticalScrollBar().maximum() == 0, kind
            for name in (
                "kind_combo",
                "delimiter_combo",
                "header_combo",
                "pattern_edit",
                "frame_header_edit",
                "frame_length_spin",
                "byte_order_combo",
                "field_format_edit",
                "field_names_edit",
                "apply_parser_button",
            ):
                widget = getattr(pane, name)
                if not widget.isHidden():
                    assert inside_viewport(pane, widget), f"{name} for {kind}"


# ---- display options -----------------------------------------------------------------------


class TestDisplayOptions:
    def test_window_mode_and_size_drive_the_chart_and_are_saved(self, qtbot) -> None:
        harness = make_pane(qtbot)
        pane = harness.pane
        assert pane.chart.window_points == DEFAULT_WINDOW_POINTS
        pane.window_spin.setValue(50)
        assert pane.chart.window_points == 50
        assert harness.settings.get(SETTING_WINDOW_POINTS) == 50
        pane.window_combo.setCurrentIndex(1)
        assert pane.chart.follow_all
        assert not pane.window_spin.isEnabled()
        assert harness.settings.get(SETTING_WINDOW_MODE) == "all"
        pane.window_combo.setCurrentIndex(0)
        assert not pane.chart.follow_all
        assert pane.window_spin.isEnabled()

    def test_settings_restore_the_window(self, qtbot) -> None:
        settings = SettingsService(defaults={SETTING_WINDOW_MODE: "all", SETTING_WINDOW_POINTS: 77})
        harness = make_pane(qtbot, settings=settings)
        assert harness.pane.chart.follow_all
        assert harness.pane.chart.window_points == 77
        assert harness.pane.window_spin.value() == 77
        assert harness.pane.window_combo.currentData() == "all"

    def test_the_follow_checkbox_tracks_the_chart_both_ways(self, qtbot) -> None:
        harness = make_pane(qtbot)
        harness.api.feed_text(sensor_lines(100))
        pane = harness.pane
        assert pane.follow_check.isChecked()
        pane.chart.zoom_x(0.5)
        assert not pane.follow_check.isChecked()
        pane.follow_check.setChecked(True)
        assert pane.chart.following

    def test_reset_zoom_returns_to_the_automatic_view(self, qtbot) -> None:
        harness = make_pane(qtbot)
        harness.api.feed_text(sensor_lines(100))
        pane = harness.pane
        pane.chart.grab()
        pane.chart.zoom_x(0.5)
        pane.chart.zoom_y(0.5)
        assert not pane.chart.y_auto
        click(qtbot, pane.reset_button)
        assert pane.chart.y_auto and pane.chart.following
        assert pane.follow_check.isChecked()

    def test_the_pane_says_how_to_navigate_the_chart(self, qtbot) -> None:
        harness = make_pane(qtbot)
        hint = harness.pane.chart_hint.text()
        assert "滚轮缩放" in hint
        assert "双指滑动" in hint and "捏合缩放" in hint and "双击复位" in hint
        assert not harness.pane.chart_hint.isHidden()

    def test_the_zoom_buttons_scale_the_visible_span(self, qtbot) -> None:
        harness = make_pane(qtbot)
        harness.api.feed_text(sensor_lines(100))
        pane = harness.pane
        pane.chart.grab()
        x0, x1 = pane.chart.range_x()
        click(qtbot, pane.zoom_in_button)
        zoomed = pane.chart.range_x()
        assert zoomed[1] - zoomed[0] == pytest.approx((x1 - x0) * 0.8)
        click(qtbot, pane.zoom_out_button)
        back = pane.chart.range_x()
        assert back[1] - back[0] == pytest.approx(x1 - x0)
        assert not pane.chart.following  # a zoom is a view the user chose

    def test_the_zoom_buttons_are_safe_without_data(self, qtbot) -> None:
        harness = make_pane(qtbot)
        pane = harness.pane
        pane.chart.grab()  # no rows: no frame yet
        click(qtbot, pane.zoom_in_button)
        click(qtbot, pane.zoom_out_button)
        assert pane.chart.range_x() == (0.0, 0.0)
        assert pane.error_text == ""
        assert pane.chart.following and pane.chart.y_auto

    def test_pause_holds_the_picture_while_rows_keep_coming(self, qtbot) -> None:
        harness = make_pane(qtbot)
        harness.api.feed_text(sensor_lines(100))
        pane = harness.pane
        assert pane.chart.range_x() == (0.0, 100.0)
        pane.pause_check.setChecked(True)
        assert pane.is_paused
        harness.api.feed_text(sensor_lines(50))
        assert pane.row_count == 150  # the copy grows in the background
        assert pane.chart.range_x() == (0.0, 100.0)  # the picture stays where it was
        pane.pause_check.setChecked(False)
        assert not pane.is_paused
        assert pane.chart.range_x() == (0.0, 150.0)

    def test_a_view_chosen_while_paused_stays_when_the_pause_ends(self, qtbot) -> None:
        harness = make_pane(qtbot)
        harness.api.feed_text(sensor_lines(100))
        pane = harness.pane
        pane.pause_check.setChecked(True)
        pane.chart.zoom_x(0.5)  # the user looks at something while paused
        chosen = pane.chart.range_x()
        harness.api.feed_text(sensor_lines(50))
        pane.pause_check.setChecked(False)
        assert pane.chart.range_x() == chosen  # not the newest 100 rows
        assert not pane.chart.following and not pane.follow_check.isChecked()

    def test_the_smallest_window_stays_as_wide_when_dragged(self, qtbot) -> None:
        # The control's minimum is the chart's smallest span. With a narrower
        # window allowed (two rows against the chart's four) the first drag
        # widened the view without the user asking for it.
        harness = make_pane(qtbot)
        harness.api.feed_text(sensor_lines(20))
        pane = harness.pane
        smallest = pane.window_spin.minimum()
        assert smallest == MIN_SPAN
        pane.window_spin.setValue(smallest)
        assert pane.chart.range_x() == (20.0 - MIN_SPAN, 20.0)
        pane.chart.resize(420, 260)  # laid out by hand: no event loop ran yet
        pane.chart.grab()
        middle = centre(pane.chart)
        drag(pane.chart, middle, middle + QPoint(60, 0))
        x0, x1 = pane.chart.range_x()
        assert x1 - x0 == pytest.approx(MIN_SPAN)  # as wide as before, and moved left
        assert 20.0 - MIN_SPAN - 1.0 < x0 < 20.0 - MIN_SPAN
        assert not pane.chart.following

    def test_the_scrollbar_works_only_when_not_following(self, qtbot) -> None:
        harness = make_pane(qtbot)
        harness.api.feed_text(sensor_lines(1000))
        pane = harness.pane
        assert not pane.scrollbar.isEnabled()
        pane.window_combo.setCurrentIndex(1)
        pane.chart.zoom_x(0.5)
        assert pane.scrollbar.isEnabled()
        pane.scrollbar.setValue(300)
        assert pane.chart.range_x() == (300.0, 800.0)
        pane.follow_check.setChecked(True)
        assert not pane.scrollbar.isEnabled()


class TestSaveImage:
    def test_the_chart_is_saved_as_png_and_the_path_is_reported(self, qtbot, tmp_path) -> None:
        harness = make_pane(qtbot)
        harness.api.feed_text(sensor_lines(20))
        target = tmp_path / "chart"  # no suffix: the pane appends .png
        harness.images.append(str(target))
        click(qtbot, harness.pane.save_image_button)
        saved = tmp_path / "chart.png"
        assert saved.is_file()
        assert saved.read_bytes().startswith(b"\x89PNG\r\n\x1a\n")
        assert "图片已保存" in harness.pane.notice_text
        assert str(saved) in harness.pane.notice_text

    def test_cancelling_the_chooser_writes_nothing(self, qtbot, tmp_path) -> None:
        harness = make_pane(qtbot)
        harness.api.feed_text(sensor_lines(20))
        harness.images.append(None)
        click(qtbot, harness.pane.save_image_button)
        assert list(tmp_path.iterdir()) == []
        assert harness.pane.notice_text == "" and harness.pane.error_text == ""

    def test_a_failed_save_is_reported_and_writes_no_notice(self, qtbot, tmp_path) -> None:
        harness = make_pane(qtbot)
        harness.api.feed_text(sensor_lines(20))
        harness.images.append(str(tmp_path / "missing" / "chart.png"))
        click(qtbot, harness.pane.save_image_button)
        assert "保存图片失败" in harness.pane.error_text
        assert harness.pane.notice_text == ""

    def test_the_button_waits_for_rows(self, qtbot) -> None:
        harness = make_pane(qtbot)
        assert not harness.pane.save_image_button.isEnabled()
        harness.api.feed_text(sensor_lines(3))
        assert harness.pane.save_image_button.isEnabled()


class TestClearConfirmation:
    def test_clearing_asks_first_and_a_refusal_keeps_the_rows(self, qtbot) -> None:
        harness = make_pane(qtbot)
        harness.api.feed_text(sensor_lines(20))
        harness.confirm_answers.append(False)
        click(qtbot, harness.pane.clear_button)
        assert harness.pane.row_count == 20
        assert "clear" not in harness.api.requests
        assert harness.confirmations and "无法恢复" in harness.confirmations[0][1]

    def test_consent_clears_the_rows(self, qtbot) -> None:
        harness = make_pane(qtbot)
        harness.api.feed_text(sensor_lines(20))
        harness.confirm_answers.append(True)
        click(qtbot, harness.pane.clear_button)
        assert harness.pane.row_count == 0
        assert "clear" in harness.api.requests


# ---- errors -----------------------------------------------------------------------


class TestErrors:
    def test_a_snapshot_error_is_shown_until_an_action_succeeds(self, qtbot) -> None:
        harness = make_pane(qtbot)
        harness.api.seed(error="串口 COM9 打开失败：busy")
        assert harness.pane.error_text == "串口 COM9 打开失败：busy"
        harness.api.seed(error=None)
        assert harness.pane.error_text == ""

    def test_stats_pushes_do_not_wipe_an_error(self, qtbot) -> None:
        harness = make_pane(qtbot)
        harness.api.seed(error="x")
        harness.api.emit_stats()
        assert harness.pane.error_text == "x"

    def test_a_source_that_dies_keeps_the_rows_and_explains(self, qtbot) -> None:
        harness = make_pane(qtbot)
        harness.api.seed(source=serial_info("s1", "sensor"))
        harness.api.feed_text(sensor_lines(6))
        harness.api.lose_source("数据源不可用：sensor：device lost")
        assert harness.pane.row_count == 6
        assert harness.pane.error_text == "数据源不可用：sensor：device lost"
        assert harness.pane.state_label.text() == "已断开（已收到的数据保留）"

    def test_a_request_error_is_cleared_by_the_next_successful_request(self, qtbot) -> None:
        harness = make_pane(qtbot)
        harness.api.seed(source=serial_info("s1", "sensor"))
        harness.api.detach_error = RuntimeError("boom")
        click(qtbot, harness.pane.detach_button)
        assert harness.pane.error_text == "断开失败：boom"
        harness.api.detach_error = None
        click(qtbot, harness.pane.detach_button)
        assert harness.pane.error_text == ""

    def test_an_overflow_whose_rebuild_fails_says_so_and_never_claims_a_rebuild(
        self, qtbot
    ) -> None:
        harness = make_pane(qtbot)
        harness.api.feed_text(sensor_lines(30), notify=False)
        harness.api.read_rows_error = RuntimeError("读不出")
        harness.pane.show_overflow(4)  # a Qt slot: nothing may escape it
        assert "丢弃了 4 个显示事件" in harness.pane.error_text
        assert "重建失败" in harness.pane.error_text and "读不出" in harness.pane.error_text
        assert harness.pane.notice_text == ""  # the notice that says "rebuilt" stays down
        assert harness.pane.row_count == 0  # and nothing pretends the rows are there

    def test_an_owned_session_that_dies_says_whose_it_was_and_that_it_is_gone(self, qtbot) -> None:
        harness = make_pane(qtbot)
        harness.api.open_serial("COM9")
        harness.api.lose_source("数据源不可用：COM9：device lost")
        assert harness.pane.state_label.text() == "由绘图工具打开，已断开（已收到的数据保留）"


# ---- settings ---------------------------------------------------------------------------
# The pane is filled from the settings and writes them from the user's actions
# only. Every write runs inside a Qt slot, where an exception would end the
# application: a store that cannot be written is reported there instead.


class TestSettings:
    def test_building_the_pane_writes_nothing_to_the_settings(self, qtbot) -> None:
        # Filling a control is not the user changing it: a slot that saves
        # would write the default window size over a missing key.
        store = CountingStore()
        settings = SettingsService(store)
        make_pane(qtbot, settings=settings)
        assert store.saves == 0
        assert not settings.has(SETTING_WINDOW_POINTS) and not settings.has(SETTING_WINDOW_MODE)

    def test_the_user_changing_a_value_is_what_saves(self, qtbot) -> None:
        store = CountingStore()
        settings = SettingsService(store)
        harness = make_pane(qtbot, settings=settings)
        harness.pane.window_spin.setValue(50)
        assert store.saves == 1 and store.data[SETTING_WINDOW_POINTS] == 50

    def test_a_store_that_cannot_be_written_is_reported_and_the_setting_holds_for_this_run(
        self, qtbot
    ) -> None:
        settings = SettingsService(CountingStore(refuse=True))
        harness = make_pane(qtbot, settings=settings)  # builds: no write, no raise
        pane = harness.pane
        pane.window_spin.setValue(50)  # a Qt slot: nothing may escape it
        assert pane.error_text.startswith("设置保存失败")
        assert "本次运行仍然有效" in pane.error_text
        assert settings.get(SETTING_WINDOW_POINTS) == 50  # holds for this run
        assert pane.chart.window_points == 50
        harness.api.seed(sources=[serial_info("s1", "sensor")])
        choose_session(harness, "s1")  # the next thing the user asked for works
        assert pane.error_text == "" and pane.source_label.text() == "sensor"

    def test_every_remembered_value_goes_through_the_report(self, qtbot) -> None:
        """Each control that remembers something reports a store that refuses."""
        settings = SettingsService(CountingStore(refuse=True))
        harness = make_pane(qtbot, settings=settings)
        pane = harness.pane
        harness.api.feed_text(sensor_lines(2))
        harness.colours.append(QColor("#123456"))
        shown = pane.series_table.item(0, 0)
        assert shown is not None

        def hide() -> None:
            shown.setCheckState(Qt.CheckState.Unchecked)

        def load() -> None:
            harness.files.append("/tmp/a.csv")
            click(qtbot, pane.open_file_button)

        for what, act in (
            ("window points", lambda: pane.window_spin.setValue(50)),
            ("window mode", lambda: pane.window_combo.setCurrentIndex(1)),
            ("colours", lambda: pane._swatches["T"].click()),
            ("hidden series", hide),
            ("last encoding", load),
            ("parser", lambda: click(qtbot, pane.apply_parser_button)),
        ):
            pane._hide_error()
            act()  # inside a Qt slot in the application
            assert pane.error_text.startswith("设置保存失败"), what

    @pytest.mark.parametrize(
        "points", ["abc", 1, -5, 2, 3, True, None, [], 3.5], ids=repr
    )
    def test_a_window_size_that_is_not_a_count_falls_back_to_the_default(
        self, qtbot, points
    ) -> None:
        # The settings file is the user's to edit: a wrong shape is taken as absent.
        settings = SettingsService(CountingStore({SETTING_WINDOW_POINTS: points}))
        harness = make_pane(qtbot, settings=settings)
        assert harness.pane.window_spin.value() == DEFAULT_WINDOW_POINTS
        assert harness.pane.chart.window_points == DEFAULT_WINDOW_POINTS

    def test_a_window_size_past_the_controls_maximum_is_clamped(self, qtbot) -> None:
        settings = SettingsService(CountingStore({SETTING_WINDOW_POINTS: 10**12}))
        harness = make_pane(qtbot, settings=settings)
        pane = harness.pane
        assert pane.window_spin.value() == pane.window_spin.maximum()
        assert pane.chart.window_points == pane.window_spin.maximum()

    def test_values_of_the_wrong_shape_are_taken_as_absent(self, qtbot) -> None:
        settings = SettingsService(
            CountingStore(
                {
                    SETTING_SERIES_COLORS: ["not", "a", "dict"],
                    SETTING_SERIES_HIDDEN: 42,
                    SETTING_WINDOW_MODE: None,
                }
            )
        )
        harness = make_pane(qtbot, settings=settings)
        harness.api.feed_text(sensor_lines(2))
        assert not harness.pane.chart.follow_all  # not "all": the default window
        assert all(harness.pane.trace(name).visible for name in harness.pane.series_names)

    def test_the_refusal_reaches_the_log_as_a_chinese_sentence(self, qtbot, caplog) -> None:
        # The workbench log panel shows what the user reads: the sentence is Chinese.
        settings = SettingsService(CountingStore(refuse=True))
        harness = make_pane(qtbot, settings=settings)
        with caplog.at_level(logging.ERROR):
            harness.pane.window_spin.setValue(50)
        assert "保存失败" in caplog.text and "本次运行仍然有效" in caplog.text
