"""PlotToolModule tests: activation, bridge dispatch, teardown, idempotence."""

from __future__ import annotations

import threading

import pytest

from egt.platform.presentation.api import PaneArea
from egt.tools.plot.domain.spec import ParseKind, ParserSpec
from egt.tools.plot.presentation.module import PANE_ID, PANE_TITLE, PlotToolModule
from egt.tools.plot.presentation.view import SETTING_PARSER, PlotPane
from tests.gui.plot.conftest import keep
from tests.gui.plot.fake_api import FakePlotApi, make_batch, serial_info
from tests.gui.plot.fake_host import FakeToolHost

pytestmark = pytest.mark.gui

SAVED = ParserSpec(kind=ParseKind.REGEX, pattern=r"(?P<v>\d+)")


def activate(qtbot, api: FakePlotApi, host: FakeToolHost) -> PlotToolModule:
    module = PlotToolModule(api)
    module.activate(host)
    keep(module)  # deactivated by the conftest when the test ends
    if module.pane is not None:
        qtbot.addWidget(module.pane)
    return module


class TestActivation:
    def test_descriptor(self, qtbot) -> None:
        module = activate(qtbot, FakePlotApi(), FakeToolHost())
        descriptor = module.descriptor
        assert descriptor.id == "plot"
        assert descriptor.name == "绘图"
        assert "曲线" in descriptor.description

    def test_activate_docks_one_pane_as_a_top_strip(self, qtbot) -> None:
        host = FakeToolHost()
        module = activate(qtbot, FakePlotApi(), host)
        assert host.has_pane(PANE_ID)
        spec = host.added[0]
        assert spec.pane_id == PANE_ID
        assert spec.title == PANE_TITLE
        assert spec.area is PaneArea.TOP  # a strip across the top, next to nothing
        assert isinstance(spec.widget, PlotPane)
        assert module.pane is spec.widget

    def test_activate_subscribes_the_bridge(self, qtbot) -> None:
        api = FakePlotApi()
        module = activate(qtbot, api, FakeToolHost())
        assert api.listener_count() == 1
        assert module.bridge is not None
        assert module.bridge._timer.isActive()

    def test_activation_shows_the_rows_that_were_already_there(self, qtbot) -> None:
        api = FakePlotApi()
        api.push_values([float(index) for index in range(12)], notify=False)
        module = activate(qtbot, api, FakeToolHost())
        assert module.pane is not None
        assert module.pane.row_count == 12
        assert module.pane.value_at("ch1", 11) == 11.0

    def test_a_saved_parser_is_applied_on_activation(self, qtbot) -> None:
        api = FakePlotApi()
        host = FakeToolHost()
        host.settings.set(SETTING_PARSER, SAVED.to_dict())
        module = activate(qtbot, api, host)
        assert api.parser == SAVED
        assert api.requests.count("set_parser") == 1
        assert module.pane is not None
        # the pane learns the new parser through the bridge, like any change
        qtbot.waitUntil(lambda: module.pane.parser_spec() == SAVED, timeout=3000)

    def test_without_a_saved_parser_nothing_is_applied(self, qtbot) -> None:
        api = FakePlotApi()
        activate(qtbot, api, FakeToolHost())
        assert "set_parser" not in api.requests

    def test_an_already_active_parser_is_not_applied_twice(self, qtbot) -> None:
        api = FakePlotApi()
        host = FakeToolHost()
        host.settings.set(SETTING_PARSER, SAVED.to_dict())
        module = activate(qtbot, api, host)
        module.deactivate()
        host.panes.clear()  # the shell destroyed the pane with the last activation
        module.activate(host)
        assert api.requests.count("set_parser") == 1

    def test_a_failed_initial_read_is_reported_and_the_pane_still_works(self, qtbot) -> None:
        api = FakePlotApi()
        api.push_values([1.0] * 5, notify=False)
        api.read_rows_error = RuntimeError("disk on fire")
        host = FakeToolHost()
        module = activate(qtbot, api, host)
        assert host.errors == [("绘图：读取当前数据失败（详见日志）", "")]
        assert module.pane is not None
        api.read_rows_error = None
        worker = threading.Thread(target=lambda: api.push_values([2.0] * 4, start_index=5))
        worker.start()
        worker.join(2)
        qtbot.waitUntil(
            lambda: module.pane is not None and module.pane.row_count == 9, timeout=5000
        )

    def test_a_saved_parser_the_service_refuses_is_reported(self, qtbot) -> None:
        api = FakePlotApi()
        api.set_parser_error = RuntimeError("worker said no")
        host = FakeToolHost()
        host.settings.set(SETTING_PARSER, SAVED.to_dict())
        module = activate(qtbot, api, host)
        assert len(host.errors) == 1
        assert host.errors[0][0] == "绘图：应用保存的解析配置失败"
        assert "worker said no" in host.errors[0][1]
        assert module.pane is not None  # the tool opened all the same


class TestBridgeDispatch:
    def test_rows_from_a_worker_thread_reach_the_pane(self, qtbot) -> None:
        api = FakePlotApi()
        module = activate(qtbot, api, FakeToolHost())
        worker = threading.Thread(target=lambda: api.push_values([1.0, 2.0, 3.0]))
        worker.start()
        worker.join(2)
        assert module.pane is not None
        qtbot.waitUntil(lambda: module.pane.row_count == 3, timeout=5000)
        assert module.pane.value_at("ch1", 2) == 3.0

    def test_snapshots_from_a_worker_thread_update_the_controls(self, qtbot) -> None:
        api = FakePlotApi()
        module = activate(qtbot, api, FakeToolHost())
        worker = threading.Thread(target=lambda: api.seed(source=serial_info("s1", "sensor")))
        worker.start()
        worker.join(2)
        assert module.pane is not None
        qtbot.waitUntil(lambda: module.pane.source_label.text() == "sensor", timeout=5000)

    def test_stats_from_a_worker_thread_update_the_table(self, qtbot) -> None:
        api = FakePlotApi()
        module = activate(qtbot, api, FakeToolHost())
        api.push_values([4.0, 2.0])
        assert module.pane is not None
        worker = threading.Thread(target=api.emit_stats)
        worker.start()
        worker.join(2)
        qtbot.waitUntil(lambda: module.pane.row_count == 2, timeout=5000)
        qtbot.waitUntil(lambda: api.listener_count() == 1, timeout=5000)

    def test_an_overflow_notice_reaches_the_pane(self, qtbot) -> None:
        api = FakePlotApi()
        module = activate(qtbot, api, FakeToolHost())
        api.push_values([1.0] * 6, notify=False)  # rows the display never got
        assert module.bridge is not None and module.pane is not None
        module.bridge.overflow_notice.emit(2)
        assert "丢弃了 2 个显示事件" in module.pane.notice_text
        assert module.pane.row_count == 6  # and the copy was rebuilt

    def test_a_batch_emitted_on_the_gui_thread_is_applied_too(self, qtbot) -> None:
        api = FakePlotApi()
        module = activate(qtbot, api, FakeToolHost())
        assert module.bridge is not None
        module.bridge.on_rows(make_batch(0, [7.0]))
        assert module.pane is not None
        qtbot.waitUntil(lambda: module.pane.row_count == 1, timeout=5000)


class TestTeardown:
    def test_closing_the_pane_drops_the_reference(self, qtbot) -> None:
        host = FakeToolHost()
        module = activate(qtbot, FakePlotApi(), host)
        host.fire_pane_closed(PANE_ID)
        assert module.pane is None

    def test_a_closed_pane_of_another_tool_is_ignored(self, qtbot) -> None:
        host = FakeToolHost()
        module = activate(qtbot, FakePlotApi(), host)
        host.fire_pane_closed("ppk2.main")
        assert module.pane is not None

    def test_deactivate_stops_the_bridge_and_unsubscribes(self, qtbot) -> None:
        api = FakePlotApi()
        module = activate(qtbot, api, FakeToolHost())
        bridge = module.bridge
        assert bridge is not None
        module.deactivate()
        assert api.listener_count() == 0
        assert not bridge._timer.isActive()
        assert module.pane is None and module.bridge is None

    def test_deactivate_closes_the_session_the_tool_opened(self, qtbot) -> None:
        api = FakePlotApi()
        module = activate(qtbot, api, FakeToolHost())
        source_id = api.open_serial("COM3")
        module.deactivate()
        assert api.closed == [source_id]
        assert api.snapshot().source is None

    def test_deactivate_leaves_a_session_it_only_read(self, qtbot) -> None:
        api = FakePlotApi()
        source_id = api.open_serial("COM3")
        api.detach()
        api.seed(sources=[serial_info(source_id, "gps")])
        api.attach_serial(source_id)
        api.closed.clear()  # only what the module does from here on counts
        module = activate(qtbot, api, FakeToolHost())
        module.deactivate()
        assert api.closed == []

    def test_a_failing_detach_is_reported_to_the_host(self, qtbot) -> None:
        api = FakePlotApi()
        module = activate(qtbot, api, FakeToolHost())
        host = FakeToolHost()
        module.deactivate()
        module.activate(host)
        api.detach_error = RuntimeError("boom")
        module.deactivate()
        assert host.errors == [("断开绘图数据源失败：boom", "")]
        assert module.pane is None  # teardown finished all the same

    def test_deactivate_is_idempotent(self, qtbot) -> None:
        api = FakePlotApi()
        module = activate(qtbot, api, FakeToolHost())
        module.deactivate()
        module.deactivate()
        assert api.requests.count("detach") == 1

    def test_deactivate_without_activation_touches_nothing(self, qtbot) -> None:
        api = FakePlotApi()
        PlotToolModule(api).deactivate()
        assert api.requests == []

    def test_reactivation_gets_a_fresh_pane_and_bridge(self, qtbot) -> None:
        api = FakePlotApi()
        host = FakeToolHost()
        module = activate(qtbot, api, host)
        first_pane, first_bridge = module.pane, module.bridge
        module.deactivate()
        host.panes.clear()
        module.activate(host)
        assert module.pane is not None and module.pane is not first_pane
        assert module.bridge is not None and module.bridge is not first_bridge
        assert api.listener_count() == 1
        assert module.bridge._timer.isActive()
