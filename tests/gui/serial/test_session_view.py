"""SessionView tests: rendering, snapshot-driven state, sending, error paths."""

from __future__ import annotations

import time
from pathlib import Path

import pytest
from PyQt6.QtWidgets import QFileDialog

from egt.shared.errors import EgtError
from egt.tools.serial.application.dtos import SessionErrorInfo, SessionErrorKind
from egt.tools.serial.domain.errors import SessionNotOpenError
from egt.tools.serial.domain.session import SessionState, SessionStatsSnapshot
from egt.tools.serial.domain.stream import Direction, FramingMode, RecordKind
from egt.tools.serial.presentation.session_view import SessionView
from tests.gui.serial.fake_api import FakeSerialApi, make_config, make_record, make_snapshot

pytestmark = pytest.mark.gui

FIXED_TS_NS = 1_700_000_000_123_000_000


@pytest.fixture
def api() -> FakeSerialApi:
    fake = FakeSerialApi(echo_send=False)
    fake.add_ready_session("s1")  # the view tests assume the service knows session s1
    return fake


@pytest.fixture
def view(qtbot, api: FakeSerialApi) -> SessionView:
    widget = SessionView(make_snapshot("s1", state=SessionState.OPEN), api)
    qtbot.addWidget(widget)
    return widget


def error_info(message: str = "打不开端口") -> SessionErrorInfo:
    return SessionErrorInfo(kind=SessionErrorKind.OPEN_FAILED, message=message, at_ns=FIXED_TS_NS)


class TestRendering:
    def test_the_control_strip_stays_narrow_for_two_sessions(
        self, view: SessionView
    ) -> None:
        # Three SPLIT panes used to push the demo window's minimum width past
        # 3900 px. One session must stay well under half a 1280-px window.
        assert view.minimumSizeHint().width() <= 520


    def test_text_mode_renders_prefix_and_content(self, view: SessionView) -> None:
        view.apply_records([make_record("s1", data=b"hello", timestamp_ns=FIXED_TS_NS)])
        text = view.receive_view.to_text()
        assert "RX hello" in text
        assert text.startswith("[")

    def test_hex_mode_renders_offset_rows(self, view: SessionView) -> None:
        view.apply_records([make_record("s1", data=b"hello")])
        view.display_combo.setCurrentIndex(1)  # HEX
        text = view.receive_view.to_text()
        assert "00000000" in text
        assert "68 65 6C 6C 6F" in text

    def test_mixed_mode_renders_ascii_column(self, view: SessionView) -> None:
        view.apply_records([make_record("s1", data=b"hi\x01")])
        view.display_combo.setCurrentIndex(2)  # MIXED
        text = view.receive_view.to_text()
        assert "|hi.|" in text

    def test_notice_records_render_as_system_lines(self, view: SessionView) -> None:
        view.apply_records(
            [
                make_record(
                    "s1", direction=Direction.SYS, kind=RecordKind.NOTICE, data=b"", text="提示信息"
                )
            ]
        )
        assert "SYS 提示信息" in view.receive_view.to_text()

    def test_timestamp_toggle_rerenders_buffer(self, view: SessionView) -> None:
        view.apply_records([make_record("s1", data=b"hello")])
        assert view.receive_view.to_text().startswith("[")
        view.timestamp_checkbox.setChecked(False)
        text = view.receive_view.to_text()
        assert not text.startswith("[")
        assert "RX hello" in text  # content is not lost by the re-render


class TestSnapshotState:
    def test_badge_and_labels_follow_the_state(self, view: SessionView) -> None:
        assert "已打开" in view.status_badge.text()

        view.apply_snapshot(make_snapshot("s1", state=SessionState.OPENING, revision=2))
        assert "打开中" in view.status_badge.text()

        error_snapshot = make_snapshot(
            "s1", state=SessionState.ERROR, error=error_info("设备被占用"), revision=3
        )
        view.apply_snapshot(error_snapshot)
        assert "错误" in view.status_badge.text()
        assert "设备被占用" in view.status_badge.text()

    def test_error_state_disables_sending(self, view: SessionView) -> None:
        view.apply_snapshot(
            make_snapshot("s1", state=SessionState.ERROR, error=error_info(), revision=2)
        )
        assert not view.send_panel.send_button.isEnabled()

    def test_stats_refresh_updates_counters(self, view: SessionView) -> None:
        stats = SessionStatsSnapshot(rx_bytes=1024, tx_bytes=5, rx_rate_bps=2048, tx_rate_bps=0)
        view.apply_stats(make_snapshot("s1", stats=stats))
        assert "1024" in view.rx_label.text()
        assert "2.0 KB/s" in view.rx_label.text()
        assert "TX 5" in view.tx_label.text()

    def test_pane_id_and_session_id(self, view: SessionView) -> None:
        assert view.session_id == "s1"
        assert view.pane_id == "serial.session.s1"

    def test_capture_toggle_calls_the_facade_and_shows_the_path(
        self, view: SessionView, api
    ) -> None:
        view.capture_checkbox.setChecked(True)
        assert api.capture_changes == [("s1", True)]
        assert "s1.log" in view.capture_label.text()

        view.capture_checkbox.setChecked(False)
        assert api.capture_changes[-1] == ("s1", False)
        assert "未落盘" in view.capture_label.text()

    def test_capture_failure_shows_the_error_and_reverts(self, view: SessionView, api) -> None:
        api.fail_set_capture = EgtError("无法创建记录文件")
        view.capture_checkbox.setChecked(True)
        assert not view.capture_checkbox.isChecked()  # reverted
        assert view.error_visible()
        assert "切换落盘失败" in view.error_text()
        assert "无法创建记录文件" in view.error_text()

    def test_framing_change_goes_through_the_facade(self, view: SessionView, api) -> None:
        view.framing_combo.setCurrentIndex(1)  # 按行
        assert api.framing_changes == [("s1", FramingMode.LINE)]

    def test_framing_failure_shows_the_error_and_reverts(self, view: SessionView, api) -> None:
        api.fail_set_framing = EgtError("会话已关闭")
        view.framing_combo.setCurrentIndex(1)
        assert "设置分帧失败" in view.error_text()
        assert view.framing_combo.currentData() is FramingMode.CHUNK  # reverted


class TestSending:
    @pytest.mark.parametrize(
        ("ending_index", "expected"),
        [(0, b"AT"), (1, b"AT\n"), (2, b"AT\r\n"), (3, b"AT\r")],
    )
    def test_text_send_with_each_line_ending(
        self, view: SessionView, api: FakeSerialApi, ending_index: int, expected: bytes
    ) -> None:
        view.send_panel.ending_combo.setCurrentIndex(ending_index)
        view.send_panel.text_edit.setPlainText("AT")
        view.send_panel.send_button.click()
        assert api.sent == [("s1", expected)]

    def test_hex_send_appends_no_line_ending(self, view: SessionView, api: FakeSerialApi) -> None:
        view.send_panel.format_combo.setCurrentIndex(1)  # HEX
        view.send_panel.ending_combo.setCurrentIndex(2)  # CRLF selected but ignored
        view.send_panel.hex_edit.setText("01 a0")
        view.send_panel.send_button.click()
        assert api.sent == [("s1", b"\x01\xa0")]

    def test_send_uses_the_session_encoding_gbk(
        self, view: SessionView, api: FakeSerialApi
    ) -> None:
        gbk_snapshot = make_snapshot("s1", config=make_config(encoding="gbk"), revision=2)
        view.apply_snapshot(gbk_snapshot)
        view.send_panel.text_edit.setPlainText("温度")
        view.send_panel.ending_combo.setCurrentIndex(1)  # LF
        view.send_panel.send_button.click()
        assert api.sent == [("s1", "温度".encode("gbk") + b"\n")]

    def test_send_failure_is_shown_and_clears_on_success(self, view: SessionView, api) -> None:
        api.send_error = SessionNotOpenError("会话未打开")
        view.send_panel.text_edit.setPlainText("x")
        view.send_panel.send_button.click()
        assert "发送失败" in view.error_text()
        assert "会话未打开" in view.error_text()

        view.send_panel.send_button.click()  # error consumed, this one succeeds
        assert not view.error_visible()

    def test_close_button_requests_closing(self, qtbot, view: SessionView) -> None:
        with qtbot.waitSignal(view.close_requested, timeout=2000) as blocker:
            view.close_button.click()
        assert blocker.args == ["s1"]


class TestPauseAndClear:
    def test_pause_freezes_rendering_but_keeps_data(self, view: SessionView) -> None:
        view.pause_checkbox.setChecked(True)
        view.apply_records([make_record("s1", data=b"while-paused")])
        assert "while-paused" not in view.receive_view.toPlainText()  # not on screen
        assert "while-paused" in view.receive_view.to_text()  # but export includes it

        view.apply_records([make_record("s1", data=b"more")])  # buffer keeps growing
        view.pause_checkbox.setChecked(False)  # resume -> full re-render
        text = view.receive_view.toPlainText()
        assert "while-paused" in text
        assert "more" in text

    def test_clear_empties_display_only(self, view: SessionView) -> None:
        view.apply_records([make_record("s1", data=b"gone")])
        view.clear_button.click()
        assert view.receive_view.to_text() == ""
        view.apply_records([make_record("s1", data=b"fresh")])
        assert "fresh" in view.receive_view.to_text()

    def test_drop_counter_is_visible_after_trim(self, view: SessionView) -> None:
        view.receive_view.buffer._max_records = 2  # shrink the buffer for the test
        view.apply_records(
            [make_record("s1", data=b"a", seq=n) for n in range(1, 6)]  # 5 records, 3 trimmed
        )
        assert "丢弃 3 条" in view.drop_label.text()


class TestExport:
    def test_export_writes_the_visible_text(
        self, monkeypatch, view: SessionView, tmp_path: Path
    ) -> None:
        view.apply_records([make_record("s1", data=b"exported")])
        target = tmp_path / "out.txt"
        monkeypatch.setattr(
            QFileDialog,
            "getSaveFileName",
            staticmethod(lambda *args, **kwargs: (str(target), "文本文件 (*.txt)")),
        )
        view.export_button.click()
        assert "exported" in target.read_text(encoding="utf-8")
        assert "已导出" in view.error_text()

    def test_export_while_paused_includes_records_buffered_during_the_pause(
        self, monkeypatch, view: SessionView, tmp_path: Path
    ) -> None:
        view.apply_records([make_record("s1", data=b"before")])
        view.pause_checkbox.setChecked(True)
        view.apply_records([make_record("s1", data=b"during-the-pause")])
        target = tmp_path / "paused.txt"
        monkeypatch.setattr(
            QFileDialog,
            "getSaveFileName",
            staticmethod(lambda *args, **kwargs: (str(target), "")),
        )
        view.export_button.click()
        text = target.read_text(encoding="utf-8")
        assert "before" in text and "during-the-pause" in text
        assert "2 行" in view.error_text()

    def test_export_failure_is_reported(
        self, monkeypatch, view: SessionView, tmp_path: Path
    ) -> None:
        view.apply_records([make_record("s1", data=b"exported")])
        blocked = tmp_path / "no-such-dir" / "out.txt"
        monkeypatch.setattr(
            QFileDialog,
            "getSaveFileName",
            staticmethod(lambda *args, **kwargs: (str(blocked), "")),
        )
        view.export_button.click()
        assert "导出失败" in view.error_text()


class TestAutoScroll:
    def test_scrolling_away_unchecks_the_box_and_rechecking_returns_to_the_bottom(
        self, qtbot, view: SessionView
    ) -> None:
        view.resize(600, 400)
        view.show()
        view.apply_records(
            [make_record("s1", data=f"line-{index}".encode()) for index in range(200)]
        )
        bar = view.receive_view.verticalScrollBar()
        qtbot.waitUntil(lambda: bar.maximum() > 0, timeout=3000)
        bar.setValue(0)
        assert not view.autoscroll_checkbox.isChecked()
        view.autoscroll_checkbox.setChecked(True)
        assert view.autoscroll_checkbox.isChecked()
        assert bar.value() == bar.maximum()


class TestPerformance:
    def test_5000_records_render_in_one_batch_under_a_second(
        self, qtbot, view: SessionView
    ) -> None:
        records = [
            make_record("s1", data=f"记录 {n:04d} abcdefgh".encode(), seq=n) for n in range(1, 5001)
        ]
        start = time.perf_counter()
        view.apply_records(records)
        elapsed_ms = (time.perf_counter() - start) * 1000
        assert elapsed_ms < 1000, f"batch render took {elapsed_ms:.1f} ms"
        assert "记录 5000" in view.receive_view.to_text()
        print(f"\n[perf] 5000 records rendered in {elapsed_ms:.1f} ms")
