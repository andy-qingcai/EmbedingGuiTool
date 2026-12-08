"""Ppk2ToolModule tests: activation, bridge dispatch, teardown, idempotence."""

from __future__ import annotations

import threading

import pytest

from egt.platform.presentation.api import PaneArea
from egt.tools.ppk2.application.dtos import ProbeState
from egt.tools.ppk2.domain.model import InvalidSessionState, MeasurementMode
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


class _YesNo:
    """An injectable confirmer that records the question and answers fixed."""

    def __init__(self, result: bool) -> None:
        self.result = result
        self.calls: list[tuple[str, str]] = []

    def __call__(self, title: str, message: str) -> bool:
        self.calls.append((title, message))
        return self.result


class _Recorder:
    """An injectable notifier that records what it was asked to show."""

    def __init__(self) -> None:
        self.calls: list[tuple[str, str]] = []

    def __call__(self, title: str, message: str) -> None:
        self.calls.append((title, message))


class TestLeavingAPoweredProbe:
    """Closing the tool ends the connection, and that does not cut the supply."""

    PORT = "/dev/cu.usbmodemPPK2"

    def _powered(self, api: FakePpk2Api) -> None:
        api.connect(self.PORT)
        api.set_mode(MeasurementMode.SOURCE)
        api.set_source_voltage(3000)
        api.set_dut_power(True, confirmed=True)

    def test_closing_while_powered_asks_whether_to_power_off_first(
        self, qtbot, api, host
    ) -> None:
        confirmer = _YesNo(result=True)
        module = Ppk2ToolModule(api, confirmer=confirmer)
        module.activate(host)
        self._powered(api)

        module.deactivate()

        assert len(confirmer.calls) == 1
        title, message = confirmer.calls[0]
        assert title == "关闭 PPK2 工具确认"
        assert self.PORT in message and "3000 mV" in message and "不会切断" in message
        assert [name for name, _args, _kwargs in api.commands[-2:]] == [
            "set_dut_power",
            "disconnect",
        ]
        assert api.command_names("set_dut_power")[-1] == ((False,), {"confirmed": False})

    def test_keeping_the_supply_just_disconnects(self, qtbot, api, host) -> None:
        confirmer = _YesNo(result=False)
        module = Ppk2ToolModule(api, confirmer=confirmer)
        module.activate(host)
        self._powered(api)
        before = len(api.command_names("set_dut_power"))

        module.deactivate()

        assert len(confirmer.calls) == 1
        assert len(api.command_names("set_dut_power")) == before  # no power command sent
        assert api.command_names("disconnect") == [((), {})]

    def test_closing_while_unpowered_asks_nothing(self, qtbot, api, host) -> None:
        confirmer = _YesNo(result=True)
        module = Ppk2ToolModule(api, confirmer=confirmer)
        module.activate(host)
        api.connect(self.PORT)

        module.deactivate()

        assert confirmer.calls == []
        assert api.command_names("disconnect") == [((), {})]

    def test_ampere_mode_is_described_as_powered_not_as_a_voltage(
        self, qtbot, api, host
    ) -> None:
        """In ampere mode the PPK2 does not feed the DUT: there is no voltage to name."""
        confirmer = _YesNo(result=False)
        module = Ppk2ToolModule(api, confirmer=confirmer)
        module.activate(host)
        api.connect(self.PORT)
        api.set_dut_power(True, confirmed=True)

        module.deactivate()

        [(title, message)] = confirmer.calls
        assert title == "关闭 PPK2 工具确认"
        assert "接通状态" in message and "mV" not in message

    def test_a_power_off_that_cannot_be_queued_is_reported_and_the_tool_still_leaves(
        self, qtbot, api, host
    ) -> None:
        """Deactivation must finish: no hidden live connection is left behind."""
        confirmer = _YesNo(result=True)
        module = Ppk2ToolModule(api, confirmer=confirmer)
        module.activate(host)
        self._powered(api)
        api.fail_next_command = InvalidSessionState("probe is gone")

        module.deactivate()

        assert api.command_names("disconnect") == [((), {})]
        assert any("仍带电" in message for message, _detail in host.errors)

    def test_leaving_with_the_supply_unconfirmed_says_so_where_it_is_still_seen(
        self, qtbot, api, host
    ) -> None:
        """The pane's red warning disappears with the pane. When nothing says the
        DUT is unpowered - the power-off never reached the probe, or the link
        ended while powered - leaving it says so once more: nothing can be sent
        now, so there is nothing to ask, only to tell."""
        confirmer = _YesNo(result=True)
        notifier = _Recorder()
        module = Ppk2ToolModule(api, confirmer=confirmer, notifier=notifier)
        module.activate(host)
        self._powered(api)
        api.disconnect()  # the user kept the supply on, or the link dropped
        assert api.snapshot().dut_power_may_persist is True

        module.deactivate()

        [(title, message)] = notifier.calls
        assert "仍带电" in title
        assert "不会切断" in message and "DUT 断电" in message  # what is true, and what to do
        assert confirmer.calls == []  # no connection left: a question would be pointless
        assert any("仍带电" in entry for entry, _detail in host.errors)  # it outlives the pane

    def test_leaving_with_the_supply_known_off_says_nothing(self, qtbot, api, host) -> None:
        notifier = _Recorder()
        module = Ppk2ToolModule(api, notifier=notifier)
        module.activate(host)
        self._powered(api)
        api.set_dut_power(False)  # switched off while still connected: known to be off
        api.disconnect()

        module.deactivate()

        assert notifier.calls == []
        assert host.errors == []

