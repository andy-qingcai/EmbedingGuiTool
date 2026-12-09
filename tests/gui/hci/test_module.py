"""HciToolModule tests: activation, bridge dispatch, teardown, reopening."""

from __future__ import annotations

import pytest
from PyQt6 import sip
from PyQt6.QtCore import QCoreApplication, QEvent

from egt.platform.presentation.api import PaneArea, PanePlacement
from egt.tools.hci.application.dtos import HciState
from egt.tools.hci.presentation.module import PANE_ID, PANE_TITLE, HciToolModule
from egt.tools.hci.presentation.view import HciPane
from tests.gui.hci.conftest import keep
from tests.gui.hci.fake_api import FakeHciApi, make_row, make_snapshot
from tests.gui.hci.fake_host import FakeToolHost
from tests.gui.hci.test_view import ROWS

pytestmark = pytest.mark.gui


def activate(api: FakeHciApi, host: FakeToolHost) -> HciToolModule:
    """An active module; it is deactivated when the test ends, whatever the test does."""
    module = HciToolModule(api)
    module.activate(host)
    keep(module)
    return module


class TestActivation:
    def test_descriptor(self) -> None:
        module = HciToolModule(FakeHciApi())
        descriptor = module.descriptor
        assert descriptor.id == "hci"
        assert descriptor.name == "HCI 日志"
        assert "btsnoop" in descriptor.description

    def test_activate_docks_one_pane_as_a_tab_of_the_top_strip(self) -> None:
        host = FakeToolHost()
        module = activate(FakeHciApi(), host)
        assert host.has_pane(PANE_ID)
        spec = host.added[0]
        assert spec.pane_id == PANE_ID
        assert spec.title == PANE_TITLE
        assert spec.area is PaneArea.TOP
        assert spec.placement is PanePlacement.TAB
        assert isinstance(spec.widget, HciPane)
        assert module.pane is spec.widget

    def test_activate_subscribes_the_bridge_and_starts_it(self) -> None:
        api = FakeHciApi()
        module = activate(api, FakeToolHost())
        assert api.listener_count() == 1
        assert module.bridge is not None
        assert module.bridge._timer.isActive()  # noqa: SLF001
        assert api._listeners == [module.bridge]  # noqa: SLF001 - and nothing else

    def test_activation_shows_a_log_that_was_already_loaded(self) -> None:
        api = FakeHciApi()
        api.seed_rows(ROWS, path="/x.log", notify=False)
        module = activate(api, FakeToolHost())
        assert module.pane is not None
        assert module.pane.shown_rows == ROWS
        assert module.pane.table.rowCount() == 3

    def test_a_failed_activation_takes_down_what_it_started(self, monkeypatch) -> None:
        import egt.tools.hci.presentation.module as module_module

        class BrokenPane:
            def __init__(self, *args, **kwargs) -> None:  # noqa: ANN002, ANN003
                raise RuntimeError("pane cannot be built")

        monkeypatch.setattr(module_module, "HciPane", BrokenPane)
        api = FakeHciApi()
        module = HciToolModule(api)
        with pytest.raises(RuntimeError):
            module.activate(FakeToolHost())
        assert api.listener_count() == 0
        assert api.shutdown_calls == 1
        assert module.bridge is None and module.pane is None

    def test_an_initial_read_failure_is_reported_not_raised(self) -> None:
        api = FakeHciApi()
        api.snapshot_error = RuntimeError("worker gone")
        host = FakeToolHost()
        module = activate(api, host)
        assert module.pane is not None
        assert host.errors and "读取当前状态失败" in host.errors[0][0]


class TestBridgeDispatch:
    def test_a_new_snapshot_reaches_the_pane(self, qtbot) -> None:
        api = FakeHciApi()
        module = activate(api, FakeToolHost())
        api.seed_rows(ROWS, path="/x.log")
        assert module.pane is not None
        qtbot.waitUntil(lambda: module.pane.table.rowCount() == 3, timeout=3000)
        assert module.pane.source_label.text() == "x.log"

    def test_progress_reaches_the_pane(self, qtbot) -> None:
        api = FakeHciApi()
        module = activate(api, FakeToolHost())
        api.emit_progress(
            make_snapshot(
                state=HciState.LOADING,
                path="/x.log",
                loading=True,
                progress_records=5,
                progress_bytes=50,
            )
        )
        assert module.pane is not None
        qtbot.waitUntil(
            lambda: "已解析 5 条" in module.pane.message_text(), timeout=3000
        )

    def test_an_overflow_is_reported(self, qtbot) -> None:
        api = FakeHciApi()
        module = activate(api, FakeToolHost())
        assert module.bridge is not None
        module.bridge.overflow_notice.emit(4)
        assert module.pane is not None
        qtbot.waitUntil(
            lambda: "丢弃 4 条刷新" in module.pane.message_text(), timeout=3000
        )


class TestTeardown:
    def test_deactivate_stops_the_service_and_releases_the_pane(self) -> None:
        api = FakeHciApi()
        module = activate(api, FakeToolHost())
        pane = module.pane
        assert pane is not None
        module.deactivate()
        assert api.shutdown_calls == 1
        assert api.listener_count() == 0
        assert module.bridge is None
        assert module.pane is None
        QCoreApplication.sendPostedEvents(None, QEvent.Type.DeferredDelete)
        assert sip.isdeleted(pane)

    def test_deactivate_is_idempotent(self) -> None:
        api = FakeHciApi()
        module = activate(api, FakeToolHost())
        module.deactivate()
        module.deactivate()
        assert api.shutdown_calls == 1

    def test_deactivate_stops_a_service_that_was_never_activated(self) -> None:
        api = FakeHciApi()
        module = HciToolModule(api)
        module.deactivate()
        assert api.shutdown_calls == 1

    def test_closing_the_pane_drops_the_local_reference(self) -> None:
        host = FakeToolHost()
        module = activate(FakeHciApi(), host)
        host.fire_pane_closed(PANE_ID)
        assert module.pane is None


class TestReopening:
    def test_an_owned_service_is_built_again_after_deactivation(self, monkeypatch) -> None:
        import egt.tools.hci.presentation.module as module_module

        first, second = FakeHciApi(), FakeHciApi()
        services = [first, second]
        monkeypatch.setattr(module_module, "create_service", lambda: services.pop(0))
        module = HciToolModule()  # no argument: the production factory
        keep(module)
        module.activate(FakeToolHost())
        assert module.pane is not None
        module.deactivate()
        assert first.shutdown_calls == 1
        module.activate(FakeToolHost())
        assert module.pane is not None
        assert services == []
        module.deactivate()
        assert second.shutdown_calls == 1

    def test_rows_arrive_after_activation(self, qtbot, monkeypatch) -> None:
        import egt.tools.hci.presentation.module as module_module

        api = FakeHciApi()
        monkeypatch.setattr(module_module, "create_service", lambda: api)
        module = HciToolModule()
        keep(module)
        module.activate(FakeToolHost())
        api.seed_rows((make_row(0),), path="/x.log")
        assert module.pane is not None
        qtbot.waitUntil(lambda: module.pane.table.rowCount() == 1, timeout=3000)
        module.deactivate()
        assert module.pane is None
