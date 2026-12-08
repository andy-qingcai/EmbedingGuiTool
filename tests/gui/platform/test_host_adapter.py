"""GUI tests for ToolHostAdapter against a real MainWindow shell."""

from __future__ import annotations

from pathlib import Path

import pytest

from egt.platform.application.registry import ToolRegistry
from egt.platform.application.settings import SettingsService
from egt.platform.presentation.main_window import MainWindow
from egt.shared.events import EventBus

from .fake_tool import FakeTool

pytestmark = pytest.mark.gui


@pytest.fixture()
def make_window(qtbot, tmp_path: Path):
    def _make(*tools: FakeTool, services: dict[str, object] | None = None) -> MainWindow:
        registry = ToolRegistry()
        for tool in tools:
            registry.register(tool)
        window = MainWindow(
            registry,
            SettingsService(),
            EventBus(),
            workspace_dir=tmp_path,
            services=services,
        )
        qtbot.addWidget(window)
        window.show()
        return window

    return _make


def make_tool(tool_id: str = "alpha") -> FakeTool:
    return FakeTool(tool_id)


class TestPaneLifecycle:
    def test_add_pane_returns_handle_with_pane_id(self, make_window) -> None:
        tool = make_tool("alpha")
        window = make_window(tool)
        window.activate_tool("alpha")
        assert tool.host is not None
        handle = tool.add_pane(tool.host, 9, pane_id="alpha.extra")
        assert handle.pane_id == "alpha.extra"
        assert window.pane_count() == 2  # activation pane + extra

    def test_duplicate_pane_id_raises_value_error(self, make_window) -> None:
        tool = make_tool("alpha")
        window = make_window(tool)
        window.activate_tool("alpha")
        assert tool.host is not None
        with pytest.raises(ValueError, match="alpha.pane0"):
            tool.add_pane(tool.host, 0)

    def test_duplicate_id_across_tools_is_rejected(self, make_window) -> None:
        t1, t2 = make_tool("alpha"), make_tool("beta")
        window = make_window(t1, t2)
        window.activate_tool("alpha")
        window.activate_tool("beta")
        assert t2.host is not None
        with pytest.raises(ValueError):
            t2.add_pane(t2.host, 0, pane_id="alpha.pane0")

    def test_remove_pane_unknown_is_key_error(self, make_window) -> None:
        tool = make_tool("alpha")
        window = make_window(tool)
        window.activate_tool("alpha")
        assert tool.host is not None
        with pytest.raises(KeyError):
            tool.host.remove_pane("alpha.ghost")

    def test_remove_pane_of_other_tool_is_key_error(self, make_window) -> None:
        t1, t2 = make_tool("alpha"), make_tool("beta")
        window = make_window(t1, t2)
        window.activate_tool("alpha")
        window.activate_tool("beta")
        assert t1.host is not None
        with pytest.raises(KeyError):
            t1.host.remove_pane("beta.pane0")

    def test_remove_own_pane_and_last_pane_semantics(self, make_window) -> None:
        tool = make_tool("alpha")
        tool.pane_count = 2
        window = make_window(tool)
        window.activate_tool("alpha")
        assert tool.host is not None
        tool.host.remove_pane("alpha.pane0")
        assert window.active_tools() == ("alpha",)
        tool.host.remove_pane("alpha.pane1")
        assert window.active_tools() == ()
        assert tool.deactivate_calls == 1

    def test_handle_close_behaves_like_user_close(self, make_window) -> None:
        tool = make_tool("alpha")
        window = make_window(tool)
        window.activate_tool("alpha")
        assert tool.host is not None
        handle = tool.add_pane(tool.host, 9, pane_id="alpha.extra")
        handle.close()
        assert not window.pane_exists("alpha.extra")
        assert "alpha.extra" in tool.pane_closed_events
        # the activation pane remains, so the tool stays active
        assert window.active_tools() == ("alpha",)

    def test_inactive_tool_cannot_add_panes(self, make_window) -> None:
        tool = make_tool("alpha")
        window = make_window(tool)
        window.activate_tool("alpha")
        stale_host = tool.host
        window.deactivate_tool("alpha")
        assert stale_host is not None
        with pytest.raises(RuntimeError, match="not active"):
            tool.add_pane(stale_host, 9, pane_id="alpha.late")


class TestQueriesAndServices:
    def test_focus_pane(self, make_window) -> None:
        tool = make_tool("alpha")
        window = make_window(tool)
        window.activate_tool("alpha")
        assert tool.host is not None
        assert tool.host.focus_pane("alpha.pane0") is True
        assert tool.host.focus_pane("alpha.ghost") is False

    def test_has_pane(self, make_window) -> None:
        t1, t2 = make_tool("alpha"), make_tool("beta")
        window = make_window(t1, t2)
        window.activate_tool("alpha")
        window.activate_tool("beta")
        assert t1.host is not None
        assert t1.host.has_pane("alpha.pane0")
        assert not t1.host.has_pane("beta.pane0")

    def test_tool_id_property(self, make_window) -> None:
        tool = make_tool("alpha")
        window = make_window(tool)
        window.activate_tool("alpha")
        assert tool.host is not None
        assert tool.host.tool_id == "alpha"

    def test_settings_event_bus_workspace(self, make_window, tmp_path: Path) -> None:
        tool = make_tool("alpha")
        window = make_window(tool)
        window.activate_tool("alpha")
        assert tool.host is not None
        assert tool.host.settings is window._settings
        assert tool.host.event_bus is window._event_bus
        assert tool.host.workspace_dir == tmp_path

    def test_get_service(self, make_window) -> None:
        tool = make_tool("alpha")
        marker = object()
        window = make_window(tool, services={"serial.studio": marker})
        window.activate_tool("alpha")
        assert tool.host is not None
        assert tool.host.get_service("serial.studio") is marker
        assert tool.host.get_service("unknown.key") is None


class TestMessaging:
    def test_show_status_message(self, make_window) -> None:
        tool = make_tool("alpha")
        window = make_window(tool)
        window.activate_tool("alpha")
        assert tool.host is not None
        tool.host.show_status_message("发送 3 字节")
        assert window.statusBar().currentMessage() == "发送 3 字节"

    def test_report_error(self, make_window) -> None:
        tool = make_tool("alpha")
        window = make_window(tool)
        window.activate_tool("alpha")
        assert tool.host is not None
        tool.host.report_error("打开端口失败", "Permission denied")
        assert "打开端口失败" in window.statusBar().currentMessage()
        assert "打开端口失败" in window.log_panel().text()
