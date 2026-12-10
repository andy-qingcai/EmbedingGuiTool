"""GUI tests for the shell: activation flow, panes, persistence, error containment."""

from __future__ import annotations

import logging
import threading
from pathlib import Path

import pytest
from PyQt6.QtWidgets import QLabel, QTabBar, QTabWidget

from egt.platform.application.registry import ToolRegistry
from egt.platform.application.settings import SettingsService
from egt.platform.presentation.api import PaneArea, PanePlacement, PaneSpec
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


def pane_tabs(window: MainWindow, pane_id: str) -> tuple[QTabWidget, int]:
    """The tab widget and index holding ``pane_id`` (the pane is a tab, not a dock)."""
    record = window._panes[pane_id]
    index = record.tabs.indexOf(record.widget)
    assert index >= 0, f"pane {pane_id!r} has no tab"
    return record.tabs, index


def tab_has_close_button(tabs: QTabWidget, index: int) -> bool:
    bar = tabs.tabBar()
    return any(
        bar.tabButton(index, side) is not None
        for side in (QTabBar.ButtonPosition.LeftSide, QTabBar.ButtonPosition.RightSide)
    )


def close_pane(window: MainWindow, pane_id: str) -> None:
    window._panes[pane_id].handle.close()


class TestShellBasics:
    def test_title_and_default_size(self, make_window) -> None:
        window = make_window()
        assert window.windowTitle() == "EGT 嵌入式工具箱"
        assert window.width() == DEFAULT_SIZE.width()
        assert window.height() == DEFAULT_SIZE.height()

    def test_central_workbench_and_status_bar(self, make_window, tmp_path) -> None:
        window = make_window()
        assert window.centralWidget().objectName() == "shell.root"
        assert window.findChild(QLabel, "shell.welcome.text") is not None
        assert window._activity_bar.width() == 52
        # No PaneArea.LEFT pane yet: the sidebar would only duplicate the bar.
        assert not window._sidebar.isVisible()
        label = window.findChild(type(window._workspace_label), "shell.workspace_label")
        assert label is not None
        assert label.text() == str(tmp_path)

    def test_unregistered_tool_raises_key_error(self, make_window) -> None:
        window = make_window()
        with pytest.raises(KeyError):
            window.activate_tool("ghost")
        with pytest.raises(KeyError):
            window.deactivate_tool("ghost")


class TestActivityBar:
    """The activity bar is the only tool list; the sidebar holds LEFT panes only."""

    def test_lists_registered_tools_sorted_by_name(self, make_window) -> None:
        beta = FakeTool("beta")
        alpha = FakeTool("alpha")
        window = make_window(beta, alpha)
        assert list(window._activity_buttons) == ["alpha", "beta"]
        assert window._activity_buttons["alpha"].toolTip().startswith("Alpha")
        assert window._activity_buttons["beta"].toolTip().startswith("Beta")

    def test_clicking_a_button_activates_the_tool(self, make_window) -> None:
        tool = FakeTool("alpha")
        window = make_window(tool)
        window._activity_buttons["alpha"].click()
        assert window.active_tools() == ("alpha",)
        assert window.pane_count() == 1

    def test_active_tool_is_highlighted(self, make_window) -> None:
        tool = FakeTool("alpha")
        window = make_window(tool)
        button = window._activity_buttons["alpha"]
        assert button.isChecked() is False
        window.activate_tool("alpha")
        assert button.isChecked() is True
        window.deactivate_tool("alpha")
        assert button.isChecked() is False

    def test_the_sidebar_appears_only_with_a_left_pane(self, make_window) -> None:
        window = make_window(FakeTool("side", area=PaneArea.LEFT))
        assert window._sidebar.objectName() == TOOLBOX_DOCK_ID
        assert window._sidebar.count() == 0
        assert not window._sidebar.isVisible()

        window.activate_tool("side")
        assert window._sidebar.count() == 1
        assert window._sidebar.isVisible()

        window.deactivate_tool("side")
        assert window._sidebar.count() == 0
        assert not window._sidebar.isVisible()


class TestActivationAndPanes:
    def test_activate_adds_a_sidebar_tab_with_spec_metadata(self, make_window) -> None:
        tool = FakeTool("alpha", "Alpha 工具")
        window = make_window(tool)
        window.activate_tool("alpha")
        tabs, index = pane_tabs(window, "alpha.pane0")
        assert tabs is window._sidebar
        assert tabs.tabText(index) == "Alpha 工具 面板 0"
        assert tab_has_close_button(tabs, index)

    def test_activation_is_idempotent(self, make_window) -> None:
        tool = FakeTool("alpha")
        window = make_window(tool)
        window.activate_tool("alpha")
        window.activate_tool("alpha")
        assert window.pane_count() == 1
        assert len(tool.activated_hosts) == 1

    def test_panes_in_the_same_area_share_tabs(self, make_window) -> None:
        window = make_window(FakeTool("beta"), FakeTool("alpha"))
        window.activate_tool("alpha")
        window.activate_tool("beta")
        assert window.pane_count() == 2
        assert window._panes["alpha.pane0"].tabs is window._sidebar
        assert window._panes["beta.pane0"].tabs is window._sidebar
        assert window._sidebar.count() == 2  # two panes, no tool-list tab

    def test_welcome_page_yields_to_editor_tabs(self, make_window) -> None:
        window = make_window(FakeTool("alpha", pane_count=1, area=PaneArea.TOP))
        assert window._editor_stack.currentWidget() is not window._editor_splitter
        window.activate_tool("alpha")
        assert window.pane_count() == 1
        assert window._editor_stack.currentWidget() is window._editor_splitter
        assert not window._welcome.isVisibleTo(window)

        window.deactivate_tool("alpha")
        assert window.pane_count() == 0
        assert window._editor_stack.currentWidget() is not window._editor_splitter
        assert window._welcome.isVisibleTo(window)

    def test_split_placement_gives_every_pane_its_own_visible_column(
        self, make_window, qtbot
    ) -> None:
        """Serial sessions ask for SPLIT: every port stays on screen side by side."""
        window = make_window(
            FakeTool("ports", pane_count=3, area=PaneArea.RIGHT, placement=PanePlacement.SPLIT)
        )
        window.activate_tool("ports")
        assert window.pane_count() == 3
        records = [window._panes[f"ports.pane{index}"] for index in range(3)]
        assert len({id(record.tabs) for record in records}) == 3  # one column each
        assert all(record.tabs.count() == 1 for record in records)
        assert all(record.tabs.isVisible() for record in records)
        assert window._secondary_splitter.isVisible()
        assert not window._primary_tabs.isVisible()  # only the split columns have tabs
        # The columns share the editor width instead of collapsing to zero.
        qtbot.waitUntil(lambda: all(column.width() > 100 for column in window._split_columns))
        middle = window._panes["ports.pane1"].tabs
        window._panes["ports.pane1"].handle.close()
        assert window.pane_count() == 2
        assert middle.count() == 0 and not middle.isVisible()  # emptied column hides
        assert window._panes["ports.pane0"].tabs.isVisible()
        assert window._panes["ports.pane2"].tabs.isVisible()

    def test_a_split_column_is_reused_after_its_pane_closes(self, make_window, qtbot) -> None:
        window = make_window(
            FakeTool("ports", pane_count=2, area=PaneArea.RIGHT, placement=PanePlacement.SPLIT)
        )
        window.activate_tool("ports")
        first = window._panes["ports.pane0"].tabs
        window._panes["ports.pane0"].handle.close()
        assert first.count() == 0
        host = window._hosts["ports"]
        host.add_pane(
            PaneSpec(
                widget=QLabel("again"),
                title="again",
                pane_id="ports.again",
                area=PaneArea.RIGHT,
                placement=PanePlacement.SPLIT,
            )
        )
        assert window._panes["ports.again"].tabs is first  # the empty column came back
        assert len(window._split_columns) == 2
        qtbot.waitUntil(lambda: first.isVisible() and first.width() > 100)

    def test_bottom_area_panes_share_the_panel_tabs(self, make_window) -> None:
        window = make_window(
            FakeTool("rows", pane_count=2, area=PaneArea.BOTTOM, placement=PanePlacement.SPLIT)
        )
        window.activate_tool("rows")
        assert window._bottom_tabs.count() == 3  # log + two panes
        assert window._bottom_panel.isVisible()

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
        qtbot.waitUntil(lambda: window._editor_stack.height() > 20, timeout=3000)
        qtbot.waitUntil(lambda: window._bottom_panel.height() > 0, timeout=3000)
        panel_height, editor_height = window._bottom_panel.height(), window._editor_stack.height()

        old_height = window.height()
        window.resize(window.width(), old_height + 400)
        qtbot.waitUntil(lambda: window.height() == old_height + 400, timeout=3000)
        qtbot.waitUntil(lambda: window._editor_stack.height() > editor_height + 300, timeout=3000)
        assert abs(window._bottom_panel.height() - panel_height) <= 2

    def test_the_sidebar_and_editor_share_the_width(self, make_window, qtbot) -> None:
        window = make_window(
            FakeTool("side", area=PaneArea.LEFT),
            FakeTool("wide", area=PaneArea.TOP),
        )
        window.activate_tool("side")
        window.activate_tool("wide")
        qtbot.waitUntil(lambda: window._primary_tabs.width() > 100, timeout=3000)
        assert window._activity_bar.width() == 52
        assert window._sidebar.width() >= 180
        assert window._editor_stack.width() > window._sidebar.width()

    def test_unclosable_pane_lacks_a_close_button(self, make_window) -> None:
        tool = FakeTool("alpha", closable=False, area=PaneArea.TOP)
        window = make_window(tool)
        window.activate_tool("alpha")
        tabs, index = pane_tabs(window, "alpha.pane0")
        assert not tab_has_close_button(tabs, index)

    def test_closing_last_pane_deactivates_tool_and_notifies(
        self, make_window, qtbot
    ) -> None:
        tool = FakeTool("alpha")
        window = make_window(tool)
        window.activate_tool("alpha")
        close_pane(window, "alpha.pane0")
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
        close_pane(window, "alpha.pane0")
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
        # removed from every tab group, not merely hidden
        assert not window.pane_exists("guilty.pane0")
        assert all(
            tabs.indexOf(record.widget) >= 0
            for record in window._panes.values()
            for tabs in (record.tabs,)
        )


class TestLayoutPersistence:
    def test_save_then_restore_roundtrip(self, make_window, qtbot) -> None:
        window = make_window(
            FakeTool("alpha", area=PaneArea.TOP),
            FakeTool("side", area=PaneArea.LEFT),
        )
        window.activate_tool("alpha")
        window.activate_tool("side")
        window._set_sidebar_visible(False)
        window._set_panel_visible(False)
        window.save_layout()
        assert isinstance(window._settings.get(KEY_GEOMETRY), str)
        assert isinstance(window._settings.get(KEY_STATE), str)

        window._set_sidebar_visible(True)
        window._set_panel_visible(True)
        window.restore_layout()
        qtbot.wait(50)  # let Qt settle the restored state
        assert not window._sidebar.isVisible()
        assert not window._bottom_panel.isVisible()
        assert window._editor_stack.currentWidget() is window._editor_splitter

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
        window._set_sidebar_visible(False)
        window._set_panel_visible(False)
        window.save_layout()
        window.reset_layout()
        assert window._settings.get(KEY_GEOMETRY) is None
        assert window.pane_count() == 1
        assert window._sidebar.isVisible()
        assert window._bottom_panel.isVisible()
        assert window._sidebar.width() > 0


class TestLogPanel:
    def test_log_panel_is_the_bottom_panel_tab(self, make_window) -> None:
        window = make_window()
        panel = window.log_panel()
        assert window._bottom_tabs.indexOf(panel) == 0
        assert window._bottom_tabs.tabText(0) == "日志"
        assert window._bottom_panel.isVisible()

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
        window._set_panel_visible(False)
        assert window._bottom_panel.isHidden()
        assert not window._log_action.isChecked()
        window._log_action.setChecked(True)
        assert not window._bottom_panel.isHidden()


class TestMenus:
    def test_builtin_tools_have_stable_switch_shortcuts(self, make_window) -> None:
        window = make_window(
            FakeTool("serial", "串口工具"),
            FakeTool("plot", "绘图工具"),
            FakeTool("socket", "网络调试"),
            FakeTool("firmware", "固件分析"),
            FakeTool("rtt", "RTT 终端"),
            FakeTool("hci", "HCI 日志"),
            FakeTool("autotest", "产测自动化"),
            FakeTool("acme", "第三方工具"),
        )
        for tool_id, sequence in {
            "serial": "Ctrl+1",
            "plot": "Ctrl+3",
            "socket": "Ctrl+6",
            "firmware": "Ctrl+7",
            "rtt": "Ctrl+8",
            "hci": "Ctrl+9",
            "autotest": "Ctrl+0",
        }.items():
            assert window._tool_actions[tool_id].shortcut().toString() == sequence
        assert window._tool_actions["acme"].shortcut().isEmpty()
        assert "Ctrl+3" in window._activity_buttons["plot"].toolTip()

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
