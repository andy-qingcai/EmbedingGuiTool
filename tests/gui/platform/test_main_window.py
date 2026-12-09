"""GUI tests for the shell: activation flow, panes, persistence, error containment."""

from __future__ import annotations

import logging
import threading
from pathlib import Path

import pytest
from PyQt6.QtCore import QPoint, Qt
from PyQt6.QtWidgets import QDockWidget, QLabel

from egt.platform.application.registry import ToolRegistry
from egt.platform.application.settings import SettingsService
from egt.platform.presentation.api import PaneArea, PanePlacement
from egt.platform.presentation.log_panel import LogPanel
from egt.platform.presentation.main_window import (
    KEY_GEOMETRY,
    KEY_STATE,
    TOOLBOX_DOCK_ID,
    MainWindow,
)
from egt.platform.presentation.shell import DEFAULT_SIZE
from egt.shared.events import EventBus

from .fake_tool import FakeTool

pytestmark = pytest.mark.gui


class FailingStore:
    """KeyValueStore double whose save always fails (simulates disk trouble)."""

    def __init__(self) -> None:
        self.load_calls = 0

    def load(self) -> dict[str, object]:
        self.load_calls += 1
        return {}

    def save(self, data: object) -> None:
        raise OSError("disk full")


@pytest.fixture()
def make_window(qtbot, tmp_path: Path):
    """Window factory: registers the given tools and shows the shell."""

    def _make(
        *tools: FakeTool,
        settings: SettingsService | None = None,
        services: dict[str, object] | None = None,
        show: bool = True,
    ) -> MainWindow:
        registry = ToolRegistry()
        for tool in tools:
            registry.register(tool)
        window = MainWindow(
            registry,
            settings or SettingsService(),
            EventBus(),
            workspace_dir=tmp_path,
            services=services,
        )
        qtbot.addWidget(window)
        if show:
            window.show()
        return window

    return _make


def dock_of(window: MainWindow, pane_id: str) -> QDockWidget:
    dock = window.findChild(QDockWidget, pane_id)
    assert dock is not None, f"dock {pane_id!r} not found"
    return dock


class TestShellBasics:
    def test_title_and_default_size(self, make_window) -> None:
        window = make_window()
        assert window.windowTitle() == "EGT 嵌入式工具箱"
        assert window.width() == DEFAULT_SIZE.width()
        assert window.height() == DEFAULT_SIZE.height()

    def test_central_placeholder_and_status_bar(self, make_window, tmp_path) -> None:
        window = make_window()
        assert window.centralWidget().objectName() == "shell.welcome"
        label = window.findChild(type(window._workspace_label), "shell.workspace_label")
        assert label is not None
        assert label.text() == str(tmp_path)

    def test_unregistered_tool_raises_key_error(self, make_window) -> None:
        window = make_window()
        with pytest.raises(KeyError):
            window.activate_tool("ghost")
        with pytest.raises(KeyError):
            window.deactivate_tool("ghost")


class TestToolbox:
    def test_lists_registered_tools_sorted_by_name(self, make_window) -> None:
        beta = FakeTool("beta")
        alpha = FakeTool("alpha")
        window = make_window(beta, alpha)
        listing = window._tool_list
        assert listing.count() == 2
        assert [listing.item(i).text() for i in range(2)] == ["Alpha", "Beta"]
        assert listing.item(0).data(0x0100) == "alpha"  # Qt.ItemDataRole.UserRole

    def test_clicking_item_activates_tool(self, make_window) -> None:
        tool = FakeTool("alpha")
        window = make_window(tool)
        item = window._toolbox_items["alpha"]
        window._tool_list.itemClicked.emit(item)
        assert window.active_tools() == ("alpha",)
        assert window.pane_count() == 1

    def test_active_tool_is_highlighted(self, make_window) -> None:
        tool = FakeTool("alpha")
        window = make_window(tool)
        item = window._toolbox_items["alpha"]
        assert item.font().bold() is False
        window.activate_tool("alpha")
        assert item.font().bold() is True
        window.deactivate_tool("alpha")
        assert item.font().bold() is False

    def test_toolbox_dock_is_not_closable(self, make_window) -> None:
        window = make_window()
        toolbox = window.findChild(QDockWidget, TOOLBOX_DOCK_ID)
        assert toolbox is not None
        features = toolbox.features()
        assert not features & QDockWidget.DockWidgetFeature.DockWidgetClosable


class TestActivationAndPanes:
    def test_activate_adds_dock_with_spec_metadata(self, make_window) -> None:
        tool = FakeTool("alpha", "Alpha 工具")
        window = make_window(tool)
        window.activate_tool("alpha")
        dock = dock_of(window, "alpha.pane0")
        assert dock.windowTitle() == "Alpha 工具 面板 0"
        assert window.dockWidgetArea(dock).name == "LeftDockWidgetArea"
        assert dock.features() & QDockWidget.DockWidgetFeature.DockWidgetClosable

    def test_activation_is_idempotent(self, make_window) -> None:
        tool = FakeTool("alpha")
        window = make_window(tool)
        window.activate_tool("alpha")
        window.activate_tool("alpha")
        assert window.pane_count() == 1
        assert len(tool.activated_hosts) == 1

    def test_second_pane_in_same_area_is_tabified(self, make_window) -> None:
        window = make_window(FakeTool("beta"), FakeTool("alpha"))
        window.activate_tool("alpha")
        window.activate_tool("beta")
        dock_a = dock_of(window, "alpha.pane0")
        dock_b = dock_of(window, "beta.pane0")
        assert window.pane_count() == 2
        assert dock_b in window.tabifiedDockWidgets(dock_a)

    def test_welcome_page_yields_to_tool_panes(self, make_window) -> None:
        """The welcome text hides while panes are docked (squeezed between them it
        would collapse into a one-character column); its zero-hint holder stays,
        because QMainWindow needs an expanding centre (see the test below)."""
        window = make_window(FakeTool("alpha"))
        holder = window.centralWidget()
        welcome = holder.findChild(QLabel, "shell.welcome.text")
        assert holder.objectName() == "shell.welcome"
        assert welcome is not None and welcome.isVisibleTo(window)

        window.activate_tool("alpha")
        assert window.pane_count() == 1
        assert not welcome.isVisibleTo(window)
        assert holder.isVisibleTo(window)  # the centre itself never hides

        window.deactivate_tool("alpha")
        assert window.pane_count() == 0
        assert welcome.isVisibleTo(window)

    def test_split_placement_keeps_every_pane_on_screen(self, make_window, qtbot) -> None:
        """A tool whose panes must be watched together (several serial ports) asks for SPLIT."""
        window = make_window(
            FakeTool("ports", pane_count=3, area=PaneArea.RIGHT, placement=PanePlacement.SPLIT)
        )
        window.activate_tool("ports")
        docks = [dock_of(window, f"ports.pane{index}") for index in range(3)]
        assert window.pane_count() == 3
        assert all(not window.tabifiedDockWidgets(dock) for dock in docks)  # nothing hidden

        def origin(dock: QDockWidget) -> tuple[int, int]:
            point = dock.mapTo(window, QPoint(0, 0))
            return point.x(), point.y()

        def laid_out() -> bool:
            return len({origin(dock)[0] for dock in docks}) == 3  # three distinct columns

        qtbot.waitUntil(laid_out, timeout=3000)
        xs = [origin(dock)[0] for dock in docks]
        assert xs == sorted(xs)  # creation order, left to right

    def test_split_in_a_horizontal_area_stacks_panes(self, make_window, qtbot) -> None:
        window = make_window(
            FakeTool("rows", pane_count=2, area=PaneArea.BOTTOM, placement=PanePlacement.SPLIT)
        )
        window.activate_tool("rows")
        docks = [dock_of(window, f"rows.pane{index}") for index in range(2)]
        assert all(not window.tabifiedDockWidgets(dock) for dock in docks)

        def tops() -> set[int]:
            return {dock.mapTo(window, QPoint(0, 0)).y() for dock in docks}

        qtbot.waitUntil(lambda: len(tops()) == 2, timeout=3000)  # one above the other

    def test_a_taller_window_gives_its_height_to_the_panes_not_to_the_log(
        self, make_window, qtbot
    ) -> None:
        """With the centre hidden Qt grew the log by the whole difference and the
        panes by nothing; the visible zero-hint centre is what fixes that."""
        # RIGHT-area panes fill their area's height (as the serial sessions do).
        window = make_window(
            FakeTool("ports", pane_count=2, area=PaneArea.RIGHT, placement=PanePlacement.SPLIT)
        )
        window.activate_tool("ports")
        docks = [dock_of(window, f"ports.pane{index}") for index in range(2)]
        log = window.findChild(LogPanel)
        qtbot.waitUntil(lambda: docks[0].height() > 20, timeout=3000)
        qtbot.waitUntil(lambda: log.height() > 0, timeout=3000)
        log_height, pane_height = log.height(), docks[0].height()

        old_height = window.height()
        window.resize(window.width(), old_height + 400)
        qtbot.waitUntil(lambda: window.height() == old_height + 400, timeout=3000)
        qtbot.waitUntil(lambda: docks[0].height() > pane_height + 300, timeout=3000)

        assert abs(log.height() - log_height) <= 2  # kept its height

    def test_the_centre_claims_no_width_from_the_panes(self, make_window, qtbot) -> None:
        window = make_window(FakeTool("wide", pane_count=1))
        window.activate_tool("wide")
        qtbot.waitUntil(lambda: dock_of(window, "wide.pane0").width() > 100, timeout=3000)
        assert window.centralWidget().width() <= 1  # a one-pixel spacer, not a blank strip

    def test_unclosable_pane_lacks_close_feature(self, make_window) -> None:
        tool = FakeTool("alpha", closable=False)
        window = make_window(tool)
        window.activate_tool("alpha")
        dock = dock_of(window, "alpha.pane0")
        assert not dock.features() & QDockWidget.DockWidgetFeature.DockWidgetClosable

    def test_closing_last_pane_deactivates_tool_and_notifies(
        self, make_window, qtbot
    ) -> None:
        tool = FakeTool("alpha")
        window = make_window(tool)
        window.activate_tool("alpha")
        dock = dock_of(window, "alpha.pane0")
        dock.close()
        qtbot.waitUntil(lambda: not window.pane_exists("alpha.pane0"))
        assert window.pane_count() == 0
        assert window.active_tools() == ()
        assert tool.deactivate_calls == 1
        assert tool.pane_closed_events == ["alpha.pane0"]

    def test_deactivate_tool_removes_all_panes(self, make_window) -> None:
        tool = FakeTool("alpha", pane_count=2)
        window = make_window(tool)
        window.activate_tool("alpha")
        assert window.pane_count() == 2
        window.deactivate_tool("alpha")
        assert window.pane_count() == 0
        assert tool.deactivate_calls == 1
        assert tool.pane_closed_events == ["alpha.pane0", "alpha.pane1"]

    def test_shutdown_tools_deactivates_everything(self, make_window) -> None:
        t1, t2 = FakeTool("alpha"), FakeTool("beta")
        window = make_window(t1, t2)
        window.activate_tool("alpha")
        window.activate_tool("beta")
        window.shutdown_tools()
        assert window.active_tools() == ()
        assert window.pane_count() == 0
        assert t1.deactivate_calls == 1 and t2.deactivate_calls == 1

    def test_shutdown_is_idempotent(self, make_window) -> None:
        tool = FakeTool("alpha")
        window = make_window(tool)
        window.activate_tool("alpha")
        window.shutdown_tools()
        window.shutdown_tools()
        assert tool.deactivate_calls == 1

    def test_tool_with_zero_panes_is_rejected_and_reported(self, make_window) -> None:
        # A pane_count of 0 means activate() adds nothing: a shell defect report.
        tool = FakeTool("empty", pane_count=0)
        window = make_window(tool)
        window.activate_tool("empty")
        assert window.active_tools() == ()
        assert "empty" in window.statusBar().currentMessage()

    def test_close_event_saves_layout_and_shuts_down(self, make_window) -> None:
        tool = FakeTool("alpha")
        window = make_window(tool)
        window.activate_tool("alpha")
        window.close()
        assert window._settings.get(KEY_GEOMETRY)
        assert tool.deactivate_calls == 1


class TestHostContract:
    def test_duplicate_pane_id_raises_value_error(self, make_window) -> None:
        tool = FakeTool("alpha")
        window = make_window(tool)
        window.activate_tool("alpha")
        host = tool.host
        assert host is not None
        with pytest.raises(ValueError, match="alpha.pane0"):
            tool.add_pane(host, 0)  # same generated pane id as the activation pane

    def test_remove_unknown_pane_raises_key_error(self, make_window) -> None:
        tool = FakeTool("alpha")
        window = make_window(tool)
        window.activate_tool("alpha")
        assert tool.host is not None
        with pytest.raises(KeyError):
            tool.host.remove_pane("alpha.unknown")

    def test_remove_foreign_pane_raises_key_error(self, make_window) -> None:
        t1, t2 = FakeTool("alpha"), FakeTool("beta")
        window = make_window(t1, t2)
        window.activate_tool("alpha")
        window.activate_tool("beta")
        assert t1.host is not None
        with pytest.raises(KeyError):
            t1.host.remove_pane("beta.pane0")

    def test_remove_pane_closes_and_notifies(self, make_window) -> None:
        tool = FakeTool("alpha", pane_count=2)
        window = make_window(tool)
        window.activate_tool("alpha")
        assert tool.host is not None
        tool.host.remove_pane("alpha.pane0")
        assert tool.pane_closed_events == ["alpha.pane0"]
        assert tool.deactivate_calls == 0  # one pane left: still active
        tool.host.remove_pane("alpha.pane1")
        assert tool.deactivate_calls == 1  # last pane closed

    def test_focus_pane_exists_or_not(self, make_window) -> None:
        tool = FakeTool("alpha")
        window = make_window(tool)
        window.activate_tool("alpha")
        assert tool.host is not None
        assert tool.host.focus_pane("alpha.pane0") is True
        assert tool.host.focus_pane("alpha.unknown") is False

    def test_has_pane_only_for_owned_panes(self, make_window) -> None:
        t1, t2 = FakeTool("alpha"), FakeTool("beta")
        window = make_window(t1, t2)
        window.activate_tool("alpha")
        window.activate_tool("beta")
        assert t1.host is not None and t2.host is not None
        assert t1.host.has_pane("alpha.pane0")
        assert not t1.host.has_pane("beta.pane0")
        assert not t1.host.has_pane("missing")

    def test_on_pane_closed_unsubscribe(self, make_window) -> None:
        tool = FakeTool("alpha")
        window = make_window(tool)
        window.activate_tool("alpha")
        assert tool.host is not None
        seen: list[str] = []
        unsubscribe = tool.host.on_pane_closed(seen.append)
        unsubscribe()
        dock = dock_of(window, "alpha.pane0")
        dock.close()
        assert seen == []

    def test_get_service_lookup(self, make_window) -> None:
        tool = FakeTool("alpha")
        marker = object()
        window = make_window(tool, services={"alpha.service": marker})
        window.activate_tool("alpha")
        assert tool.host is not None
        assert tool.host.get_service("alpha.service") is marker
        assert tool.host.get_service("missing") is None

    def test_status_message_surfaces_on_window(self, make_window) -> None:
        tool = FakeTool("alpha")
        window = make_window(tool)
        window.activate_tool("alpha")
        assert tool.host is not None
        tool.host.show_status_message("已连接 COM3", 2000)
        assert window.statusBar().currentMessage() == "已连接 COM3"

    def test_host_report_error_reaches_log_and_status(self, make_window) -> None:
        tool = FakeTool("alpha")
        window = make_window(tool)
        window.activate_tool("alpha")
        assert tool.host is not None
        tool.host.report_error("缓冲区溢出", "细节")
        assert "缓冲区溢出" in window.log_panel().text()
        assert "缓冲区溢出" in window.statusBar().currentMessage()


class TestErrorContainment:
    def test_raising_activate_does_not_crash_the_shell(self, make_window) -> None:
        tool = FakeTool("crashy", activate_error=RuntimeError("boom"))
        window = make_window(tool)
        window.activate_tool("crashy")  # must not raise
        assert window.active_tools() == ()
        assert "crashy" in window.statusBar().currentMessage()
        assert "boom" in window.log_panel().text()

    def test_raising_deactivate_is_contained(self, make_window) -> None:
        tool = FakeTool("alpha", deactivate_error=RuntimeError("cannot stop"))
        window = make_window(tool)
        window.activate_tool("alpha")
        window.deactivate_tool("alpha")  # must not raise
        assert window.active_tools() == ()
        assert "cannot stop" in window.log_panel().text()

    def test_raising_activate_after_adding_a_pane_leaves_no_orphans(
        self, make_window, qtbot
    ) -> None:
        """A plugin that docks a pane and then fails must not leave it behind forever."""

        class AddThenFail(FakeTool):
            def activate(self, host) -> None:
                host.on_pane_closed(self.pane_closed_events.append)
                self.add_pane(host, 0)
                raise RuntimeError("boom after pane")

        tool = AddThenFail("guilty")
        window = make_window(tool)
        window.activate_tool("guilty")  # must not raise

        assert "guilty" not in window.active_tools()
        assert window.pane_count() == 0
        assert tool.pane_closed_events == ["guilty.pane0"]
        assert "boom after pane" in window.log_panel().text()
        # the dock is destroyed (deleteLater), not merely hidden
        qtbot.waitUntil(
            lambda: window.findChild(QDockWidget, "guilty.pane0") is None, timeout=2000
        )


class TestLayoutPersistence:
    def test_save_then_restore_roundtrip(self, make_window, qtbot) -> None:
        tool = FakeTool("alpha")
        window = make_window(tool)
        window.activate_tool("alpha")
        log = window.log_panel()
        # simulate the user dragging the log panel to the right dock area
        window.addDockWidget(Qt.DockWidgetArea.RightDockWidgetArea, log)
        window.save_layout()
        assert isinstance(window._settings.get(KEY_GEOMETRY), str)
        assert isinstance(window._settings.get(KEY_STATE), str)

        # scramble the current arrangement, then restore the saved one
        window.addDockWidget(Qt.DockWidgetArea.BottomDockWidgetArea, log)
        window.resize(500, 400)
        window.restore_layout()
        qtbot.wait(50)  # let Qt settle the restored state
        # Geometry is clamped to the (tiny) offscreen screen, so the dock
        # arrangement is the deterministic roundtrip assertion here.
        assert window.dockWidgetArea(log).name == "RightDockWidgetArea"

    def test_restore_tolerates_missing_and_corrupt_data(self, make_window) -> None:
        window = make_window()
        window.restore_layout()  # nothing stored: no-op, no raise
        window._settings.set(KEY_GEOMETRY, "!!!not base64###")
        window._settings.set(KEY_STATE, 12345)  # wrong type is skipped
        window.restore_layout()  # still no raise

    def test_save_failure_is_reported_not_raised(self, make_window, tmp_path) -> None:
        settings = SettingsService(store=FailingStore())
        tool = FakeTool("alpha")
        window = make_window(tool, settings=settings)
        window.activate_tool("alpha")
        window.save_layout()
        assert "无法保存布局" in window.statusBar().currentMessage()
        assert "disk full" in window.log_panel().text()

    def test_reset_layout_clears_keys_and_re_docks(self, make_window) -> None:
        tool = FakeTool("alpha")
        window = make_window(tool)
        window.activate_tool("alpha")
        window.save_layout()
        window.reset_layout()
        assert window._settings.get(KEY_GEOMETRY) is None
        assert window.pane_count() == 1
        dock = dock_of(window, "alpha.pane0")
        assert window.dockWidgetArea(dock).name == "LeftDockWidgetArea"


class TestLogPanel:
    def test_log_panel_docked_at_bottom_and_closable(self, make_window) -> None:
        window = make_window()
        panel = window.log_panel()
        assert window.dockWidgetArea(panel).name == "BottomDockWidgetArea"
        assert panel.features() & QDockWidget.DockWidgetFeature.DockWidgetClosable

    def test_report_error_appears_in_log_panel(self, make_window) -> None:
        window = make_window()
        window.report_error("探测器失联", "timeout")
        assert "探测器失联" in window.log_panel().text()

    def test_cross_thread_logging_arrives_in_panel(self, make_window, qtbot) -> None:
        window = make_window()

        def worker() -> None:
            logging.getLogger("egt.test.worker").warning("来自工作线程的消息")

        thread = threading.Thread(target=worker)
        thread.start()
        qtbot.waitUntil(lambda: "来自工作线程的消息" in window.log_panel().text())
        thread.join()

    def test_debug_toggle_raises_level(self, make_window) -> None:
        window = make_window()
        action = window._debug_action
        assert action.isCheckable()
        action.setChecked(True)
        assert logging.getLogger("egt").level == logging.DEBUG
        action.setChecked(False)
        assert logging.getLogger("egt").level == logging.INFO

    def test_log_panel_reopen_from_menu(self, make_window) -> None:
        window = make_window()
        panel = window.log_panel()
        panel.close()
        assert panel.isHidden()
        assert not window._log_action.isChecked()  # menu state follows the dock
        window._log_action.setChecked(True)
        assert not panel.isHidden()


class TestMenus:
    def test_builtin_tools_have_stable_switch_shortcuts(self, make_window) -> None:
        window = make_window(
            FakeTool("serial", "串口工具"),
            FakeTool("plot", "绘图工具"),
            FakeTool("socket", "网络调试"),
            FakeTool("firmware", "固件分析"),
            FakeTool("rtt", "RTT 终端"),
            FakeTool("hci", "HCI 日志"),
            FakeTool("acme", "第三方工具"),
        )
        for tool_id, sequence in {
            "serial": "Ctrl+1",
            "plot": "Ctrl+3",
            "socket": "Ctrl+6",
            "firmware": "Ctrl+7",
            "rtt": "Ctrl+8",
            "hci": "Ctrl+9",
        }.items():
            assert window._tool_actions[tool_id].shortcut().toString() == sequence
        assert window._tool_actions["acme"].shortcut().isEmpty()
        assert "Ctrl+3" in window._toolbox_items["plot"].toolTip()

    def test_menus_and_actions_exist(self, make_window) -> None:
        tool = FakeTool("alpha", "Alpha 工具")
        window = make_window(tool)
        menubar = window.menuBar()
        titles = [action.text() for action in menubar.actions()]
        assert titles == ["工具", "视图", "帮助"]
        # every registered tool has an action in the 工具 menu
        assert "alpha" in window._tool_actions
        view_texts = [
            a.text()
            for menu in menubar.actions()
            if menu.text() == "视图"
            for a in menu.menu().actions()
        ]
        assert "重置布局" in view_texts
        assert "显示日志面板" in view_texts
        assert "调试日志" in view_texts
        help_texts = [
            a.text()
            for menu in menubar.actions()
            if menu.text() == "帮助"
            for a in menu.menu().actions()
        ]
        assert "关于" in help_texts

    def test_tool_menu_action_activates_tool(self, make_window) -> None:
        tool = FakeTool("alpha")
        window = make_window(tool)
        window._tool_actions["alpha"].trigger()
        assert window.active_tools() == ("alpha",)
