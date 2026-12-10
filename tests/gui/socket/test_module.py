"""SocketToolModule tests: activation, dispatch, teardown, no-argument use."""

from __future__ import annotations

import pytest

from egt.platform.presentation.api import PaneArea, PanePlacement
from egt.tools.socket.application.dtos import Direction, Endpoint, NetMode, NetState
from egt.tools.socket.presentation.module import PANE_ID, PANE_TITLE, SocketToolModule
from egt.tools.socket.presentation.view import SocketPane
from tests.gui.socket.conftest import keep
from tests.gui.socket.fake_api import FakeNetApi
from tests.gui.socket.fake_host import FakeToolHost

pytestmark = pytest.mark.gui


def activate(api: FakeNetApi, host: FakeToolHost) -> SocketToolModule:
    module = SocketToolModule(api)
    module.activate(host)
    keep(module)
    return module


class TestActivation:
    def test_descriptor(self) -> None:
        module = SocketToolModule(FakeNetApi())
        descriptor = module.descriptor
        assert descriptor.id == "socket"
        assert descriptor.name == "网络调试"
        assert "TCP" in descriptor.description

    def test_activate_docks_one_split_pane(self) -> None:
        host = FakeToolHost()
        module = activate(FakeNetApi(), host)
        assert host.has_pane(PANE_ID)
        spec = host.added[0]
        assert spec.pane_id == PANE_ID
        assert spec.title == PANE_TITLE
        assert spec.area is PaneArea.RIGHT
        assert spec.placement is PanePlacement.SPLIT
        assert isinstance(spec.widget, SocketPane)
        assert module.pane is spec.widget
        assert module.connection_count == 1

    def test_activate_subscribes_the_bridge_and_starts_it(self) -> None:
        api = FakeNetApi()
        module = activate(api, FakeToolHost())
        assert api.listener_count() == 1
        assert module.bridge is not None
        assert module.bridge._timer.isActive()  # noqa: SLF001
        assert api._listeners == [module.bridge]  # noqa: SLF001

    def test_the_initial_snapshot_is_shown(self) -> None:
        api = FakeNetApi()
        api.seed(
            state=NetState.CONNECTED,
            mode=NetMode.TCP_CLIENT,
            endpoint=Endpoint("127.0.0.1", 9000),
            rx_bytes=7,
        )
        module = activate(api, FakeToolHost())
        assert module.pane is not None
        assert module.pane.badge.text() == "已连接"
        assert "RX 7 B" in module.pane.status_label.text()

    def test_a_failed_initial_read_is_reported_and_the_pane_stays(self) -> None:
        api = FakeNetApi()
        api.snapshot_error = RuntimeError("boom")
        host = FakeToolHost()
        module = activate(api, host)
        assert host.errors == [("网络调试：读取当前状态失败", "boom")]
        assert module.pane is not None

    def test_a_failed_activation_takes_down_what_it_started(self, monkeypatch) -> None:
        import egt.tools.socket.presentation.module as module_module

        class BrokenPane:
            def __init__(self, *args, **kwargs) -> None:  # noqa: ANN002, ANN003
                raise RuntimeError("pane cannot be built")

        monkeypatch.setattr(module_module, "SocketPane", BrokenPane)
        api = FakeNetApi()
        module = SocketToolModule(api)
        with pytest.raises(RuntimeError, match="pane cannot be built"):
            module.activate(FakeToolHost())
        assert api.listener_count() == 0
        assert module.bridge is None and module.pane is None
        assert "disconnect" in api.requests


class TestDispatch:
    def test_a_message_reaches_the_pane_through_the_bridge(self, qtbot) -> None:
        api = FakeNetApi()
        module = activate(api, FakeToolHost())
        api.emit(Direction.RX, b"through the bridge")
        qtbot.waitUntil(
            lambda: "through the bridge" in module.pane.receive_view.toPlainText(),
            timeout=5000,
        )

    def test_an_overflow_notice_reaches_the_pane(self, qtbot) -> None:
        api = FakeNetApi()
        module = activate(api, FakeToolHost())
        module._on_overflow(PANE_ID, 3)
        assert "丢失 3 条显示事件" in module.pane.receive_view.toPlainText()


class TestTeardown:
    def test_deactivate_disconnects_and_removes_the_listener(self) -> None:
        api = FakeNetApi()
        host = FakeToolHost()
        module = activate(api, host)
        module.pane.action_button.click()  # type: ignore[union-attr]
        module.deactivate()
        assert api.listener_count() == 0
        assert module.bridge is None and module.pane is None
        assert "disconnect" in api.requests
        assert api.shutdown_calls == 0  # an injected service belongs to its owner
        module.deactivate()  # idempotent

    def test_a_disconnect_failure_is_reported_but_deactivation_finishes(self) -> None:
        api = FakeNetApi()
        api.disconnect_error = RuntimeError("cannot close")
        host = FakeToolHost()
        module = activate(api, host)
        module.deactivate()
        assert host.errors == [("断开网络连接失败：cannot close", "")]

    def test_a_pane_closed_callback_closes_only_that_connection(self) -> None:
        first, second = FakeNetApi(), FakeNetApi()
        pool = [first, second]
        host = FakeToolHost()
        module = SocketToolModule(api_factory=lambda: pool.pop(0))
        module.activate(host)
        keep(module)
        module.pane.new_button.click()  # type: ignore[union-attr]
        assert module.connection_count == 2

        host.fire_pane_closed(PANE_ID)
        assert module.connection_count == 1
        assert module.pane is host.added[1].widget  # the second connection survives
        assert "disconnect" in first.requests
        assert "disconnect" not in second.requests
        assert second.listener_count() == 1
        module.deactivate()
        assert "disconnect" in second.requests


class TestMultipleConnections:
    def test_new_button_adds_an_independent_connection(self, qtbot) -> None:
        first, second = FakeNetApi(), FakeNetApi()
        pool = [first, second]
        host = FakeToolHost()
        module = SocketToolModule(api_factory=lambda: pool.pop(0))
        module.activate(host)
        keep(module)

        module.pane.new_button.click()  # type: ignore[union-attr]
        assert module.connection_count == 2
        assert host.added[1].pane_id == "socket.session.2"
        assert host.added[1].title == "网络调试 2"
        assert host.added[1].placement is PanePlacement.SPLIT
        assert first.listener_count() == 1 and second.listener_count() == 1
        assert first is not second

        # Events are routed to the pane that owns the service, not to the first one.
        second.emit(Direction.RX, b"only the second pane")
        qtbot.waitUntil(
            lambda: "only the second pane" in host.added[1].widget.receive_view.toPlainText()
        )
        assert "only the second pane" not in host.added[0].widget.receive_view.toPlainText()

    def test_one_injected_service_cannot_be_opened_twice(self) -> None:
        api = FakeNetApi()
        host = FakeToolHost()
        module = activate(api, host)
        module.pane.new_button.click()  # type: ignore[union-attr]
        assert module.connection_count == 1
        assert len(host.added) == 1
        assert host.errors and host.errors[0][0] == "新建网络连接失败"
        assert "api_factory" in host.errors[0][1]

    def test_deactivate_shuts_down_every_owned_connection(self, monkeypatch) -> None:
        import egt.tools.socket.presentation.module as module_module

        apis = [FakeNetApi(), FakeNetApi()]
        created = list(apis)
        monkeypatch.setattr(module_module, "build_default_api", lambda: created.pop(0))
        host = FakeToolHost()
        module = SocketToolModule()
        module.activate(host)
        module.pane.new_button.click()  # type: ignore[union-attr]
        module.deactivate()
        assert module.connection_count == 0
        assert [api.shutdown_calls for api in apis] == [1, 1]


class TestNoArgumentConstruction:
    def test_construction_opens_nothing_and_starts_no_service(self) -> None:
        module = SocketToolModule()
        assert module.api is None
        assert module.bridge is None

    def test_activation_builds_an_owned_service_and_teardown_shuts_it_down(
        self, monkeypatch
    ) -> None:
        import egt.tools.socket.presentation.module as module_module

        created = [FakeNetApi(), FakeNetApi()]
        monkeypatch.setattr(module_module, "build_default_api", lambda: created.pop(0))
        module = SocketToolModule()
        host = FakeToolHost()
        module.activate(host)
        first = module.api
        module.deactivate()
        assert first.shutdown_calls == 1
        assert module.api is None
        host.panes.clear()  # the shell destroyed the pane with the last activation
        # a later activation gets a fresh service (the first one is not restartable)
        module.activate(host)
        assert module.api is not first
        assert len(created) == 0
        module.deactivate()

    def test_a_shutdown_failure_is_reported(self, monkeypatch) -> None:
        import egt.tools.socket.presentation.module as module_module

        class FailingShutdown(FakeNetApi):
            def shutdown(self, timeout_s: float = 3.0) -> None:
                self.shutdown_calls += 1
                raise RuntimeError("worker stuck")

        api = FailingShutdown()
        monkeypatch.setattr(module_module, "build_default_api", lambda: api)
        host = FakeToolHost()
        module = SocketToolModule()
        module.activate(host)
        module.deactivate()
        assert host.errors == [("停止网络调试服务失败：worker stuck", "")]
        assert module.api is None
