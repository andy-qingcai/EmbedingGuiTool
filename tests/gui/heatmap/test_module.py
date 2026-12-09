"""HeatmapToolModule tests: activation, bridge dispatch, teardown, idempotence.

Every activated module is registered with :func:`tests.gui.heatmap.conftest.keep`
and taken down by the conftest when the test ends.
"""

from __future__ import annotations

import threading

import pytest
from PyQt6 import sip
from PyQt6.QtCore import QCoreApplication, QEvent

from egt.platform.presentation.api import PaneArea, PanePlacement
from egt.tools.heatmap.application.dtos import FrameNotice
from egt.tools.heatmap.presentation.module import PANE_ID, PANE_TITLE, HeatmapToolModule
from egt.tools.heatmap.presentation.view import SETTING_SPEC, HeatmapPane
from tests.gui.heatmap.conftest import keep
from tests.gui.heatmap.fake_api import FRAME64, QUAD, SPEC_QUAD, FakeHeatmapApi, serial_info
from tests.gui.heatmap.fake_host import FakeToolHost
from tests.gui.heatmap.test_view import feed, use_quads

pytestmark = pytest.mark.gui

STATS_ONE_FRAME = "帧 1（保留 1，淘汰 0） · 跳过 0 字节 · 空洞 0 · 丢弃块 0"


def activate(api: FakeHeatmapApi, host: FakeToolHost) -> HeatmapToolModule:
    """An active module; it is deactivated when the test ends, whatever the test does."""
    module = HeatmapToolModule(api)
    module.activate(host)
    keep(module)
    return module


def flush_deletes() -> None:
    """Deliver the ``deleteLater`` calls a deactivation queued."""
    QCoreApplication.sendPostedEvents(None, QEvent.Type.DeferredDelete)


class TestActivation:
    def test_a_failed_activation_takes_down_what_it_started(self, monkeypatch) -> None:
        # A pane that cannot be built (a corrupt setting, a platform defect):
        # the bridge and the api subscription must not outlive the attempt.
        import egt.tools.heatmap.presentation.module as module_module

        class BrokenPane:
            def __init__(self, *args, **kwargs) -> None:  # noqa: ANN002, ANN003
                raise RuntimeError("pane cannot be built")

        monkeypatch.setattr(module_module, "HeatmapPane", BrokenPane)
        api = FakeHeatmapApi()
        module = HeatmapToolModule(api)
        with pytest.raises(RuntimeError):
            module.activate(FakeToolHost())
        assert api.listener_count() == 0
        assert module.bridge is None and module.pane is None

    def test_descriptor(self) -> None:
        module = activate(FakeHeatmapApi(), FakeToolHost())
        descriptor = module.descriptor
        assert descriptor.id == "heatmap"
        assert descriptor.name == "热图"
        assert "矩阵" in descriptor.description

    def test_activate_docks_one_pane_as_a_tab_of_the_top_strip(self) -> None:
        host = FakeToolHost()
        module = activate(FakeHeatmapApi(), host)
        assert host.has_pane(PANE_ID)
        spec = host.added[0]
        assert spec.pane_id == PANE_ID
        assert spec.title == PANE_TITLE
        assert spec.area is PaneArea.TOP
        # A tab of the plot's strip, not a strip of its own: two strips made
        # the demo need 1074 px of window height, one needs 917
        # (``tests/gui/test_app_smoke.py::test_the_whole_demo_fits_a_laptop_screen``
        # pins the arrangement in the real workbench).
        assert spec.placement is PanePlacement.TAB
        assert isinstance(spec.widget, HeatmapPane)
        assert module.pane is spec.widget

    def test_activate_subscribes_the_bridge_and_starts_it(self) -> None:
        api = FakeHeatmapApi()
        module = activate(api, FakeToolHost())
        assert api.listener_count() == 1
        assert module.bridge is not None
        assert api._listeners == [module.bridge]  # noqa: SLF001 - and nothing else
        assert module.bridge._timer.isActive()  # noqa: SLF001

    def test_activation_shows_the_frames_that_were_already_there(self) -> None:
        api = FakeHeatmapApi()
        use_quads(api)
        feed(api, 3, notify=False)
        module = activate(api, FakeToolHost())
        assert module.pane is not None
        assert module.pane.shown_index == 2
        assert module.pane.frame_label.text() == "第 2 帧 / 共 3 帧（保留 3）"

    def test_a_saved_frame_spec_is_applied_on_activation(self, qtbot) -> None:
        api = FakeHeatmapApi()
        feed(api, 16)  # 64 bytes: one 8 x 8 frame under the default spec
        host = FakeToolHost()
        host.settings.set(SETTING_SPEC, SPEC_QUAD.to_dict())
        module = activate(api, host)
        assert api.snapshot().spec == SPEC_QUAD
        assert api.requests.count("set_spec") == 1
        pane = module.pane
        assert pane is not None
        # the pane learns the new spec through the bridge, like any change
        qtbot.waitUntil(lambda: pane.spec_from_bar() == SPEC_QUAD, timeout=3000)
        assert pane.frame_label.text() == "第 15 帧 / 共 16 帧（保留 16）"  # 64 bytes = 16 quads

    def test_without_a_saved_frame_spec_nothing_is_applied(self) -> None:
        api = FakeHeatmapApi()
        activate(api, FakeToolHost())
        assert "set_spec" not in api.requests

    def test_a_saved_frame_spec_of_the_wrong_shape_is_ignored(self) -> None:
        api = FakeHeatmapApi()
        host = FakeToolHost()
        host.settings.set(SETTING_SPEC, {"rows": "many"})  # the user edited the file
        module = activate(api, host)
        assert "set_spec" not in api.requests
        assert host.errors == []  # not worth an error dialog
        assert module.pane is not None

    def test_an_already_active_frame_spec_is_not_applied_twice(self) -> None:
        api = FakeHeatmapApi()
        host = FakeToolHost()
        host.settings.set(SETTING_SPEC, SPEC_QUAD.to_dict())
        module = activate(api, host)
        module.deactivate()
        host.panes.clear()  # the shell destroyed the pane with the last activation
        module.activate(host)
        assert api.requests.count("set_spec") == 1
        assert api.snapshot().spec == SPEC_QUAD

    def test_a_failed_initial_read_is_reported_and_the_pane_still_works(self, qtbot) -> None:
        api = FakeHeatmapApi()
        use_quads(api)
        feed(api, 2, notify=False)
        api.snapshot_error = RuntimeError("disk on fire")
        host = FakeToolHost()
        module = activate(api, host)
        assert host.errors == [("热图：读取当前数据失败（详见日志）", "")]
        assert module.pane is not None
        api.snapshot_error = None
        worker = threading.Thread(target=lambda: feed(api, 2, start=2))
        worker.start()
        worker.join(2)
        pane = module.pane
        assert pane is not None
        qtbot.waitUntil(lambda: pane.shown_index == 3, timeout=5000)

    def test_a_failed_initial_read_does_not_go_on_to_the_saved_frame_spec(self) -> None:
        api = FakeHeatmapApi()
        host = FakeToolHost()
        host.settings.set(SETTING_SPEC, SPEC_QUAD.to_dict())
        api.snapshot_error = RuntimeError("disk on fire")
        module = activate(api, host)
        assert host.errors == [("热图：读取当前数据失败（详见日志）", "")]
        assert "set_spec" not in api.requests
        assert module.pane is not None

    def test_a_saved_frame_spec_the_service_refuses_is_reported(self) -> None:
        api = FakeHeatmapApi()
        api.set_spec_error = RuntimeError("worker said no")
        host = FakeToolHost()
        host.settings.set(SETTING_SPEC, SPEC_QUAD.to_dict())
        module = activate(api, host)
        assert host.errors == [("热图：应用保存的帧格式失败", "worker said no")]
        assert module.pane is not None  # the tool opened all the same

    def test_activating_while_active_deactivates_first(self) -> None:
        api = FakeHeatmapApi()
        first, second = FakeToolHost(), FakeToolHost()
        module = activate(api, first)
        old_pane = module.pane
        module.activate(second)
        assert api.requests.count("detach") == 1
        assert api.listener_count() == 1  # the old bridge is gone from the api
        assert module.pane is second.added[0].widget
        assert module.pane is not old_pane


class TestBridgeDispatch:
    def test_a_pane_that_raises_on_an_event_does_not_reach_the_event_loop(
        self, caplog, monkeypatch
    ) -> None:
        import logging

        api = FakeHeatmapApi()
        use_quads(api)
        module = activate(api, FakeToolHost())
        pane = module.pane
        assert pane is not None

        def boom(_notice: object) -> None:
            raise RuntimeError("pane bug")

        monkeypatch.setattr(pane, "apply_notice", boom)
        assert module.bridge is not None
        module.bridge.on_frames(FrameNotice(first_index=0, latest=0, total=1))
        with caplog.at_level(logging.ERROR, logger="egt.tools.heatmap.presentation.module"):
            module.bridge._flush()  # noqa: SLF001 - the dispatch, under test
        assert "热图面板处理" in caplog.text and "apply_notice" in caplog.text

    def test_frames_from_a_worker_thread_reach_the_pane(self, qtbot) -> None:
        api = FakeHeatmapApi()
        use_quads(api)
        module = activate(api, FakeToolHost())
        worker = threading.Thread(target=lambda: feed(api, 3))
        worker.start()
        worker.join(2)
        pane = module.pane
        assert pane is not None
        qtbot.waitUntil(lambda: pane.shown_index == 2, timeout=5000)
        assert pane.shown_frame is not None
        assert list(pane.shown_frame.cells) == [1.0, 2.0, 3.0, 4.0]

    def test_snapshots_from_a_worker_thread_update_the_source_label(self, qtbot) -> None:
        api = FakeHeatmapApi()
        module = activate(api, FakeToolHost())
        worker = threading.Thread(target=lambda: api.seed(source=serial_info("s1", "sensor")))
        worker.start()
        worker.join(2)
        pane = module.pane
        assert pane is not None
        qtbot.waitUntil(lambda: pane.source_label.text() == "sensor", timeout=5000)

    def test_stats_from_a_worker_thread_update_the_status_line(self, qtbot) -> None:
        api = FakeHeatmapApi()
        module = activate(api, FakeToolHost())
        api.feed(FRAME64, notify=False)
        worker = threading.Thread(target=api.emit_stats)
        worker.start()
        worker.join(2)
        pane = module.pane
        assert pane is not None
        qtbot.waitUntil(lambda: pane.stats_label.text() == STATS_ONE_FRAME, timeout=5000)
        assert api.listener_count() == 1

    def test_an_overflow_notice_reaches_the_pane(self) -> None:
        api = FakeHeatmapApi()
        use_quads(api)
        module = activate(api, FakeToolHost())
        feed(api, 6, notify=False)  # frames the display never heard of
        assert module.bridge is not None and module.pane is not None
        module.bridge.overflow_notice.emit(2)
        assert "丢弃了 2 个显示事件" in module.pane.notice_text
        assert module.pane.shown_index == 5  # and the state was re-read

    def test_a_notice_emitted_on_the_gui_thread_is_applied_too(self, qtbot) -> None:
        api = FakeHeatmapApi()
        use_quads(api)
        module = activate(api, FakeToolHost())
        feed(api, 1, notify=False)
        assert module.bridge is not None and module.pane is not None
        module.bridge.on_frames(FrameNotice(first_index=0, latest=0, total=1))
        pane = module.pane
        qtbot.waitUntil(lambda: pane.shown_index == 0, timeout=5000)

    def test_a_closed_pane_is_no_longer_told_anything(self, qtbot) -> None:
        api = FakeHeatmapApi()
        use_quads(api)
        host = FakeToolHost()
        module = activate(api, host)
        pane = module.pane
        assert pane is not None
        host.fire_pane_closed(PANE_ID)  # the shell is about to deactivate the tool
        api.feed(QUAD, notify=False)
        assert module.bridge is not None
        module.bridge.on_frames(FrameNotice(first_index=0, latest=0, total=1))
        qtbot.waitUntil(lambda: module.bridge.pending == 0, timeout=5000)
        assert pane.shown_index is None  # queued events for a closed pane are dropped


class TestTeardown:
    def test_closing_the_pane_drops_the_reference(self) -> None:
        host = FakeToolHost()
        module = activate(FakeHeatmapApi(), host)
        host.fire_pane_closed(PANE_ID)
        assert module.pane is None

    def test_a_closed_pane_of_another_tool_is_ignored(self) -> None:
        host = FakeToolHost()
        module = activate(FakeHeatmapApi(), host)
        host.fire_pane_closed("plot.main")
        assert module.pane is not None

    def test_deactivate_stops_the_bridge_and_unsubscribes(self) -> None:
        api = FakeHeatmapApi()
        module = activate(api, FakeToolHost())
        bridge = module.bridge
        assert bridge is not None
        module.deactivate()
        assert api.listener_count() == 0
        assert not bridge._timer.isActive()  # noqa: SLF001
        assert module.pane is None and module.bridge is None

    def test_deactivate_destroys_the_pane_and_the_bridge(self) -> None:
        module = activate(FakeHeatmapApi(), FakeToolHost())
        pane, bridge = module.pane, module.bridge
        assert pane is not None and bridge is not None
        module.deactivate()
        flush_deletes()
        assert sip.isdeleted(pane) and sip.isdeleted(bridge)

    def test_deactivate_closes_the_session_the_tool_opened(self) -> None:
        api = FakeHeatmapApi()
        module = activate(api, FakeToolHost())
        source_id = api.open_serial("COM3")
        module.deactivate()
        assert api.closed == [source_id]
        assert api.snapshot().source is None

    def test_deactivate_leaves_a_session_it_only_read(self) -> None:
        api = FakeHeatmapApi()
        source_id = api.open_serial("COM3")
        api.detach()
        api.seed(sources=[serial_info(source_id, "gps")])
        api.attach_serial(source_id)
        api.closed.clear()  # only what the module does from here on counts
        module = activate(api, FakeToolHost())
        module.deactivate()
        assert api.closed == []

    def test_a_failing_detach_is_reported_to_the_host(self) -> None:
        api = FakeHeatmapApi()
        module = activate(api, FakeToolHost())
        host = FakeToolHost()
        module.deactivate()
        module.activate(host)
        api.detach_error = RuntimeError("boom")
        module.deactivate()
        assert host.errors == [("断开热图数据源失败：boom", "")]
        assert module.pane is None  # teardown finished all the same

    def test_deactivate_is_idempotent(self) -> None:
        api = FakeHeatmapApi()
        module = activate(api, FakeToolHost())
        module.deactivate()
        module.deactivate()
        assert api.requests.count("detach") == 1

    def test_deactivate_without_activation_touches_nothing(self) -> None:
        api = FakeHeatmapApi()
        HeatmapToolModule(api).deactivate()
        assert api.requests == []

    def test_reactivation_gets_a_fresh_pane_and_bridge(self) -> None:
        api = FakeHeatmapApi()
        host = FakeToolHost()
        module = activate(api, host)
        first_pane, first_bridge = module.pane, module.bridge
        module.deactivate()
        host.panes.clear()
        module.activate(host)
        assert module.pane is not None and module.pane is not first_pane
        assert module.bridge is not None and module.bridge is not first_bridge
        assert api.listener_count() == 1
        assert module.bridge._timer.isActive()  # noqa: SLF001
