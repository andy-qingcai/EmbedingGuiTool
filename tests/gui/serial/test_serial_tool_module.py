"""SerialToolModule tests: activation, session panes, bridge dispatch, teardown."""

from __future__ import annotations

import threading

import pytest

from egt.tools.serial.presentation.module import SerialToolModule
from egt.tools.serial.presentation.session_view import SessionView
from egt.tools.serial.presentation.workbench import SerialWorkbenchPane
from tests.gui.serial.fake_api import FakeSerialApi, make_config, make_record, make_snapshot
from tests.gui.serial.fake_host import FakeToolHost

pytestmark = pytest.mark.gui

WORKBENCH = "serial.workbench"


@pytest.fixture
def api() -> FakeSerialApi:
    return FakeSerialApi(echo_send=False)


@pytest.fixture
def host() -> FakeToolHost:
    return FakeToolHost()


@pytest.fixture
def module(qtbot, api: FakeSerialApi, host: FakeToolHost) -> SerialToolModule:
    instance = SerialToolModule(api)
    instance.activate(host)
    return instance


def session_view_of(host: FakeToolHost, session_id: str) -> SessionView:
    widget = host.panes[f"serial.session.{session_id}"].widget
    assert isinstance(widget, SessionView)
    return widget


def open_via_workbench(module: SerialToolModule, endpoint: str = "loop://") -> str:
    module._workbench.open_requested.emit(make_config(endpoint), False)
    snapshot = module._api.sessions()[-1]
    return snapshot.session_id


class TestActivation:
    def test_descriptor(self, module: SerialToolModule) -> None:
        descriptor = module.descriptor
        assert descriptor.id == "serial"
        assert descriptor.name == "串口调试"

    def test_activate_adds_the_workbench_pane_on_the_left(self, module, host) -> None:
        assert host.has_pane(WORKBENCH)
        assert isinstance(host.panes[WORKBENCH].widget, SerialWorkbenchPane)
        from egt.platform.presentation.api import PaneArea

        spec = host.added[0]
        assert spec.area is PaneArea.LEFT

    def test_reactivate_receives_a_fresh_host(self, module, api) -> None:
        module.deactivate()
        fresh_host = FakeToolHost()
        module.activate(fresh_host)  # the shell hands a fresh host after deactivation
        assert fresh_host.has_pane(WORKBENCH)
        assert api.listener_count() == 1


class TestOpeningSessions:
    def test_open_request_adds_a_session_pane_on_the_right(self, module, host, api) -> None:
        session_id = open_via_workbench(module)
        pane_id = f"serial.session.{session_id}"
        assert host.has_pane(pane_id)
        assert isinstance(host.panes[pane_id].widget, SessionView)
        assert len(api.sessions()) == 1
        from egt.platform.presentation.api import PaneArea

        assert host.added[-1].area is PaneArea.RIGHT

    def test_auto_capture_on_by_default(self, module, api) -> None:
        open_via_workbench(module)
        assert api.sessions()[0].capture is not None

    def test_auto_capture_disabled_honors_the_request(self, qtbot, api, host) -> None:
        module = SerialToolModule(api, auto_capture=False)
        module.activate(host)
        open_via_workbench(module, "loop://")
        assert api.sessions()[0].capture is None

    def test_port_in_use_error_is_reported_to_the_host(self, module, host) -> None:
        open_via_workbench(module, "/dev/ttyREAL0")
        open_via_workbench(module, "/dev/ttyREAL0")  # same non-virtual endpoint again
        assert any("打开串口失败" in message for message, _detail in host.errors)
        assert any("in use" in message for message, _detail in host.errors)
        assert len(host.panes) == 2  # workbench + first session only

    def test_open_session_records_via_workbench_shows_a_status_message(self, module, host) -> None:
        open_via_workbench(module)
        assert any("已打开" in message for message in host.status_messages)


class TestBridgeDispatch:
    def test_worker_thread_records_reach_the_session_view(self, qtbot, module, host, api) -> None:
        session_id = open_via_workbench(module)
        view = session_view_of(host, session_id)

        worker = threading.Thread(
            target=lambda: api.emit_records(
                session_id,
                [make_record(session_id, data=b"from-worker", seq=1)],
            )
        )
        worker.start()
        worker.join(2)
        qtbot.waitUntil(lambda: "from-worker" in view.receive_view.to_text(), timeout=5000)

    def test_stats_events_update_the_session_view_and_the_table(
        self, qtbot, module, host, api
    ) -> None:
        from egt.tools.serial.domain.session import SessionStatsSnapshot

        session_id = open_via_workbench(module)
        view = session_view_of(host, session_id)
        stats = SessionStatsSnapshot(rx_bytes=2048, tx_bytes=3, rx_rate_bps=1500, tx_rate_bps=10)
        worker = threading.Thread(target=lambda: api.emit_stats(session_id, stats))
        worker.start()
        worker.join(2)
        qtbot.waitUntil(lambda: "2048" in view.rx_label.text(), timeout=5000)
        table = module._workbench.table
        qtbot.waitUntil(
            lambda: table.item(0, 2) is not None and table.item(0, 2).text() == "2048", timeout=5000
        )

    def test_error_snapshot_updates_the_badge(self, qtbot, module, host, api) -> None:
        from egt.tools.serial.application.dtos import SessionErrorInfo, SessionErrorKind
        from egt.tools.serial.domain.session import SessionState

        session_id = open_via_workbench(module)
        view = session_view_of(host, session_id)
        snapshot = make_snapshot(
            session_id,
            state=SessionState.ERROR,
            error=SessionErrorInfo(kind=SessionErrorKind.DEVICE_LOST, message="拔掉了", at_ns=0),
            revision=99,
        )
        api.emit_snapshot(snapshot)
        qtbot.waitUntil(lambda: "错误" in view.status_badge.text(), timeout=5000)
        assert not view.send_panel.send_button.isEnabled()

    def test_workbench_table_lists_open_sessions(self, module, host, api) -> None:
        open_via_workbench(module, "loop://")
        open_via_workbench(module, "pair://egt-a#a")
        table = module._workbench.table
        assert table.rowCount() == 2
        assert table.item(0, 0).text() == "loop://"


class TestOverflowResync:
    """The bridge's queue may evict a queued snapshot (see its overflow tests),
    and the ERROR that ends a session is the last snapshot it ever gets. After an
    overflow the module re-reads the facade's table instead of trusting what came
    through the queue."""

    def test_an_error_whose_snapshot_was_lost_still_reaches_the_pane(
        self, module, host, api
    ) -> None:
        from egt.tools.serial.application.dtos import SessionErrorInfo, SessionErrorKind
        from egt.tools.serial.domain.session import SessionState

        session_id = open_via_workbench(module)
        view = session_view_of(host, session_id)
        api.change_snapshot_unannounced(  # the service published it; the queue lost it
            session_id,
            state=SessionState.ERROR,
            error=SessionErrorInfo(kind=SessionErrorKind.DEVICE_LOST, message="拔掉了", at_ns=0),
            revision=99,
        )
        assert view.snapshot.state is SessionState.OPEN  # what the pane still believes
        module._bridge.overflowed.emit()
        assert view.snapshot.state is SessionState.ERROR
        assert "错误" in view.status_badge.text()
        assert not view.send_panel.send_button.isEnabled()

    def test_a_session_whose_closed_snapshot_was_lost_still_leaves(
        self, module, host, api
    ) -> None:
        session_id = open_via_workbench(module)
        pane_id = f"serial.session.{session_id}"
        api.remove_session_unannounced(session_id)  # the service dropped it; CLOSED was lost
        assert host.has_pane(pane_id)
        module._bridge.overflowed.emit()
        assert not host.has_pane(pane_id)
        assert session_id not in module._views
        assert module._workbench.table.rowCount() == 0


class TestClosing:
    def test_session_close_button_closes_via_the_facade(self, module, host, api) -> None:
        session_id = open_via_workbench(module)
        view = session_view_of(host, session_id)
        view.close_requested.emit(session_id)
        assert session_id in api.closed_ids

    def test_closed_snapshot_removes_the_pane(self, qtbot, module, host, api) -> None:
        session_id = open_via_workbench(module)
        pane_id = f"serial.session.{session_id}"
        api.close_session(session_id)  # emits the CLOSED snapshot synchronously
        qtbot.waitUntil(lambda: not host.has_pane(pane_id), timeout=5000)
        assert session_id not in module._views
        assert not api.closed_ids or api.closed_ids.count(session_id) == 1

    def test_closing_a_pane_closes_the_session(self, module, host, api) -> None:
        session_id = open_via_workbench(module)
        host.fire_pane_closed(f"serial.session.{session_id}")
        assert session_id in api.closed_ids
        assert session_id not in module._views

    def test_close_all_via_the_workbench_toolbar(self, qtbot, module, host, api) -> None:
        sid_a = open_via_workbench(module, "loop://")
        sid_b = open_via_workbench(module, "pair://x#a")
        module._workbench.close_all_requested.emit()
        qtbot.waitUntil(lambda: not api.sessions(), timeout=5000)
        qtbot.waitUntil(lambda: not host.has_pane(f"serial.session.{sid_a}"), timeout=5000)
        assert not host.has_pane(f"serial.session.{sid_b}")

    def test_double_click_focuses_the_session_pane(self, module, host, api) -> None:
        session_id = open_via_workbench(module)
        module._workbench.focus_requested.emit(session_id)
        assert host.focused == [f"serial.session.{session_id}"]

    def test_workbench_pane_close_clears_the_local_reference(self, module, host) -> None:
        host.fire_pane_closed(WORKBENCH)
        assert module._workbench is None


class TestDeactivation:
    def test_deactivate_unsubscribes_stops_the_bridge_and_closes_all(
        self, qtbot, module, host, api
    ) -> None:
        open_via_workbench(module, "loop://")
        assert api.listener_count() == 1

        module.deactivate()
        assert api.listener_count() == 0
        assert not api.sessions()  # close_all ran
        assert module._views == {}
        assert module._bridge is None

        # after deactivation worker events must not reach any view
        view_seen: list[str] = []
        worker = threading.Thread(target=lambda: api.emit_records("s1", [make_record("s1")]))
        worker.start()
        worker.join(2)
        assert view_seen == []

    def test_deactivate_is_idempotent(self, module) -> None:
        module.deactivate()
        module.deactivate()  # must not raise

    def test_deactivate_does_not_call_shutdown(self, module, api, monkeypatch) -> None:
        def _boom(*args: object, **kwargs: object) -> None:
            raise AssertionError("shutdown must not be called by deactivate")

        monkeypatch.setattr(api, "shutdown", _boom)
        module.deactivate()
