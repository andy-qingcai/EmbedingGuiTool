"""RttToolModule: activation, bridge dispatch, pane lifecycle, teardown, ownership."""

from __future__ import annotations

import pytest
from PyQt6.QtCore import QCoreApplication, QEvent

from egt.platform.application.settings import SettingsService
from egt.platform.presentation.api import PaneArea, PanePlacement
from egt.tools.rtt.presentation.module import PANE_ID, PANE_TITLE, RttToolModule
from egt.tools.rtt.presentation.view import (
    SETTING_HOST,
    SETTING_PORT,
    SETTING_SCAN_SIZE,
    SETTING_SCAN_START,
    RttPane,
)
from tests.gui.rtt.conftest import keep
from tests.gui.rtt.fake_api import FakeRttApi
from tests.gui.rtt.fake_host import FakeToolHost
from tests.support.settings_store import CountingStore

pytestmark = pytest.mark.gui


def activate(api: FakeRttApi, host: FakeToolHost) -> RttToolModule:
    module = RttToolModule(api)
    module.activate(host)
    keep(module)
    return module


def flush_deletes() -> None:
    QCoreApplication.sendPostedEvents(None, QEvent.Type.DeferredDelete)


class TestActivation:
    def test_descriptor(self) -> None:
        module = RttToolModule(FakeRttApi())
        descriptor = module.descriptor
        assert descriptor.id == "rtt"
        assert descriptor.name == "RTT 终端"
        assert "GDB" in descriptor.description

    def test_activate_docks_one_pane_as_a_tab_of_the_top_strip(self) -> None:
        host = FakeToolHost()
        module = activate(FakeRttApi(), host)
        assert host.has_pane(PANE_ID)
        spec = host.added[0]
        assert spec.pane_id == PANE_ID
        assert spec.title == PANE_TITLE
        assert spec.area is PaneArea.TOP
        assert spec.placement is PanePlacement.TAB
        assert isinstance(spec.widget, RttPane)
        assert module.pane is spec.widget

    def test_activate_subscribes_the_bridge_and_starts_it(self) -> None:
        api = FakeRttApi()
        module = activate(api, FakeToolHost())
        assert api.listener_count() == 1
        assert module.bridge is not None
        assert api._listeners == [module.bridge]  # noqa: SLF001 - and nothing else
        assert module.bridge._timer.isActive()  # noqa: SLF001

    def test_activation_shows_what_the_service_already_has(self) -> None:
        api = FakeRttApi(up=(("Terminal", 64),), down=(("Input", 16),))
        api.connect()
        api.scan(0x20000000, 0x400)
        module = activate(api, FakeToolHost())
        assert module.pane is not None
        assert module.pane.channel_table.rowCount() == 2
        assert module.pane.status_label.text() == "已连接"

    def test_a_failed_initial_read_is_reported_and_the_pane_still_works(self) -> None:
        api = FakeRttApi()
        api.snapshot_error = RuntimeError("service is on fire")
        host = FakeToolHost()
        module = activate(api, host)
        assert host.errors == [("RTT 终端：读取当前状态失败（详见日志）", "")]
        assert module.pane is not None
        api.snapshot_error = None
        api.connect()
        assert api.connected

    def test_a_failed_activation_takes_down_what_it_started(self, monkeypatch) -> None:
        import egt.tools.rtt.presentation.module as module_module

        class BrokenPane:
            def __init__(self, *args, **kwargs) -> None:  # noqa: ANN002, ANN003
                raise RuntimeError("pane cannot be built")

        monkeypatch.setattr(module_module, "RttPane", BrokenPane)
        api = FakeRttApi()
        module = RttToolModule(api)
        with pytest.raises(RuntimeError):
            module.activate(FakeToolHost())
        assert api.listener_count() == 0
        assert module.bridge is None and module.pane is None


class TestDispatch:
    def test_data_reaches_the_terminal_through_the_bridge(self, qtbot) -> None:
        api = FakeRttApi()
        module = activate(api, FakeToolHost())
        api.emit_data(0, b"hello from the target\n")
        pane = module.pane
        assert pane is not None
        qtbot.waitUntil(
            lambda: "hello from the target" in pane.terminal.toPlainText(), timeout=3000
        )

    def test_a_log_line_reaches_the_pane(self, qtbot) -> None:
        api = FakeRttApi()
        module = activate(api, FakeToolHost())
        api.emit_log("写失败：没有空间", level="error")
        pane = module.pane
        assert pane is not None
        qtbot.waitUntil(lambda: pane.error_label.text() == "写失败：没有空间", timeout=3000)

    def test_an_overflow_notice_reaches_the_pane(self, qtbot) -> None:
        api = FakeRttApi()
        module = activate(api, FakeToolHost())
        assert module.bridge is not None
        module.bridge.overflow_notice.emit(3)
        pane = module.pane
        assert pane is not None
        qtbot.waitUntil(lambda: "3" in pane.notice_label.text(), timeout=3000)

    def test_events_after_the_pane_closed_are_dropped(self) -> None:
        api = FakeRttApi()
        host = FakeToolHost()
        module = activate(api, host)
        host.fire_pane_closed(PANE_ID)
        assert module.pane is None
        api.emit_data(0, b"nobody is listening")
        module._forward("apply_data", object())  # noqa: SLF001 - must not raise


class TestDeactivation:
    def test_deactivate_unsubscribes_stops_and_disconnects(self) -> None:
        api = FakeRttApi()
        module = activate(api, FakeToolHost())
        module.deactivate()
        assert api.listener_count() == 0
        assert module.bridge is None and module.pane is None
        assert "disconnect" in api.requests
        assert api.shutdown_calls == 0  # an injected service belongs to its owner
        flush_deletes()

    def test_reactivation_with_the_same_injected_api_works(self) -> None:
        api = FakeRttApi(up=(("Terminal", 16),))
        host = FakeToolHost()
        module = activate(api, host)
        module.deactivate()
        host.panes.clear()
        module.activate(host)
        keep(module)
        assert module.pane is not None
        assert api.listener_count() == 1

    def test_a_closed_pane_does_not_break_deactivation(self) -> None:
        api = FakeRttApi()
        host = FakeToolHost()
        module = activate(api, host)
        host.fire_pane_closed(PANE_ID)
        module.deactivate()
        assert api.listener_count() == 0

    def test_deactivate_is_idempotent(self) -> None:
        api = FakeRttApi()
        module = activate(api, FakeToolHost())
        module.deactivate()
        module.deactivate()

    def test_a_disconnect_error_is_reported_and_deactivation_finishes(self) -> None:
        api = FakeRttApi()
        api.disconnect_error = RuntimeError("worker did not answer")
        host = FakeToolHost()
        module = activate(api, host)
        module.deactivate()
        assert host.errors
        assert "断开" in host.errors[0][0]


class TestOwnedService:
    def test_a_no_argument_module_builds_a_service_and_stops_its_thread(self) -> None:
        module = RttToolModule()
        assert module.api is None
        module.activate(FakeToolHost())
        keep(module)
        service = module.api
        assert service is not None
        assert service.snapshot().connected is False  # activating opens no socket
        thread = service._thread  # noqa: SLF001 - the thread is what must not outlive the pane
        module.deactivate()
        assert module.api is None
        assert not thread.is_alive()

    def test_activation_again_builds_a_fresh_service(self) -> None:
        host = FakeToolHost()
        module = RttToolModule()
        module.activate(host)
        first = module.api
        module.deactivate()
        host.panes.clear()
        module.activate(host)
        keep(module)
        assert module.api is not None and module.api is not first

    def test_the_pane_gets_the_host_settings(self) -> None:
        store = CountingStore(
            {
                SETTING_HOST: "10.0.0.5",
                SETTING_PORT: 5000,
                SETTING_SCAN_START: 0x10000000,
                SETTING_SCAN_SIZE: 0x10000,
            }
        )
        host = FakeToolHost(_settings=SettingsService(store))
        module = activate(FakeRttApi(), host)
        pane = module.pane
        assert pane is not None
        assert pane.host_edit.text() == "10.0.0.5"
        assert pane.port_spin.value() == 5000
        assert pane.scan_start_edit.text() == "0x10000000"
        assert pane.scan_size_edit.text() == "0x10000"
        assert store.saves == 0  # activating reads, it never writes
