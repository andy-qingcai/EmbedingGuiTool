"""HeatmapPane tests: frames on show, source controls, frame-format bar, display options,
playback, errors, settings.

The pane is driven the way the module drives it: the fake api delivers its
events synchronously to a small adapter that forwards them to the pane.
"""

from __future__ import annotations

import logging
import weakref
from collections.abc import Callable
from dataclasses import dataclass, field

import pytest
from PyQt6.QtCore import QCoreApplication, QEvent, QPoint, Qt
from PyQt6.QtWidgets import QApplication, QDialog, QScrollArea, QWidget

from egt.platform.application.settings import SettingsService
from egt.tools.heatmap.application import messages
from egt.tools.heatmap.application.dtos import FrameNotice
from egt.tools.heatmap.application.ports import SourceError
from egt.tools.heatmap.domain.frame_decoder import frame_layout
from egt.tools.heatmap.domain.spec import CELL_FORMATS, MAX_CELLS, MAX_FRAME_BYTES, FrameSpec
from egt.tools.heatmap.presentation.view import (
    FILE_FILTER,
    SETTING_COLORMAP,
    SETTING_FPS,
    SETTING_GRID_LINES,
    SETTING_RANGE,
    SETTING_SPEC,
    HeatmapPane,
    describe_layout,
    format_time_ns,
)
from tests.gui.heatmap.fake_api import (
    _FIXED_TS_NS,
    FRAME64,
    QUAD,
    SPEC_QUAD,
    FakeHeatmapApi,
    file_info,
    serial_info,
)
from tests.gui.heatmap.test_grid import centre, hover
from tests.support.settings_store import CountingStore

pytestmark = pytest.mark.gui

LEFT = Qt.MouseButton.LeftButton
#: ``AA 55 | seq | 2 x 2 uint8 | xor``: the simulated matrix device in miniature.
SPEC_FRAMED = FrameSpec(header_hex="AA 55", rows=2, cols=2, cell_offset=1, frame_length=8)
SPECS = [
    ("default", FrameSpec()),
    ("framed", SPEC_FRAMED),
    ("wide", FrameSpec(rows=32, cols=24, cell_format="f")),
    (
        "big_endian",
        FrameSpec(header_hex="55 AA FF", rows=1, cols=3, cell_format="h", byte_order=">"),
    ),
    ("long", FrameSpec(rows=4, cols=4, frame_length=MAX_FRAME_BYTES, cell_offset=7)),
]


# ---- helpers ----------------------------------------------------------------------


class Wire:
    """What the module's bridge does, without the queue: events straight into the pane.

    The pane is held *weakly*, and that is load-bearing: the pane holds the api,
    the api holds its listeners. A wire that held the pane strongly would close
    the cycle pane -> api -> wire -> pane, and once the test let go of its pane
    that cycle would be garbage waiting for a collection - which may run right
    inside the pane's own paintEvent (Python code allocates), destroying the
    widget under its painter. ``test_the_wire_keeps_the_pane_alive_by_no_cycle``
    pins it; without it the suite segfaults in ``QPainter.fillRect`` at random.
    """

    def __init__(self, pane: HeatmapPane) -> None:
        self._pane: weakref.ReferenceType[HeatmapPane] = weakref.ref(pane)

    def _live(self) -> HeatmapPane | None:
        return self._pane()

    def on_frames(self, notice) -> None:  # noqa: ANN001 - HeatmapListener
        pane = self._live()
        if pane is not None:
            pane.apply_notice(notice)

    def on_snapshot(self, snapshot) -> None:  # noqa: ANN001 - HeatmapListener
        pane = self._live()
        if pane is not None:
            pane.apply_snapshot(snapshot)

    def on_stats(self, snapshot) -> None:  # noqa: ANN001 - HeatmapListener
        pane = self._live()
        if pane is not None:
            pane.apply_stats(snapshot)


@dataclass
class Harness:
    api: FakeHeatmapApi
    settings: SettingsService
    pane: HeatmapPane = field(init=False)
    files: list[str | None] = field(default_factory=list)
    serials: list[tuple[str, int, str | None] | None] = field(default_factory=list)
    confirmations: list[tuple[str, str]] = field(default_factory=list)
    confirm_answers: list[bool] = field(default_factory=list)


def make_pane(
    qtbot,
    *,
    settings: SettingsService | None = None,
    sync: bool = True,
    prepare: Callable[[FakeHeatmapApi], None] | None = None,
    **keywords: object,
) -> Harness:
    """A pane over a fresh fake api, already synced with it unless ``sync`` says not to.

    ``prepare`` runs before the pane exists (state the tool is activated into).
    """
    harness = Harness(api=FakeHeatmapApi(**keywords), settings=settings or SettingsService())  # type: ignore[arg-type]
    if prepare is not None:
        prepare(harness.api)
    # The pickers close over the lists, not over the harness: the harness holds
    # the pane, so a picker that held the harness would make pane <-> harness a
    # cycle - garbage after the test, collected whenever, possibly mid-paint.
    files, serials = harness.files, harness.serials
    confirmations, answers = harness.confirmations, harness.confirm_answers
    pane = HeatmapPane(
        harness.api,
        settings=harness.settings,
        file_picker=lambda _parent: files.pop(0) if files else None,
        serial_picker=lambda *_args: serials.pop(0) if serials else None,
        confirmer=lambda title, message: (
            confirmations.append((title, message)),
            answers.pop(0) if answers else True,
        )[1],
    )
    harness.pane = pane
    qtbot.addWidget(pane)
    pane.resize(760, 420)
    pane.show()
    harness.api.subscribe(Wire(pane))
    if sync:
        pane.rebuild()
    return harness


def choose(combo, data: object) -> None:  # noqa: ANN001 - test helper
    index = combo.findData(data)
    assert index >= 0, f"{data!r} is not offered"
    combo.setCurrentIndex(index)


def click(qtbot, widget: QWidget) -> None:
    qtbot.mouseClick(widget, LEFT)


def choose_session(harness: Harness, source_id: str) -> None:
    combo = harness.pane.session_combo
    index = combo.findData(source_id)
    combo.setCurrentIndex(index)  # what the popup does before it emits activated
    combo.activated.emit(index)


def use_quads(api: FakeHeatmapApi) -> None:
    """Read the stream as 2 x 2 uint8 frames, headerless."""
    api.set_spec(SPEC_QUAD)


def feed(api: FakeHeatmapApi, count: int, *, start: int = 0, **keywords: object) -> None:
    """Push ``count`` quad frames; ``start`` only tells their timestamps apart."""
    for number in range(start, start + count):
        api.feed(QUAD, timestamp_ns=_FIXED_TS_NS + number * 1_000_000, **keywords)  # type: ignore[arg-type]


def quads_pane(qtbot, count: int = 0, **pane_keywords: object) -> Harness:
    """A pane whose stream is already ``count`` quad frames long."""
    harness = make_pane(qtbot, **pane_keywords)
    use_quads(harness.api)
    feed(harness.api, count)
    return harness


def load_file(harness: Harness, path: str = "/tmp/a.bin") -> None:
    harness.files.append(path)
    harness.pane.open_file_button.click()


def test_a_port_dialog_does_not_outlive_its_use(qtbot, monkeypatch) -> None:
    # Each visit used to leave a hidden dialog (and, until its scan ended, a
    # thread) under the pane, all holding the api and the settings.
    from egt.tools.heatmap.presentation.open_dialog import OpenSerialDialog
    from egt.tools.heatmap.presentation.view import default_serial_picker

    monkeypatch.setattr(OpenSerialDialog, "exec", lambda self: QDialog.DialogCode.Rejected)
    parent = QWidget()
    qtbot.addWidget(parent)
    parent.show()
    for _ in range(2):
        assert default_serial_picker(parent, FakeHeatmapApi(), SettingsService()) is None
    QCoreApplication.sendPostedEvents(None, QEvent.Type.DeferredDelete)
    assert parent.findChildren(QDialog) == []


def test_the_wire_keeps_the_pane_alive_by_no_cycle(qtbot) -> None:
    """A pane the test let go of is destroyed at once - not collected later, mid-paint."""
    harness = quads_pane(qtbot, 2)
    seen: weakref.ReferenceType[HeatmapPane] = weakref.ref(harness.pane)
    wire = harness.api._listeners[0]  # noqa: SLF001 - the wire the harness subscribed
    del harness
    assert seen() is None  # the pane went with the last reference to it, at once
    assert wire._live() is None  # noqa: SLF001 - the wire holds nothing that keeps it alive


# ---- frames on show --------------------------------------------------------------------


class TestFramesOnShow:
    def test_the_first_sync_shows_the_newest_frame_that_was_already_there(self, qtbot) -> None:
        def already_there(api: FakeHeatmapApi) -> None:
            use_quads(api)
            feed(api, 3, notify=False)

        harness = make_pane(qtbot, prepare=already_there)
        pane = harness.pane
        assert pane.shown_index == 2
        assert pane.shown_frame is not None and pane.shown_frame.index == 2
        assert list(pane.shown_frame.cells) == [1.0, 2.0, 3.0, 4.0]
        assert pane.grid.frame is pane.shown_frame
        assert pane.frame_label.text() == "第 2 帧 / 共 3 帧（保留 3）"

    def test_a_notice_makes_the_pane_fetch_the_newest_frame(self, qtbot) -> None:
        harness = quads_pane(qtbot, 3)
        assert (harness.pane.shown_index, harness.pane.grid.frame.index) == (2, 2)  # type: ignore[union-attr]
        feed(harness.api, 2, start=3)
        assert harness.pane.shown_index == 4
        assert harness.pane.frame_label.text() == "第 4 帧 / 共 5 帧（保留 5）"

    def test_only_the_frame_on_show_is_fetched_never_the_whole_history(self, qtbot) -> None:
        harness = quads_pane(qtbot)
        use_quads(harness.api)
        before = harness.api.requests.count("read_frame")
        feed(harness.api, 50)
        assert harness.pane.shown_index == 49
        assert harness.api.requests.count("read_frame") - before <= 52  # one per notice

    def test_a_new_source_restarts_the_numbering(self, qtbot) -> None:
        harness = quads_pane(qtbot, 3)
        harness.api.seed(sources=[serial_info("s1", "sensor")])
        choose_session(harness, "s1")
        assert harness.pane.shown_index is None and harness.pane.grid.frame is None
        feed(harness.api, 1)
        assert harness.pane.shown_index == 0

    def test_detaching_keeps_the_frames_on_screen(self, qtbot) -> None:
        harness = quads_pane(qtbot, 3)
        harness.api.detach()
        assert harness.pane.shown_index == 2 and harness.pane.grid.frame is not None
        assert harness.pane.source_label.text() == "未选择数据源"

    def test_clear_asks_first_and_a_refusal_keeps_the_frames(self, qtbot) -> None:
        harness = quads_pane(qtbot, 3)
        harness.confirm_answers.append(False)
        click(qtbot, harness.pane.clear_button)
        assert harness.pane.shown_index == 2 and harness.pane.grid.frame is not None
        assert "clear" not in harness.api.requests
        assert harness.confirmations and "无法恢复" in harness.confirmations[0][1]

    def test_clear_consent_empties_the_picture(self, qtbot) -> None:
        harness = quads_pane(qtbot, 3)
        harness.confirm_answers.append(True)
        click(qtbot, harness.pane.clear_button)
        assert harness.pane.shown_index is None and harness.pane.grid.frame is None
        assert "clear" in harness.api.requests

    def test_clear_empties_the_picture_and_the_controls(self, qtbot) -> None:
        harness = quads_pane(qtbot, 3)
        assert harness.pane.clear_button.isEnabled()
        click(qtbot, harness.pane.clear_button)
        pane = harness.pane
        assert pane.shown_index is None and pane.grid.frame is None
        assert pane.frame_label.text() == "还没有帧"
        assert not pane.clear_button.isEnabled() and not pane.play_button.isEnabled()
        assert not pane.slider.isEnabled()

    def test_clear_is_offered_as_soon_as_a_frame_notice_says_so(self, qtbot) -> None:
        # Frames announce themselves; a snapshot can be a quarter of a second behind them.
        harness = quads_pane(qtbot, 0)
        assert not harness.pane.clear_button.isEnabled()
        harness.api.feed(QUAD, notify=False)
        harness.api._listeners[0].on_frames(  # noqa: SLF001 - the notice alone, no stats
            FrameNotice(first_index=0, latest=0, total=1)
        )
        assert harness.pane.clear_button.isEnabled()
        assert harness.pane.snapshot is not None and harness.pane.snapshot.total == 0

    def test_another_frame_spec_redraws_the_index_on_show(self, qtbot) -> None:
        # The same index is another frame after a re-split: the picture must follow.
        harness = quads_pane(qtbot, 3)
        harness.pane.back_button.click()  # hold frame 1
        assert harness.pane.shown_index == 1
        harness.api.set_spec(FrameSpec(rows=4, cols=1))  # the same bytes, read as one column
        pane = harness.pane
        assert pane.shown_index == 1
        assert pane.shown_frame is not None
        assert (pane.shown_frame.rows, pane.shown_frame.cols) == (4, 1)

    def test_the_frame_on_show_evicted_is_replaced_and_reported(self, qtbot) -> None:
        harness = quads_pane(qtbot, 3, max_frames=3)
        harness.pane.first_button.click()  # hold frame 0
        harness.api.feed(QUAD * 2, timestamp_ns=_FIXED_TS_NS + 3_000_000)  # two frames, one notice
        pane = harness.pane
        assert pane.shown_index == 2  # the oldest the history still holds
        assert pane.notice_text == "正在看的第 0 帧已被淘汰，跳到最早保留的第 2 帧"
        assert (pane.slider.minimum(), pane.slider.value()) == (2, 2)

    def test_an_overflow_lines_the_pane_up_with_the_worker(self, qtbot) -> None:
        def already_there(api: FakeHeatmapApi) -> None:
            use_quads(api)
            feed(api, 4, notify=False)  # frames the display never heard of

        harness = make_pane(qtbot, sync=False, prepare=already_there)
        assert harness.pane.shown_index is None
        harness.pane.show_overflow(2)  # a Qt slot: nothing may escape it
        assert "丢弃了 2 个显示事件" in harness.pane.notice_text
        assert harness.pane.shown_index == 3

    def test_the_placeholder_names_what_is_missing(self, qtbot) -> None:
        harness = make_pane(qtbot)
        grid = harness.pane.grid
        assert grid._placeholder == "选择一个数据源：串口会话或文件"  # noqa: SLF001
        harness.api.seed(source=serial_info("s1", "sensor"))
        assert "帧格式" in grid._placeholder  # noqa: SLF001
        load_file(harness)
        assert grid._placeholder == "读取文件中…"  # noqa: SLF001

    def test_a_frame_behind_a_hole_is_pointed_out(self, qtbot) -> None:
        harness = quads_pane(qtbot, 1)
        harness.api.feed(QUAD, timestamp_ns=_FIXED_TS_NS + 1_000_000, gap=True)
        assert "数据空洞" in harness.pane.notice_text
        assert "空洞 1" in harness.pane.stats_label.text()
        assert "丢弃块 1" in harness.pane.stats_label.text()

    def test_hovering_a_cell_names_it_in_the_status_row(self, qtbot) -> None:
        harness = quads_pane(qtbot, 1)
        pane = harness.pane
        pane.grid.grab()  # paint once, so the layout is known
        layout = pane.grid._layout  # noqa: SLF001
        assert layout is not None
        hover(pane.grid, *centre(layout, 1, 0))
        assert pane.hover_label.text() == "行 1，列 0：3"

    def test_the_status_page_explains_the_frame_layout_and_the_counters(self, qtbot) -> None:
        harness = quads_pane(qtbot, 2)
        page = harness.pane.status_page.text()
        assert "共 2 帧；保留 2 帧（从第 0 帧起），淘汰 0 帧。" in page
        assert describe_layout(frame_layout(SPEC_QUAD)) in page
        assert "最新一帧到达：" in page
        assert harness.pane.stats_label.text() == (
            "帧 2（保留 2，淘汰 0） · 跳过 0 字节 · 空洞 0 · 丢弃块 0"
        )

    def test_the_status_page_says_when_a_rebuild_cannot_cover_everything(self, qtbot) -> None:
        from egt.tools.heatmap.application.dtos import HeatmapSnapshot

        harness = make_pane(qtbot)
        harness.pane.apply_stats(
            HeatmapSnapshot(revision=2, total=9, retained=9, retained_dropped_bytes=12345)
        )
        page = harness.pane.status_page.text()
        assert "12,345" in page and "重建窗口" in page

    def test_without_any_data_the_status_page_says_so(self, qtbot) -> None:
        harness = make_pane(qtbot)
        assert harness.pane.status_page.text() == "还没有数据。"
        assert harness.pane.stats_label.text() == (
            "帧 0（保留 0，淘汰 0） · 跳过 0 字节 · 空洞 0 · 丢弃块 0"
        )


# ---- source controls -------------------------------------------------------------------


class TestSourceControls:
    def test_alive_sessions_are_listed_and_a_closed_one_leaves_the_list(self, qtbot) -> None:
        harness = make_pane(qtbot)
        harness.api.seed(sources=[serial_info("s1", "传感器"), serial_info("s2", "gps")])
        combo = harness.pane.session_combo
        assert [combo.itemText(index) for index in range(1, combo.count())] == ["传感器", "gps"]
        harness.api.seed(
            sources=[serial_info("s1", "传感器"), serial_info("s2", "gps", is_open=False)]
        )
        assert [combo.itemText(index) for index in range(1, combo.count())] == ["传感器"]
        assert combo.isEnabled()

    def test_the_combo_shows_the_current_source(self, qtbot) -> None:
        harness = make_pane(qtbot)
        harness.api.seed(source=serial_info("s1", "传感器"), sources=[serial_info("s1", "传感器")])
        assert harness.pane.session_combo.currentText() == "传感器"

    def test_choosing_a_session_attaches_and_names_the_source(self, qtbot) -> None:
        harness = make_pane(qtbot)
        harness.api.seed(sources=[serial_info("s1", "传感器")])
        choose_session(harness, "s1")
        assert "attach_serial" in harness.api.requests
        assert harness.pane.source_label.text() == "传感器"

    def test_choosing_the_placeholder_or_the_current_session_does_nothing(self, qtbot) -> None:
        harness = make_pane(qtbot)
        harness.api.seed(sources=[serial_info("s1", "传感器")])
        combo = harness.pane.session_combo
        combo.activated.emit(0)  # the placeholder
        assert "attach_serial" not in harness.api.requests
        choose_session(harness, "s1")
        before = harness.api.requests.count("attach_serial")
        choose_session(harness, "s1")  # the one already read
        assert harness.api.requests.count("attach_serial") == before

    def test_a_session_that_vanished_is_reported_not_crashed(self, qtbot) -> None:
        harness = make_pane(qtbot)
        harness.api.seed(sources=[serial_info("s1", "传感器")])
        harness.api.sources.clear()  # it closed before the click landed
        choose_session(harness, "s1")
        assert harness.pane.error_text == messages.source_not_found("s1")
        assert harness.pane.session_combo.currentData() is None  # not the vanished one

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
        harness.serials.append(("sim://matrix", 115200, None))
        click(qtbot, harness.pane.open_serial_button)
        assert harness.pane.error_text == messages.serial_source_unavailable()
        assert harness.api.opened == []

    def test_open_serial_goes_through_the_picker(self, qtbot) -> None:
        harness = make_pane(qtbot)
        harness.serials.append(("sim://matrix", 921600, "阵列"))
        click(qtbot, harness.pane.open_serial_button)
        assert harness.api.opened == [("sim://matrix", 921600, "阵列")]
        assert harness.pane.source_label.text() == "阵列"
        assert harness.pane.state_label.text() == "由热图工具打开"

    def test_cancelling_the_port_dialog_opens_nothing(self, qtbot) -> None:
        harness = make_pane(qtbot)
        click(qtbot, harness.pane.open_serial_button)
        assert harness.api.opened == [] and "open_serial" not in harness.api.requests

    def test_a_port_that_fails_to_open_is_explained_and_keeps_the_frames(self, qtbot) -> None:
        harness = quads_pane(qtbot, 3)
        harness.api.open_error = SourceError("串口 COM9 打开失败：busy")
        harness.serials.append(("COM9", 115200, None))
        click(qtbot, harness.pane.open_serial_button)
        assert harness.pane.error_text == "串口 COM9 打开失败：busy"
        assert harness.pane.shown_index == 2

    def test_an_unexpected_failure_is_still_shown(self, qtbot) -> None:
        harness = make_pane(qtbot)
        harness.api.open_error = RuntimeError("boom")
        harness.serials.append(("COM9", 115200, None))
        click(qtbot, harness.pane.open_serial_button)
        assert harness.pane.error_text == "打开串口失败：boom"

    def test_a_file_is_loaded_and_played_from_its_first_frame(self, qtbot) -> None:
        harness = make_pane(qtbot)
        load_file(harness)
        assert harness.api.requests[-1] == "load_file"
        pane = harness.pane
        assert pane.state_label.text() == "读取中…" and not pane.open_file_button.isEnabled()
        for number in range(3):  # frames arrive while the file is still being read
            harness.api.feed(FRAME64, timestamp_ns=_FIXED_TS_NS + number)
        assert pane.shown_index == 2  # followed like any stream meanwhile
        harness.api.finish_loading()
        assert pane.is_playing and pane.shown_index == 0  # shown from its first frame
        assert not pane.player.state.follow
        pane.play_button.click()  # hold it there for the test
        assert pane.source_label.text() == "/tmp/a.bin"

    def test_a_transport_click_while_the_file_loads_cancels_the_automatic_play(self, qtbot) -> None:
        harness = make_pane(qtbot)
        load_file(harness)
        harness.api.feed(FRAME64)
        harness.pane.play_button.click()  # the user takes over before the file is read...
        harness.pane.play_button.click()  # ...and holds the frame (0: run from the start)
        assert harness.pane.shown_index == 0 and not harness.pane.is_playing
        harness.api.finish_loading()
        assert not harness.pane.is_playing and harness.pane.shown_index == 0

    def test_cancelling_the_file_dialog_loads_nothing(self, qtbot) -> None:
        harness = make_pane(qtbot)
        click(qtbot, harness.pane.open_file_button)
        assert "load_file" not in harness.api.requests

    def test_a_refused_file_is_reported_inline_and_keeps_the_frames(self, qtbot) -> None:
        harness = quads_pane(qtbot, 3)
        harness.api.load_error = SourceError("文件路径不能为空")
        load_file(harness, "/x.bin")
        assert harness.pane.error_text == "文件路径不能为空"
        assert harness.pane.shown_index == 2

    def test_an_async_file_error_reaches_the_error_label_and_plays_nothing(self, qtbot) -> None:
        harness = make_pane(qtbot)
        load_file(harness)
        harness.api.finish_loading(
            "文件过大：/tmp/a.bin 有 100.0 MB，上限 64 MB（请先截取需要分析的片段）"
        )
        pane = harness.pane
        assert "文件过大" in pane.error_text
        assert not pane.is_playing and pane.shown_index is None
        assert pane.open_file_button.isEnabled() and pane.open_file_button.text() == "打开文件…"

    def test_a_file_without_frames_is_not_played(self, qtbot) -> None:
        harness = make_pane(qtbot)
        load_file(harness)
        harness.api.finish_loading()
        assert not harness.pane.is_playing and not harness.pane.play_button.isEnabled()


# ---- the frame-format bar -----------------------------------------------------------------


class TestSpecBar:
    @pytest.mark.parametrize(("name", "spec"), SPECS, ids=[name for name, _spec in SPECS])
    def test_every_spec_round_trips_through_the_bar(
        self, qtbot, name: str, spec: FrameSpec
    ) -> None:
        harness = make_pane(qtbot)
        harness.pane.fill_spec_bar(spec)
        assert harness.pane.spec_from_bar() == spec

    def test_applying_a_spec_sends_it_and_saves_it(self, qtbot) -> None:
        harness = make_pane(qtbot)
        pane = harness.pane
        pane.header_edit.setText("AA 55")
        pane.rows_spin.setValue(24)
        pane.cols_spin.setValue(32)
        pane.offset_spin.setValue(1)
        pane.length_spin.setValue(772)
        click(qtbot, pane.apply_button)
        wanted = FrameSpec(header_hex="AA 55", rows=24, cols=32, cell_offset=1, frame_length=772)
        assert harness.api.pipeline.spec == wanted
        assert "set_spec" in harness.api.requests
        assert harness.settings.get(SETTING_SPEC) == wanted.to_dict()

    def test_an_unusable_spec_is_explained_and_changes_nothing(self, qtbot) -> None:
        harness = quads_pane(qtbot, 2)
        pane = harness.pane
        pane.rows_spin.setValue(MAX_CELLS)  # 16384 x 16384 values: past the limit
        pane.cols_spin.setValue(MAX_CELLS)
        assert "帧格式不可用" in pane.layout_label.text()
        applied = harness.api.requests.count("set_spec")  # the one that read the stream as quads
        click(qtbot, pane.apply_button)
        assert "16384" in pane.error_text
        assert harness.api.requests.count("set_spec") == applied  # refused here, never sent
        assert pane.shown_index == 1 and harness.settings.get(SETTING_SPEC) is None

    def test_a_header_that_is_not_hexadecimal_is_refused_before_it_is_sent(self, qtbot) -> None:
        harness = make_pane(qtbot)
        pane = harness.pane
        pane.header_edit.setText("ZZ 55")
        assert "帧格式不可用" in pane.layout_label.text()
        click(qtbot, pane.apply_button)
        assert "set_spec" not in harness.api.requests
        assert "帧头" in pane.error_text
        pane.header_edit.setText("aa 55")
        assert "帧格式不可用" not in pane.layout_label.text()

    def test_the_layout_hint_says_what_a_frame_takes(self, qtbot) -> None:
        harness = make_pane(qtbot)
        pane = harness.pane
        pane.fill_spec_bar(SPEC_FRAMED)
        assert pane.layout_label.text() == (
            "每帧 8 字节 = 帧头 2 + 跳过 1 + 数值 4（2 行 × 2 列 × 1 字节） + 帧尾 1"
        )
        pane.length_spin.setValue(0)  # "正好装下"
        assert pane.layout_label.text().startswith("每帧 7 字节 = 帧头 2 + 跳过 1 + 数值 4")

    def test_typing_is_not_clobbered_by_routine_snapshots(self, qtbot) -> None:
        harness = make_pane(qtbot)
        pane = harness.pane
        pane.header_edit.setText("AA 55")  # typed, not applied
        harness.api.emit_stats()
        harness.api.seed(error="x")
        assert pane.header_edit.text() == "AA 55"

    def test_the_applied_spec_arrives_through_a_snapshot(self, qtbot) -> None:
        harness = make_pane(qtbot)
        harness.api.set_spec(SPEC_FRAMED)
        pane = harness.pane
        assert pane.spec_from_bar() == SPEC_FRAMED
        assert pane.byte_order_combo.currentData() == "<"
        for code in CELL_FORMATS:
            index = pane.format_combo.findData(code)
            assert index >= 0, code  # every value type is offered

    def test_an_unusable_saved_spec_is_ignored(self, qtbot) -> None:
        # A frame too short for its values: ``from_dict`` keeps that, ``validated`` refuses it.
        settings = SettingsService(
            CountingStore(
                {
                    SETTING_SPEC: {"rows": 64, "cols": 64, "frame_length": 16},
                    "last.endpoint": "COM1",
                }
            )
        )
        harness = make_pane(qtbot, settings=settings)
        assert harness.pane.stored_spec() is None
        assert harness.settings.get("last.endpoint") == "COM1"  # nothing else touched
        settings.set(SETTING_SPEC, SPEC_FRAMED.to_dict())
        assert harness.pane.stored_spec() == SPEC_FRAMED


# ---- display options ------------------------------------------------------------------------


class TestDisplayOptions:
    def test_another_colour_map_is_used_and_saved(self, qtbot) -> None:
        harness = quads_pane(qtbot, 1)
        choose(harness.pane.colormap_combo, "viridis")
        assert harness.pane.grid.colormap == "viridis"
        assert harness.settings.get(SETTING_COLORMAP) == "viridis"

    def test_grid_lines_can_be_switched_off_and_are_saved(self, qtbot) -> None:
        harness = make_pane(qtbot)
        harness.pane.grid_lines_check.setChecked(False)
        assert harness.pane.grid.grid_lines is False
        assert harness.settings.get(SETTING_GRID_LINES) is False

    def test_a_fixed_range_clips_and_is_saved(self, qtbot) -> None:
        harness = quads_pane(qtbot, 1)
        pane = harness.pane
        assert not pane.minimum_spin.isEnabled()  # automatic by default
        pane.auto_range_check.setChecked(False)
        assert pane.minimum_spin.isEnabled() and pane.maximum_spin.isEnabled()
        pane.minimum_spin.setValue(2.0)
        pane.maximum_spin.setValue(3.0)
        assert pane.grid.shown_range == (2.0, 3.0)
        assert harness.settings.get(SETTING_RANGE) == {
            "auto": False,
            "minimum": 2.0,
            "maximum": 3.0,
        }
        pane.auto_range_check.setChecked(True)  # and back to the frame's own limits
        assert pane.grid.shown_range == (1.0, 4.0)

    def test_an_empty_range_is_pointed_out(self, qtbot) -> None:
        harness = quads_pane(qtbot, 1)
        pane = harness.pane
        pane.auto_range_check.setChecked(False)
        pane.minimum_spin.setValue(3.0)
        pane.maximum_spin.setValue(3.0)
        assert "量程为空" in pane.notice_text

    def test_a_range_value_beyond_float_is_ignored(self, qtbot) -> None:
        # 400-digit integers load from JSON fine and overflow float(): the value
        # is taken as absent instead of keeping the pane from being built.
        settings = SettingsService(
            CountingStore({SETTING_RANGE: {"auto": False, "minimum": 10**400, "maximum": 10}})
        )
        harness = make_pane(qtbot, settings=settings)
        pane = harness.pane
        assert pane.auto_range_check.isChecked() is False
        assert pane.minimum_spin.value() == 0.0  # the huge value was ignored
        assert pane.maximum_spin.value() == 10.0

    def test_settings_restore_the_display_and_write_nothing(self, qtbot) -> None:
        store = CountingStore(
            {
                SETTING_COLORMAP: "rainbow",
                SETTING_GRID_LINES: False,
                SETTING_RANGE: {"auto": False, "minimum": -1, "maximum": 9.5},
                SETTING_FPS: 25,
            }
        )
        harness = make_pane(qtbot, settings=SettingsService(store))
        pane = harness.pane
        assert pane.grid.colormap == "rainbow" and pane.grid.grid_lines is False
        assert pane.colormap_combo.currentData() == "rainbow"
        assert pane.auto_range_check.isChecked() is False
        assert (pane.minimum_spin.value(), pane.maximum_spin.value()) == (-1.0, 9.5)
        assert pane.player.fps == 25 and pane.fps_spin.value() == 25
        assert store.saves == 0

    @pytest.mark.parametrize(
        ("key", "value"),
        [
            (SETTING_COLORMAP, "nope"),
            (SETTING_COLORMAP, None),
            (SETTING_COLORMAP, 3),
            (SETTING_GRID_LINES, "yes"),
            (SETTING_FPS, "10"),
            (SETTING_FPS, 0),
            (SETTING_FPS, 121),
            (SETTING_FPS, True),
            (SETTING_RANGE, "auto"),
            (SETTING_RANGE, {"auto": "no", "minimum": "0", "maximum": None}),
        ],
    )
    def test_values_of_the_wrong_shape_are_taken_as_absent(
        self, qtbot, key: str, value: object
    ) -> None:
        harness = make_pane(qtbot, settings=SettingsService(CountingStore({key: value})))
        pane = harness.pane
        assert pane.grid.colormap == "fire" and pane.grid.grid_lines is True
        assert pane.player.fps == 10
        assert pane.auto_range_check.isChecked() is True


# ---- playback -------------------------------------------------------------------------------


class TestPlayback:
    def test_a_live_source_is_followed_until_the_user_holds_a_frame(self, qtbot) -> None:
        harness = quads_pane(qtbot, 3)
        pane = harness.pane
        assert pane.follow_check.isChecked() and pane.shown_index == 2
        pane.follow_check.setChecked(False)  # hold the newest one
        feed(harness.api, 2, start=3)
        assert pane.shown_index == 2 and pane.follow_check.isChecked() is False

    def test_steps_and_the_ends_work_only_with_frames(self, qtbot) -> None:
        harness = quads_pane(qtbot)
        pane = harness.pane
        transport = (
            pane.first_button,
            pane.back_button,
            pane.play_button,
            pane.forward_button,
            pane.last_button,
        )
        assert not any(button.isEnabled() for button in transport)
        feed(harness.api, 5)
        assert all(button.isEnabled() for button in transport)
        pane.back_button.click()
        assert (pane.shown_index, pane.follow_check.isChecked()) == (3, False)
        pane.forward_button.click()
        assert pane.shown_index == 4
        pane.first_button.click()
        assert (pane.shown_index, pane.slider.value()) == (0, 0)
        pane.last_button.click()
        assert pane.shown_index == 4

    def test_the_slider_seeks_and_holds(self, qtbot) -> None:
        harness = quads_pane(qtbot, 5)
        pane = harness.pane
        assert (pane.slider.minimum(), pane.slider.maximum(), pane.slider.value()) == (0, 4, 4)
        pane.slider.setSliderPosition(2)
        pane.slider.sliderMoved.emit(2)
        assert (pane.shown_index, pane.shown_frame.index) == (2, 2)  # type: ignore[union-attr]
        assert pane.follow_check.isChecked() is False

    def test_pressing_the_slider_where_it_jumps_seeks_too(self, qtbot) -> None:
        harness = quads_pane(qtbot, 5)
        pane = harness.pane
        pane.slider.setSliderPosition(1)
        pane.slider.sliderPressed.emit()
        assert pane.shown_index == 1

    def test_the_follow_checkbox_jumps_to_the_newest_frame(self, qtbot) -> None:
        harness = quads_pane(qtbot, 5)
        pane = harness.pane
        pane.first_button.click()
        pane.follow_check.setChecked(True)
        assert (pane.shown_index, pane.slider.value()) == (4, 4)

    def test_the_play_button_runs_and_holds(self, qtbot) -> None:
        harness = quads_pane(qtbot, 4)
        pane = harness.pane
        pane.fps_spin.setValue(120)
        pane.first_button.click()
        assert pane.play_button.text() == "播放"
        pane.play_button.click()
        assert pane.is_playing and pane.play_button.text() == "暂停"
        qtbot.waitUntil(lambda: pane.shown_index >= 2, timeout=3000)
        pane.play_button.click()
        assert not pane.is_playing and pane.play_button.text() == "播放"
        held = pane.shown_index
        qtbot.wait(150)
        assert pane.shown_index == held

    def test_playing_to_the_end_of_a_live_source_follows_it_again(self, qtbot) -> None:
        harness = quads_pane(qtbot, 3)
        harness.api.seed(source=serial_info("s1", "sensor"))  # a session: still producing
        pane = harness.pane
        pane.fps_spin.setValue(120)
        pane.first_button.click()
        click(qtbot, pane.play_button)
        qtbot.waitUntil(lambda: not pane.is_playing, timeout=3000)
        assert pane.shown_index == 2 and pane.follow_check.isChecked()
        feed(harness.api, 1, start=3)
        assert pane.shown_index == 3  # following again

    def test_playing_to_the_end_of_a_stream_without_a_source_stays_there(self, qtbot) -> None:
        harness = quads_pane(qtbot, 3)  # no source: nothing more will come
        pane = harness.pane
        pane.fps_spin.setValue(120)
        pane.first_button.click()
        click(qtbot, pane.play_button)
        qtbot.waitUntil(lambda: not pane.is_playing, timeout=3000)
        assert pane.shown_index == 2 and not pane.follow_check.isChecked()

    def test_a_held_frame_stays_held_while_the_stream_goes_on(self, qtbot) -> None:
        harness = quads_pane(qtbot, 3)
        pane = harness.pane
        pane.back_button.click()
        feed(harness.api, 20, start=3)
        assert pane.shown_index == 1 and pane.frame_label.text().endswith("共 23 帧（保留 23）")

    def test_the_frame_rate_reaches_the_player_and_the_settings(self, qtbot) -> None:
        harness = make_pane(qtbot)
        harness.pane.fps_spin.setValue(60)
        assert harness.pane.player.fps == 60 and harness.settings.get(SETTING_FPS) == 60


# ---- errors ---------------------------------------------------------------------------------


class TestErrors:
    def test_a_successful_frame_read_does_not_hide_a_snapshot_error(self, qtbot) -> None:
        harness = quads_pane(qtbot)
        pane = harness.pane
        harness.api.read_frame_error = RuntimeError("读不出")
        feed(harness.api, 1)
        assert "读取第 0 帧失败" in pane.error_text
        harness.api.read_frame_error = None
        harness.api.seed(error="会话已关闭")  # the snapshot's failure is in charge now
        assert pane.error_text == "会话已关闭"
        feed(harness.api, 1, start=1)  # a good frame: the read failure is over
        assert pane.error_text == "会话已关闭"  # ...but the snapshot still says so
        harness.api.seed(error=None)
        assert pane.error_text == ""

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

    def test_a_source_that_dies_keeps_the_frames_and_explains(self, qtbot) -> None:
        harness = quads_pane(qtbot)
        harness.api.seed(source=serial_info("s1", "sensor"))
        feed(harness.api, 3)
        harness.api.lose_source("数据源不可用：sensor：device lost")
        assert harness.pane.shown_index == 2
        assert harness.pane.error_text == "数据源不可用：sensor：device lost"
        assert harness.pane.state_label.text() == "已断开（已收到的帧保留）"

    def test_a_request_error_is_cleared_by_the_next_successful_request(self, qtbot) -> None:
        harness = make_pane(qtbot)
        harness.api.seed(source=serial_info("s1", "sensor"))
        harness.api.detach_error = RuntimeError("boom")
        click(qtbot, harness.pane.detach_button)
        assert harness.pane.error_text == "断开失败：boom"
        harness.api.detach_error = None
        click(qtbot, harness.pane.detach_button)
        assert harness.pane.error_text == ""

    def test_an_overflow_whose_lining_up_fails_says_so_and_never_claims_one(self, qtbot) -> None:
        def already_there(api: FakeHeatmapApi) -> None:
            use_quads(api)
            feed(api, 30, notify=False)  # frames the display never heard of

        harness = make_pane(qtbot, sync=False, prepare=already_there)
        harness.api.snapshot_error = RuntimeError("读不出")
        harness.pane.show_overflow(4)  # a Qt slot: nothing may escape it
        assert "丢弃了 4 个显示事件" in harness.pane.error_text
        assert "对齐失败" in harness.pane.error_text and "读不出" in harness.pane.error_text
        assert harness.pane.notice_text == ""  # the notice that says "lined up" stays down
        assert harness.pane.shown_index is None  # and nothing pretends the frames are there

    def test_a_frame_that_cannot_be_read_is_reported_and_the_next_one_clears_it(
        self, qtbot
    ) -> None:
        harness = quads_pane(qtbot)
        harness.api.read_frame_error = RuntimeError("读不出")
        feed(harness.api, 1)
        assert "读取第 0 帧失败：读不出" in harness.pane.error_text
        assert harness.pane.grid.frame is None
        harness.api.read_frame_error = None
        feed(harness.api, 1, start=1)
        assert harness.pane.error_text == "" and harness.pane.shown_index == 1

    def test_an_owned_session_that_dies_says_whose_it_was_and_that_it_is_gone(self, qtbot) -> None:
        harness = make_pane(qtbot)
        harness.serials.append(("COM9", 115200, None))
        click(qtbot, harness.pane.open_serial_button)
        harness.api.lose_source("数据源不可用：COM9：device lost")
        assert harness.pane.state_label.text() == "由热图工具打开，已断开（已收到的帧保留）"


# ---- layout: a strip that stays short ------------------------------------------------------


SPEC_FIELDS = (
    "header_edit",
    "rows_spin",
    "cols_spin",
    "format_combo",
    "byte_order_combo",
    "offset_spin",
    "length_spin",
    "layout_label",
    "apply_button",
)
DISPLAY_FIELDS = (
    "colormap_combo",
    "auto_range_check",
    "minimum_spin",
    "maximum_spin",
    "grid_lines_check",
)
PAGES = (
    (0, "display_scroll", DISPLAY_FIELDS),
    (1, "spec_scroll", SPEC_FIELDS),
    (2, "status_scroll", ()),
)


def settle(pane: HeatmapPane, times: int = 6) -> None:
    """Run the layout requests that showing a page or resizing posted (no sleep)."""
    for _ in range(times):
        QApplication.processEvents()


def inside_viewport(area: QScrollArea, widget: QWidget) -> bool:
    """Whether ``widget`` lies wholly inside ``area``'s viewport as laid out right now."""
    viewport = area.viewport()
    corner = widget.mapTo(viewport, QPoint(0, 0))
    return (
        corner.y() >= 0
        and corner.y() + widget.height() <= viewport.height()
        and corner.x() >= 0
        and corner.x() + widget.width() <= viewport.width()
    )


def show_page(pane: HeatmapPane, index: int) -> None:
    pane.side_tabs.setCurrentIndex(index)
    settle(pane)


class TestLayout:
    """The pane docks as a strip whose height is the user's.

    In a real window the pane's minimum was 362 px, 120 of them for the frame
    format page alone - and with the pane as a strip of its own the demo needed
    1074 px of window height, more than any laptop screen has.
    """

    def test_the_pane_stays_a_strip_whatever_page_is_shown(self, qtbot) -> None:
        harness = make_pane(qtbot)
        pane = harness.pane
        heights = []
        for index, _area, _fields in PAGES:
            show_page(pane, index)
            heights.append(pane.minimumSizeHint().height())
        assert len(set(heights)) == 1  # no page is allowed to grow the pane
        assert heights[0] <= 260  # 234 measured; the margin is for other fonts

    def test_a_tall_status_text_does_not_grow_the_pane_either(self, qtbot) -> None:
        harness = quads_pane(qtbot, 3)
        pane = harness.pane
        show_page(pane, 2)
        assert "最新一帧到达" in pane.status_page.text()
        assert pane.minimumSizeHint().height() <= 260

    def test_the_size_hint_shows_every_page_whole_without_scrolling(self, qtbot) -> None:
        harness = quads_pane(qtbot, 2)
        pane = harness.pane
        pane.resize(pane.sizeHint())  # what the dock gives a strip with room
        for index, area_name, fields in PAGES:
            show_page(pane, index)
            area = getattr(pane, area_name)
            # Each page fills the width it is given (a page keeping its own
            # would be cut off at the panel's right-hand edge).
            assert area.widget().width() == area.viewport().width(), pane.side_tabs.tabText(index)
            assert area.verticalScrollBar().maximum() == 0, pane.side_tabs.tabText(index)
            for name in fields:
                assert inside_viewport(area, getattr(pane, name)), name

    def test_no_page_is_cut_off_at_the_right_hand_edge(self, qtbot) -> None:
        harness = make_pane(qtbot)
        pane = harness.pane
        for size in (pane.minimumSizeHint(), pane.size()):
            pane.resize(size)
            for index, area_name, _fields in PAGES:
                show_page(pane, index)
                area = getattr(pane, area_name)
                assert area.widget().width() <= area.viewport().width(), pane.side_tabs.tabText(
                    index
                )

    def test_a_long_error_does_not_grow_the_pane(self, qtbot) -> None:
        harness = make_pane(qtbot)
        baseline = harness.pane.minimumSizeHint().height()
        harness.api.seed(error="很长的错误说明，" * 40)  # hundreds of characters
        assert harness.pane.error_text
        # One line (and a tooltip), not the whole paragraph stacked in the strip.
        assert harness.pane.error_label.wordWrap() is False
        assert harness.pane.minimumSizeHint().height() <= baseline + 40

    def test_in_the_smallest_strip_the_pages_scroll_away_from_what_matters(self, qtbot) -> None:
        harness = quads_pane(qtbot, 1)
        pane = harness.pane
        pane.resize(pane.minimumSizeHint())
        show_page(pane, 1)
        assert pane.spec_scroll.verticalScrollBar().maximum() > 0  # the page scrolls...
        for name in ("header_edit", "rows_spin", "cols_spin", "apply_button"):
            assert inside_viewport(pane.spec_scroll, getattr(pane, name)), name
        show_page(pane, 0)
        assert pane.display_scroll.verticalScrollBar().maximum() > 0
        for name in ("colormap_combo", "auto_range_check"):
            assert inside_viewport(pane.display_scroll, getattr(pane, name)), name

    def test_what_scrolled_out_of_view_is_reached_by_scrolling(self, qtbot) -> None:
        harness = quads_pane(qtbot, 1)
        pane = harness.pane
        pane.resize(pane.minimumSizeHint())
        show_page(pane, 1)
        assert not inside_viewport(pane.spec_scroll, pane.length_spin)
        pane.spec_scroll.verticalScrollBar().setValue(
            pane.spec_scroll.verticalScrollBar().maximum()
        )
        settle(pane)
        # The bottom of the page is what scrolling to the end brings into view:
        # the last field and the layout hint, whole (one field above them is
        # cut by the page's own bottom margin - the page cannot scroll further).
        for name in ("length_spin", "layout_label"):
            assert inside_viewport(pane.spec_scroll, getattr(pane, name)), name


# ---- settings ---------------------------------------------------------------------------
# The pane is filled from the settings and writes them from the user's actions
# only. Every write runs inside a Qt slot, where an exception would end the
# application: a store that cannot be written is reported there instead.


class TestSettings:
    def test_building_the_pane_writes_nothing_to_the_settings(self, qtbot) -> None:
        store = CountingStore()
        settings = SettingsService(store)
        make_pane(qtbot, settings=settings)
        assert store.saves == 0
        assert not settings.has(SETTING_FPS) and not settings.has(SETTING_COLORMAP)

    def test_the_user_changing_a_value_is_what_saves(self, qtbot) -> None:
        store = CountingStore()
        settings = SettingsService(store)
        harness = make_pane(qtbot, settings=settings)
        harness.pane.fps_spin.setValue(50)
        assert store.saves == 1 and store.data[SETTING_FPS] == 50

    def test_a_store_that_cannot_be_written_is_reported_and_the_setting_holds_for_this_run(
        self, qtbot
    ) -> None:
        settings = SettingsService(CountingStore(refuse=True))
        harness = make_pane(qtbot, settings=settings)  # builds: no write, no raise
        pane = harness.pane
        pane.fps_spin.setValue(50)  # a Qt slot: nothing may escape it
        assert pane.error_text.startswith("设置保存失败")
        assert "本次运行仍然有效" in pane.error_text
        assert settings.get(SETTING_FPS) == 50  # holds for this run
        assert pane.player.fps == 50
        harness.api.seed(sources=[serial_info("s1", "sensor")])
        choose_session(harness, "s1")  # the next thing the user asked for works
        assert pane.error_text == "" and pane.source_label.text() == "sensor"

    def test_every_remembered_value_goes_through_the_report(self, qtbot) -> None:
        """Each control that remembers something reports a store that refuses."""
        settings = SettingsService(CountingStore(refuse=True))
        harness = make_pane(qtbot, settings=settings)
        pane = harness.pane
        for what, act in (
            ("colour map", lambda: choose(pane.colormap_combo, "viridis")),
            ("range option", lambda: pane.auto_range_check.setChecked(False)),
            ("range value", lambda: pane.maximum_spin.setValue(9.0)),
            ("grid lines", lambda: pane.grid_lines_check.setChecked(False)),
            ("frame rate", lambda: pane.fps_spin.setValue(50)),
            ("frame spec", lambda: click(qtbot, pane.apply_button)),
        ):
            pane._hide_error()
            act()  # inside a Qt slot in the application
            assert pane.error_text.startswith("设置保存失败"), what

    def test_the_refusal_reaches_the_log_as_a_chinese_sentence(self, qtbot, caplog) -> None:
        settings = SettingsService(CountingStore(refuse=True))
        harness = make_pane(qtbot, settings=settings)
        with caplog.at_level(logging.ERROR):
            harness.pane.fps_spin.setValue(50)
        assert "保存失败" in caplog.text and "本次运行仍然有效" in caplog.text


# ---- small pure pieces ------------------------------------------------------------------------


def test_format_time_ns_is_local_time_to_the_millisecond() -> None:
    assert format_time_ns(1_700_000_000_123_456_789).count(":") == 2
    assert format_time_ns(1_700_000_000_123_456_789).endswith("23")


def test_the_file_chooser_offers_binary_files_and_everything_else() -> None:
    assert "*.bin" in FILE_FILTER and "所有文件" in FILE_FILTER


def test_file_info_names_the_path() -> None:
    assert file_info("/tmp/a.bin") == file_info("/tmp/a.bin")
    assert file_info("/tmp/a.bin").display_name == "/tmp/a.bin"
