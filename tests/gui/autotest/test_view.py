"""AutotestPane: plan editing, source selection, run controls and result rendering."""

from __future__ import annotations

import json
from pathlib import Path

import pytest
from PyQt6.QtWidgets import QDialog
from tests.gui.autotest.fake_api import FakeAutotestApi, transcript_line
from tests.support.settings_store import CountingStore

from egt.platform.application.settings import SettingsService
from egt.tools.autotest.application.dtos import RunSnapshot, RunState
from egt.tools.autotest.domain.report import StepResult, Verdict
from egt.tools.autotest.presentation.view import (
    SETTING_PLAN,
    AutotestPane,
)

pytestmark = pytest.mark.gui


def _plan_text(name: str = "demo") -> str:
    return json.dumps(
        {
            "name": name,
            "steps": [{"name": "握手", "send": "AT", "expect": "OK", "timeout_ms": 100}],
        },
        ensure_ascii=False,
    )


def make_pane(qtbot, *, store: CountingStore | None = None, api: FakeAutotestApi | None = None):
    api = api or FakeAutotestApi()
    store = store or CountingStore()
    pane = AutotestPane(api, settings=SettingsService(store=store))
    qtbot.addWidget(pane)
    pane.resize(1000, 720)
    return pane, api, store


class TestConstruction:
    def test_construction_reads_settings_without_writing_them(self, qtbot) -> None:
        store = CountingStore({SETTING_PLAN: _plan_text("存过的")})
        pane, _api, _store = make_pane(qtbot, store=store)
        assert "存过的" in pane.plan_edit.toPlainText()
        assert store.saves == 0

    def test_sessions_are_listed_without_attaching(self, qtbot) -> None:
        pane, api, _store = make_pane(qtbot)
        assert pane.session_combo.count() == 1
        assert api.attached == []


class TestSource:
    def test_selecting_a_session_attaches_it(self, qtbot) -> None:
        pane, api, _store = make_pane(qtbot)
        pane.session_combo.setCurrentIndex(-1)
        pane.session_combo.setCurrentIndex(0)
        assert api.attached == ["s1"]
        assert "已连接" in pane.source_status.text()

    def test_attach_failure_is_shown_not_raised(self, qtbot) -> None:
        api = FakeAutotestApi()
        api.attach_error = RuntimeError("gone")  # type: ignore[attr-defined]
        pane, _api, _store = make_pane(qtbot, api=api)
        pane.session_combo.setCurrentIndex(-1)
        pane.session_combo.setCurrentIndex(0)
        assert "连接串口会话失败" in pane.error_label.text()

    def test_detach_calls_the_facade(self, qtbot) -> None:
        pane, api, _store = make_pane(qtbot)
        pane.session_combo.setCurrentIndex(-1)
        pane.session_combo.setCurrentIndex(0)
        pane.detach_button.click()
        assert api.detach_calls == [False]


class TestPlan:
    def test_validate_reports_the_step_count(self, qtbot) -> None:
        pane, _api, _store = make_pane(qtbot)
        pane.plan_edit.setPlainText(_plan_text())
        pane.validate_button.click()
        assert "1 个步骤" in pane.plan_status.text()
        assert pane.error_label.text() == ""

    def test_an_invalid_plan_is_reported(self, qtbot) -> None:
        pane, _api, _store = make_pane(qtbot)
        pane.plan_edit.setPlainText("{not json")
        pane.validate_button.click()
        assert "计划无效" in pane.error_label.text()

    def test_load_and_save_use_the_injected_pickers(self, qtbot, tmp_path: Path) -> None:
        source = tmp_path / "in.json"
        source.write_text(_plan_text("加载的"), encoding="utf-8")
        target = tmp_path / "out.json"
        pane = AutotestPane(
            FakeAutotestApi(),
            settings=SettingsService(),
            file_picker=lambda: str(source),
            save_picker=lambda: str(target),
        )
        qtbot.addWidget(pane)
        pane.load_button.click()
        assert "加载的" in pane.plan_edit.toPlainText()
        pane.save_button.click()
        assert json.loads(target.read_text(encoding="utf-8"))["name"] == "加载的"


class TestRun:
    def _attached(self, qtbot):
        pane, api, store = make_pane(qtbot)
        pane.session_combo.setCurrentIndex(-1)
        pane.session_combo.setCurrentIndex(0)
        pane.plan_edit.setPlainText(_plan_text())
        return pane, api, store

    def test_start_passes_plan_and_controls_and_persists_them(self, qtbot) -> None:
        pane, api, store = self._attached(qtbot)
        pane.repeat_spin.setValue(3)
        pane.stop_on_fail_check.setChecked(False)
        pane.start_button.click()
        assert len(api.started) == 1
        plan, repeat, stop_on_fail = api.started[0]
        assert plan.name == "demo" and repeat == 3 and stop_on_fail is False
        assert store.saves >= 1

    def test_a_settings_failure_does_not_escape_the_slot(self, qtbot) -> None:
        pane, api, _store = self._attached(qtbot)
        pane._settings = SettingsService(store=CountingStore(refuse=True))  # noqa: SLF001
        pane.start_button.click()
        assert len(api.started) == 1
        assert "无法保存产测设置" in pane.error_label.text()

    def test_start_refusal_is_reported(self, qtbot) -> None:
        pane, api, _store = make_pane(qtbot)  # no source attached
        pane.plan_edit.setPlainText(_plan_text())
        pane.start_button.click()
        assert api.started == []
        assert "无法开始产测" in pane.error_label.text()

    def test_stop_calls_the_facade(self, qtbot) -> None:
        pane, api, _store = self._attached(qtbot)
        pane.start_button.click()
        pane.apply_snapshot(api.snapshot())
        pane.stop_button.click()
        assert api.stop_calls == 1


class TestRendering:
    def test_a_running_snapshot_disables_editing_and_shows_progress(self, qtbot) -> None:
        pane, _api, _store = make_pane(qtbot)
        pane.apply_snapshot(
            RunSnapshot(
                state=RunState.RUNNING,
                iteration=1,
                total_iterations=2,
                step_index=0,
                total_steps=3,
                current_step="握手",
                passed=1,
                failed=2,
                skipped=3,
            )
        )
        assert pane.start_button.isEnabled() is False
        assert pane.stop_button.isEnabled() is True
        assert pane.plan_edit.isReadOnly() is True
        assert "轮次 1/2" in pane.run_status.text() and "握手" in pane.run_status.text()
        assert "通过 1 · 失败 2 · 跳过 3" in pane.summary_label.text()

    def test_a_result_becomes_a_colored_row(self, qtbot) -> None:
        pane, _api, _store = make_pane(qtbot)
        pane.apply_result(
            StepResult(1, 0, "握手", Verdict.FAIL, 2, 12, b"AT", b"NO", "超时")
        )
        assert pane.result_table.rowCount() == 1
        assert pane.result_table.item(0, 2).text() == "FAIL"
        assert "41 54" in pane.result_table.item(0, 4).text()

    def test_transcript_lines_are_appended(self, qtbot) -> None:
        pane, _api, _store = make_pane(qtbot)
        pane.apply_transcript(transcript_line("hello"))
        assert "SYS hello" in pane.transcript_view.toPlainText()

    def test_a_new_run_clears_the_previous_view(self, qtbot) -> None:
        pane, _api, _store = make_pane(qtbot)
        pane.apply_result(StepResult(1, 0, "s", Verdict.PASS, 1, 1, b"", b""))
        pane.apply_snapshot(RunSnapshot(state=RunState.RUNNING, started_ns=42, total_steps=1))
        assert pane.result_table.rowCount() == 0

    def test_the_report_path_enables_the_open_button(self, qtbot) -> None:
        pane, _api, _store = make_pane(qtbot)
        pane.apply_snapshot(RunSnapshot(state=RunState.FINISHED, report_dir="/tmp/report"))
        assert pane.open_report_button.isEnabled() is True
        assert "/tmp/report" in pane.report_label.text()


class TestOpenDialog:
    def test_an_accepted_dialog_opens_and_attaches(self, qtbot, monkeypatch) -> None:
        import egt.tools.autotest.presentation.view as view_module

        class FakeDialog:
            def __init__(self, *args, **kwargs) -> None:  # noqa: ANN002, ANN003
                pass

            def exec(self) -> int:
                return QDialog.DialogCode.Accepted

            endpoint = "sim://echo"
            baudrate = 115200
            label = "板子"

        monkeypatch.setattr(view_module, "OpenSerialDialog", FakeDialog)
        pane, api, _store = make_pane(qtbot)
        pane.open_button.click()
        assert any(choice.session_id == "owned" for choice in api.list_sessions())
        assert "已打开" in pane.source_status.text()


class TestVisualEditor:
    def test_an_accepted_dialog_replaces_the_plan_text(self, qtbot, monkeypatch) -> None:
        import egt.tools.autotest.presentation.view as view_module

        class FakeDialog:
            def __init__(self, *args, **kwargs) -> None:  # noqa: ANN002, ANN003
                pass

            def exec(self) -> int:
                return QDialog.DialogCode.Accepted

            plan_text = _plan_text("可视化")

        monkeypatch.setattr(view_module, "FlowEditorDialog", FakeDialog)
        pane, _api, _store = make_pane(qtbot)
        pane.visual_button.click()
        assert "可视化" in pane.plan_edit.toPlainText()
        assert "可视化编辑器" in pane.plan_status.text()

    def test_a_broken_plan_is_reported_not_opened(self, qtbot, monkeypatch) -> None:
        import egt.tools.autotest.presentation.view as view_module

        def explode(*args, **kwargs):  # noqa: ANN002, ANN003
            raise ValueError("not a plan")

        monkeypatch.setattr(view_module, "FlowEditorDialog", explode)
        pane, _api, _store = make_pane(qtbot)
        pane.visual_button.click()
        assert "可视化编辑失败" in pane.error_label.text()
