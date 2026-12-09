"""HciPane tests: open, stats, table, filter bar, detail, errors, truncation."""

from __future__ import annotations

import weakref
from dataclasses import dataclass

import pytest
from PyQt6.QtCore import Qt

from egt.platform.application.settings import SettingsService
from egt.tools.hci.application.dtos import HciFilter, HciState
from egt.tools.hci.application.ports import HciFileError
from egt.tools.hci.domain.btsnoop import BtsnoopHeader
from egt.tools.hci.presentation.view import (
    SETTING_LAST_DIR,
    HciPane,
    describe_detail,
    format_datetime_us,
    format_time_us,
)
from tests.gui.hci.fake_api import (
    UNIX_US,
    FakeHciApi,
    make_detail,
    make_row,
    make_snapshot,
)
from tests.support.settings_store import CountingStore

pytestmark = pytest.mark.gui

LEFT = Qt.MouseButton.LeftButton


class Wire:
    """What the module's bridge does, without the queue: events straight into the pane."""

    def __init__(self, pane: HciPane) -> None:
        self._pane = weakref.ref(pane)

    def _live(self) -> HciPane | None:
        return self._pane()

    def on_snapshot(self, snapshot) -> None:  # noqa: ANN001 - HciSnapshot
        pane = self._live()
        if pane is not None:
            pane.apply_snapshot(snapshot)

    def on_progress(self, snapshot) -> None:  # noqa: ANN001 - HciSnapshot
        pane = self._live()
        if pane is not None:
            pane.apply_progress(snapshot)


class Picker:
    """A file chooser driven by the test: the next path, or an exception."""

    def __init__(self) -> None:
        self.paths: list[str | None] = []
        self.error: Exception | None = None

    def __call__(self, _parent) -> str | None:  # noqa: ANN001 - QWidget
        if self.error is not None:
            raise self.error
        return self.paths.pop(0) if self.paths else None


@dataclass
class Harness:
    api: FakeHciApi
    pane: HciPane
    picker: Picker
    settings: SettingsService
    wire: Wire


def make_pane(
    qtbot,
    *,
    settings: SettingsService | None = None,
    max_rows: int = 5000,
    api: FakeHciApi | None = None,
) -> Harness:
    api = api if api is not None else FakeHciApi()
    settings = settings if settings is not None else SettingsService()
    picker = Picker()
    pane = HciPane(api, settings=settings, max_rows=max_rows, file_picker=picker)
    qtbot.addWidget(pane)
    wire = Wire(pane)
    api.subscribe(wire)
    pane.apply_snapshot(api.snapshot())
    return Harness(api=api, pane=pane, picker=picker, settings=settings, wire=wire)


ROWS = (
    make_row(0, kind="command", direction="sent", summary="Reset（opcode 0x0c03）"),
    make_row(1, kind="event", direction="received", summary="Command Complete（事件 0x0e）"),
    make_row(2, kind="acl", direction="received", summary="handle 0x0040 · L2CAP CID 0x0004"),
)


class TestConstruction:
    def test_the_empty_state_explains_what_to_open(self, qtbot) -> None:
        harness = make_pane(qtbot)
        assert "btsnoop" in harness.pane.message_text()
        assert harness.pane.table.rowCount() == 0
        assert harness.pane.snapshot is not None

    def test_construction_writes_no_settings(self, qtbot) -> None:
        store = CountingStore()
        harness = make_pane(qtbot, settings=SettingsService(store))
        assert store.saves == 0
        assert "load" not in harness.api.requests

    def test_the_filter_bar_starts_unrestricted(self, qtbot) -> None:
        harness = make_pane(qtbot)
        assert harness.pane.filter_from_bar().is_empty


class TestOpening:
    def test_opening_a_log_loads_it_and_remembers_the_directory(self, qtbot) -> None:
        harness = make_pane(qtbot)
        harness.picker.paths.append("/tmp/logs/btsnoop_hci.log")
        qtbot.mouseClick(harness.pane.open_button, LEFT)
        assert harness.api.loads == ["/tmp/logs/btsnoop_hci.log"]
        assert harness.settings.get(SETTING_LAST_DIR) == "/tmp/logs"

    def test_a_cancelled_chooser_loads_nothing(self, qtbot) -> None:
        harness = make_pane(qtbot)
        harness.picker.paths.append("")
        qtbot.mouseClick(harness.pane.open_button, LEFT)
        assert harness.api.loads == []

    def test_a_load_error_is_shown_verbatim(self, qtbot) -> None:
        harness = make_pane(qtbot)
        harness.api.load_error = HciFileError("日志文件太大：/x（9 字节，上限 4 字节）")
        harness.picker.paths.append("/x")
        qtbot.mouseClick(harness.pane.open_button, LEFT)
        assert "日志文件太大" in harness.pane.message_text()

    def test_a_failing_file_chooser_does_not_escape_the_slot(self, qtbot) -> None:
        harness = make_pane(qtbot)
        harness.picker.error = RuntimeError("no dialog available")
        qtbot.mouseClick(harness.pane.open_button, LEFT)
        assert "打开日志失败" in harness.pane.message_text()

    def test_a_refusing_settings_store_is_reported_but_the_load_goes_on(self, qtbot) -> None:
        settings = SettingsService(CountingStore(refuse=True))
        harness = make_pane(qtbot, settings=settings)
        harness.picker.paths.append("/tmp/logs/btsnoop_hci.log")
        qtbot.mouseClick(harness.pane.open_button, LEFT)
        assert harness.api.loads == ["/tmp/logs/btsnoop_hci.log"]
        assert "保存最近目录失败" in harness.pane.message_text()


class TestSnapshot:
    def test_source_stats_and_header_are_shown(self, qtbot) -> None:
        harness = make_pane(qtbot)
        header = BtsnoopHeader(version=1, datalink=1002)
        harness.api.seed_rows(
            ROWS,
            path="/tmp/logs/btsnoop_hci.log",
            header=header,
            commands=1,
            events=1,
            acl=1,
            drops=2,
            file_size=1234,
            first_timestamp_us=UNIX_US,
            last_timestamp_us=UNIX_US + 5000,
        )
        pane = harness.pane
        assert pane.source_label.text() == "btsnoop_hci.log"
        assert pane.source_label.toolTip() == "/tmp/logs/btsnoop_hci.log"
        assert "HCI UART H4" in pane.format_label.text()
        stats = pane.stats_label.text()
        assert "记录 3" in stats
        assert "命令 1" in stats
        assert "事件 1" in stats
        assert "ACL 1" in stats
        assert "丢包 2" in stats
        assert "时间" in pane.time_label.text()

    def test_an_unknown_datalink_is_named_as_such(self, qtbot) -> None:
        harness = make_pane(qtbot)
        harness.api.seed_rows(
            ROWS,
            path="/tmp/x.log",
            header=BtsnoopHeader(version=1, datalink=1001),
        )
        assert "未知链路类型" in harness.pane.format_label.text()

    def test_the_iso_header_time_is_shown(self, qtbot) -> None:
        harness = make_pane(qtbot)
        header = BtsnoopHeader(version=1, datalink=1002, iso_timestamp_us=0x00DCDDB30F2F8000)
        harness.api.seed_rows(ROWS, path="/tmp/x.log", header=header)
        assert "文件头时间" in harness.pane.format_label.text()

    def test_the_table_has_one_row_per_record_with_labels_and_time(self, qtbot) -> None:
        harness = make_pane(qtbot)
        harness.api.seed_rows(ROWS, path="/tmp/x.log")
        table = harness.pane.table
        assert table.rowCount() == 3
        assert [table.item(line, 0).text() for line in range(3)] == ["0", "1", "2"]
        assert table.item(0, 2).text() == "发送"
        assert table.item(1, 2).text() == "接收"
        assert table.item(0, 3).text() == "命令"
        assert table.item(2, 3).text() == "ACL"
        assert table.item(0, 4).text() == "4"
        assert table.item(1, 5).text() == ROWS[1].summary
        assert format_time_us(UNIX_US) in table.item(0, 1).text()

    def test_an_error_snapshot_is_shown_in_red(self, qtbot) -> None:
        harness = make_pane(qtbot)
        harness.api.seed_snapshot(
            make_snapshot(state=HciState.ERROR, error="不是 btsnoop 文件", path="/x")
        )
        assert harness.pane.message_text() == "不是 btsnoop 文件"

    def test_a_loading_snapshot_shows_progress(self, qtbot) -> None:
        harness = make_pane(qtbot)
        harness.api.emit_progress(
            make_snapshot(
                state=HciState.LOADING,
                path="/x.log",
                loading=True,
                progress_records=7,
                progress_bytes=99,
            )
        )
        text = harness.pane.message_text()
        assert "正在读取" in text
        assert "已解析 7 条" in text

    def test_a_truncated_log_says_where_it_stopped(self, qtbot) -> None:
        harness = make_pane(qtbot)
        harness.api.seed_rows(
            (ROWS[0],),
            path="/x.log",
            truncated=True,
            error="第 1 条记录不完整（文件偏移 40）",
        )
        assert "被截断" in harness.pane.message_text()
        assert "第 1 条记录不完整" in harness.pane.message_text()

    def test_more_matches_than_rows_is_announced(self, qtbot) -> None:
        harness = make_pane(qtbot)
        harness.api.seed_rows((ROWS[0], ROWS[1]), matches=10, rows_truncated=True)
        text = harness.pane.message_text()
        assert "共 10 条记录" in text
        assert "只显示前 2 行（已截断）" in text

    def test_the_pane_caps_the_table_itself(self, qtbot) -> None:
        harness = make_pane(qtbot, max_rows=2)
        harness.api.seed_rows(ROWS, matches=3)
        assert harness.pane.table.rowCount() == 2
        assert "只显示前 2 行" in harness.pane.message_text()

    def test_a_ready_log_without_records_says_so(self, qtbot) -> None:
        harness = make_pane(qtbot)
        harness.api.seed_rows((), path="/x.log")
        assert "没有记录" in harness.pane.message_text()

    def test_a_filter_without_matches_says_so(self, qtbot) -> None:
        harness = make_pane(qtbot)
        harness.api.seed_rows(
            ROWS, path="/x.log", filter=HciFilter(kinds=frozenset({"sco"})), matches=0
        )
        assert "没有匹配的记录" in harness.pane.message_text()

    def test_an_overflow_notice_is_shown(self, qtbot) -> None:
        harness = make_pane(qtbot)
        harness.pane.show_overflow(3)
        assert "丢弃 3 条刷新" in harness.pane.message_text()


class TestDetail:
    def test_selecting_a_row_shows_fields_and_hex(self, qtbot) -> None:
        harness = make_pane(qtbot)
        harness.api.seed_rows(
            ROWS, details={0: make_detail(ROWS[0], hex_text="01 03 0c 00")}
        )
        harness.pane.table.selectRow(0)
        text = harness.pane.detail_text()
        assert "序号: 0" in text
        assert "方向: 发送（主机 → 控制器）" in text
        assert "opcode: 0x0c03" in text
        assert "01 03 0c 00" in text
        assert format_datetime_us(UNIX_US) in text

    def test_hex_is_wrapped_sixteen_bytes_per_visual_line(self, qtbot) -> None:
        harness = make_pane(qtbot)
        row = make_row(0)
        hex_text = " ".join(f"{byte:02x}" for byte in range(20))
        harness.api.seed_rows(ROWS, details={0: make_detail(row, hex_text=hex_text)})
        harness.pane.table.selectRow(0)
        assert "00 01 02 03 04 05 06 07 08 09 0a 0b 0c 0d 0e 0f" in harness.pane.detail_text()

    def test_a_record_that_is_gone_says_so(self, qtbot) -> None:
        harness = make_pane(qtbot)
        harness.api.seed_rows(ROWS)
        harness.pane.table.selectRow(0)
        assert "已不在当前日志里" in harness.pane.detail_text()

    def test_a_detail_error_is_contained(self, qtbot) -> None:
        harness = make_pane(qtbot)
        harness.api.seed_rows(ROWS)
        harness.api.record_error = RuntimeError("decoder exploded")
        harness.pane.table.selectRow(0)
        assert "显示选中记录失败" in harness.pane.message_text()

    def test_a_detail_describes_every_field(self) -> None:
        detail = make_detail(make_row(4))
        text = describe_detail(detail)
        assert "序号: 4" in text
        assert "命令: Reset" in text
        assert "原始 hex:" in text


class TestFilters:
    def test_unchecking_a_kind_sends_the_remaining_kinds(self, qtbot) -> None:
        harness = make_pane(qtbot)
        harness.api.seed_rows(ROWS, path="/x.log")
        for kind in ("event", "acl", "sco", "iso", "unknown"):
            harness.pane._kind_boxes[kind].setChecked(False)  # noqa: SLF001
        assert harness.api.filters[-1].kinds == frozenset({"command"})
        assert harness.pane.table.rowCount() == 1
        assert harness.pane.table.item(0, 3).text() == "命令"

    def test_all_kinds_checked_means_no_kind_restriction(self, qtbot) -> None:
        harness = make_pane(qtbot)
        harness.api.seed_rows(ROWS)
        harness.pane._kind_boxes["event"].setChecked(False)  # noqa: SLF001
        harness.pane._kind_boxes["event"].setChecked(True)  # noqa: SLF001
        assert harness.api.filters[-1].kinds == frozenset()

    def test_a_direction_is_sent_to_the_api(self, qtbot) -> None:
        harness = make_pane(qtbot)
        harness.api.seed_rows(ROWS)
        harness.pane.direction_combo.setCurrentIndex(1)  # sent
        assert harness.api.filters[-1].directions == frozenset({"sent"})
        assert harness.pane.table.rowCount() == 1

    def test_the_search_text_is_debounced_then_applied(self, qtbot) -> None:
        harness = make_pane(qtbot)
        harness.api.seed_rows(ROWS)
        harness.pane.search_edit.setText("Command Complete")
        qtbot.waitUntil(
            lambda: bool(harness.api.filters)
            and harness.api.filters[-1].text == "Command Complete",
            timeout=3000,
        )
        assert harness.pane.table.rowCount() == 1
        assert harness.pane.table.item(0, 3).text() == "事件"

    def test_clearing_the_filter_restores_everything(self, qtbot) -> None:
        harness = make_pane(qtbot)
        harness.api.seed_rows(ROWS)
        harness.pane._kind_boxes["command"].setChecked(False)  # noqa: SLF001
        harness.pane.search_edit.setText("Reset")
        qtbot.waitUntil(lambda: bool(harness.api.filters), timeout=3000)
        qtbot.mouseClick(harness.pane.clear_filter_button, LEFT)
        assert harness.api.filters[-1].is_empty
        assert all(box.isChecked() for box in harness.pane._kind_boxes.values())  # noqa: SLF001
        assert harness.pane.search_edit.text() == ""
        assert harness.pane.table.rowCount() == 3

    def test_a_filter_error_is_shown(self, qtbot) -> None:
        harness = make_pane(qtbot)
        harness.api.filter_error = ValueError("筛选文字太长")
        harness.pane._kind_boxes["event"].setChecked(False)  # noqa: SLF001
        assert "筛选失败" in harness.pane.message_text()

    def test_a_filter_that_cannot_be_sent_is_contained(self, qtbot) -> None:
        harness = make_pane(qtbot)
        harness.api.shutdown()  # the pane's set_filter will now raise RuntimeError
        harness.pane.direction_combo.setCurrentIndex(1)
        assert "筛选失败" in harness.pane.message_text()


class TestTablesAndTimes:
    def test_a_progress_update_keeps_the_rows_on_screen(self, qtbot) -> None:
        harness = make_pane(qtbot)
        harness.api.seed_rows(ROWS)
        harness.api.emit_progress(
            make_snapshot(ROWS, state=HciState.LOADING, loading=True, progress_records=3)
        )
        assert harness.pane.table.rowCount() == 3
