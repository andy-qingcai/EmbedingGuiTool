"""AutotestToolModule: activation, dispatch, teardown and the force detach."""

from __future__ import annotations

import pytest
from tests.gui.autotest.conftest import keep
from tests.gui.autotest.fake_api import FakeAutotestApi, transcript_line
from tests.gui.autotest.fake_host import FakeToolHost

from egt.platform.presentation.api import PaneArea
from egt.tools.autotest.application.dtos import RunState
from egt.tools.autotest.domain.report import StepResult, Verdict
from egt.tools.autotest.presentation.module import PANE_ID, PANE_TITLE, AutotestToolModule
from egt.tools.autotest.presentation.view import AutotestPane

pytestmark = pytest.mark.gui


def activate(api: FakeAutotestApi, host: FakeToolHost) -> AutotestToolModule:
    module = AutotestToolModule(api)
    module.activate(host)
    keep(module)
    return module


class TestActivation:
    def test_activate_docks_the_pane_in_the_editor(self) -> None:
        host = FakeToolHost()
        module = activate(FakeAutotestApi(), host)
        assert host.has_pane(PANE_ID)
        spec = host.added[0]
        assert spec.title == PANE_TITLE
        assert spec.area is PaneArea.TOP
        assert isinstance(spec.widget, AutotestPane)
        assert module.pane is spec.widget

    def test_the_initial_snapshot_and_results_are_shown(self) -> None:
        api = FakeAutotestApi()
        api.attach("s1")
        api.publish(state=RunState.FINISHED, passed=1)
        api.emit_result(StepResult(1, 0, "s", Verdict.PASS, 1, 1, b"", b""))
        host = FakeToolHost()
        module = activate(api, host)
        assert module.pane is not None
        assert module.pane.result_table.rowCount() == 1
        assert "通过 1" in module.pane.summary_label.text()

    def test_a_failed_initial_read_is_reported_and_the_pane_stays(self) -> None:
        api = FakeAutotestApi()
        api.snapshot = lambda: (_ for _ in ()).throw(RuntimeError("boom"))  # type: ignore[method-assign]
        host = FakeToolHost()
        module = activate(api, host)
        assert host.errors == [("产测自动化：读取当前状态失败", "boom")]
        assert module.pane is not None


class TestDispatch:
    def test_snapshots_results_and_transcripts_reach_the_pane(self, qtbot) -> None:
        api = FakeAutotestApi()
        module = activate(api, FakeToolHost())
        api.publish(state=RunState.RUNNING, total_steps=1, current_step="握手")
        api.emit_result(StepResult(1, 0, "握手", Verdict.PASS, 1, 5, b"AT", b"OK"))
        api.emit_transcript(transcript_line("hello"))
        qtbot.waitUntil(
            lambda: module.pane is not None
            and module.pane.result_table.rowCount() == 1
            and "hello" in module.pane.transcript_view.toPlainText()
            and "握手" in module.pane.run_status.text(),
            timeout=3000,
        )

    def test_an_overflow_notice_reaches_the_pane(self) -> None:
        module = activate(FakeAutotestApi(), FakeToolHost())
        module._on_overflow(3)  # noqa: SLF001
        assert "丢失 3 条显示事件" in module.pane.error_label.text()  # type: ignore[union-attr]


class TestTeardown:
    def test_deactivate_detaches_forcibly_and_removes_the_listener(self) -> None:
        api = FakeAutotestApi()
        host = FakeToolHost()
        module = activate(api, host)
        module.deactivate()
        assert api.detach_calls == [True]
        assert api._listeners == []  # noqa: SLF001
        assert module.pane is None and module.bridge is None
        module.deactivate()  # idempotent

    def test_a_detach_failure_is_reported_but_deactivation_finishes(self) -> None:
        api = FakeAutotestApi()

        def fail(*, force: bool = False) -> None:
            raise RuntimeError("serial stuck")

        api.detach = fail  # type: ignore[method-assign]
        host = FakeToolHost()
        module = activate(api, host)
        module.deactivate()
        assert host.errors == [("断开产测串口会话失败：serial stuck", "")]

    def test_a_pane_closed_callback_only_drops_the_reference(self) -> None:
        host = FakeToolHost()
        module = activate(FakeAutotestApi(), host)
        host.fire_pane_closed(PANE_ID)
        assert module.pane is None
        module.deactivate()
