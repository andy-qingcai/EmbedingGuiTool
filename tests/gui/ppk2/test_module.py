"""Ppk2ToolModule tests: activation, bridge dispatch, teardown, idempotence."""

from __future__ import annotations

import threading

import pytest

from egt.platform.presentation.api import PaneArea
from egt.tools.ppk2.application.dtos import ProbeState
from egt.tools.ppk2.presentation.module import PANE_ID, PANE_TITLE, Ppk2ToolModule
from egt.tools.ppk2.presentation.view import Ppk2ToolPane
from tests.gui.ppk2.fake_api import FakePpk2Api, make_batch, make_identity, make_snapshot
from tests.gui.ppk2.fake_host import FakeToolHost

pytestmark = pytest.mark.gui


@pytest.fixture
def api() -> FakePpk2Api:
    return FakePpk2Api()


@pytest.fixture
def host() -> FakeToolHost:
    return FakeToolHost()


@pytest.fixture
def module(qtbot, api: FakePpk2Api, host: FakeToolHost) -> Ppk2ToolModule:
    instance = Ppk2ToolModule(api)
    instance.activate(host)
    if instance.pane is not None:
        qtbot.addWidget(instance.pane)
    return instance


class TestActivation:
    def test_descriptor(self, module: Ppk2ToolModule) -> None:
        descriptor = module.descriptor
        assert descriptor.id == "ppk2"
        assert descriptor.name == "功耗分析 (PPK2)"
        assert "PPK2" in descriptor.description

    def test_activate_adds_the_pane_on_the_right(self, module, host) -> None:
        assert host.has_pane(PANE_ID)
        spec = host.added[0]
        assert spec.pane_id == PANE_ID
        assert spec.title == PANE_TITLE
        assert spec.area is PaneArea.RIGHT
        assert isinstance(spec.widget, Ppk2ToolPane)
        assert module.pane is spec.widget

    def test_activate_subscribes_the_bridge(self, module, api) -> None:
        assert api.listener_count() == 1
        assert module.bridge is not None
        assert module.bridge._timer.isActive()

    def test_activate_applies_the_current_snapshot(self, qtbot, api, host) -> None:
        api.connect("/dev/ttyPPK2")  # already connected before activation
        module = Ppk2ToolModule(api)
        module.activate(host)
        if module.pane is not None:
            qtbot.addWidget(module.pane)
        assert module.pane is not None
        assert "已连接" in module.pane.status_badge.text()


class TestBridgeDispatch:
    def test_worker_thread_batches_reach_the_chart(self, qtbot, module, host, api) -> None:
        pane = module.pane
        assert pane is not None
        worker = threading.Thread(
            target=lambda: api.emit_batch(make_batch(0, [1.0, 2.0, 3.0]))
        )
        worker.start()
        worker.join(2)
        qtbot.waitUntil(lambda: pane.chart.has_data, timeout=5000)

    def test_worker_thread_snapshots_update_the_badge(self, qtbot, module, api) -> None:
        pane = module.pane
        assert pane is not None
        snapshot = make_snapshot(
            state=ProbeState.CONNECTED,
            port="/dev/ttyPPK2",
            identity=make_identity(calibrated=True),
        )
        worker = threading.Thread(target=lambda: api.emit_snapshot(snapshot))
        worker.start()
        worker.join(2)
        qtbot.waitUntil(lambda: "已连接" in pane.status_badge.text(), timeout=5000)

    def test_worker_thread_stats_update_the_panel(self, qtbot, module, api) -> None:
        from egt.tools.ppk2.domain.model import PowerStats

        pane = module.pane
        assert pane is not None
        stats = PowerStats(n_samples=42_000, duration_s=0.42, mean_ua=500.0)
        snapshot = make_snapshot(state=ProbeState.STREAMING, stats=stats)
        worker = threading.Thread(target=lambda: api.emit_stats(snapshot))
        worker.start()
        worker.join(2)
        qtbot.waitUntil(lambda: "42,000" in pane.samples_label.text(), timeout=5000)

    def test_overflow_reaches_the_pane_as_a_visible_notice(self, qtbot, module, api) -> None:
        pane = module.pane
        assert pane is not None
        snapshot = api.snapshot()
        for _ in range(20_500):  # the bridge queue holds 20 000 events
            api.emit_snapshot(snapshot)
        qtbot.waitUntil(lambda: pane.notice_label.isVisibleTo(pane), timeout=5000)
        assert "500" in pane.notice_label.text()


class TestPaneClose:
    def test_pane_close_drops_the_reference(self, module, host) -> None:
        assert module.pane is not None
        host.fire_pane_closed(PANE_ID)
        assert module.pane is None

    def test_unknown_pane_ids_are_ignored(self, module, host) -> None:
        host.fire_pane_closed("serial.session.s1")
        assert module.pane is not None

    def test_deactivate_after_a_pane_close_is_harmless(self, module, host, api) -> None:
        host.fire_pane_closed(PANE_ID)
        module.deactivate()
        assert api.disconnect_count >= 1


class TestDeactivation:
    def test_deactivate_unsubscribes_stops_the_bridge_and_disconnects(
        self, qtbot, module, host, api
    ) -> None:
        assert api.listener_count() == 1
        module.deactivate()
        assert api.listener_count() == 0
        assert api.disconnect_count >= 1
        assert module._bridge is None
        assert module._pane is None
        assert module.bridge is None

        # after deactivation worker events must not reach the (gone) pane
        worker = threading.Thread(target=lambda: api.emit_batch(make_batch(0, [1.0])))
        worker.start()
        worker.join(2)
        assert module.pane is None

    def test_deactivate_is_idempotent(self, module) -> None:
        module.deactivate()
        module.deactivate()  # must not raise

    def test_deactivate_does_not_call_shutdown(self, module, api, monkeypatch) -> None:
        def _boom(*args: object, **kwargs: object) -> None:
            raise AssertionError("shutdown must not be called by deactivate")

        monkeypatch.setattr(api, "shutdown", _boom)
        module.deactivate()

    def test_deactivate_reports_a_failing_disconnect(self, module, host, api) -> None:
        api.fail_next_command = RuntimeError("usb stuck")
        module.deactivate()
        assert any("断开 PPK2 失败" in message for message, _detail in host.errors)

    def test_reactivate_receives_a_fresh_host(self, qtbot, module, api, host) -> None:
        module.deactivate()
        fresh_host = FakeToolHost()
        module.activate(fresh_host)
        assert fresh_host.has_pane(PANE_ID)
        assert api.listener_count() == 1
