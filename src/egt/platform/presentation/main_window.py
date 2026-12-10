"""The workbench shell: a VS Code-like activity bar, sidebar, editors and panel.

The shell is tool-agnostic and zero-trust: tool code runs inside try/except
boundaries, its widgets become property of the shell, and every pane is a tab
keyed by a stable ``pane_id`` (``<tool_id>.<name>``).

Layout:

* activity bar (fixed, left) - one button per registered tool;
* sidebar (resizable, collapsible) - only ``PaneArea.LEFT`` panes; hidden when
  there is none (the activity bar is the single tool launcher);
* editor area - one primary tab group plus one column per
  ``PanePlacement.SPLIT`` pane. Every SPLIT pane therefore stays on screen
  beside the others (serial sessions side by side); ``PanePlacement.TAB``
  panes share the primary group. With no editor tabs the welcome page is shown;
* bottom panel (resizable, collapsible) - the log plus ``PaneArea.BOTTOM``
  panes;
* status bar - workspace and transient errors.
"""

from __future__ import annotations

import json
import logging
from collections.abc import Callable, Mapping
from dataclasses import dataclass
from pathlib import Path
from typing import Any

from PyQt6.QtCore import QByteArray, QSize, Qt
from PyQt6.QtGui import (
    QAction,
    QActionGroup,
    QColor,
    QFont,
    QGuiApplication,
    QIcon,
    QKeySequence,
    QPainter,
    QPixmap,
)
from PyQt6.QtWidgets import (
    QApplication,
    QFrame,
    QHBoxLayout,
    QLabel,
    QMainWindow,
    QMessageBox,
    QSplitter,
    QStackedWidget,
    QTabBar,
    QTabWidget,
    QToolButton,
    QVBoxLayout,
    QWidget,
)

from egt.platform.application.activator import ToolActivator
from egt.platform.application.registry import ToolRegistry
from egt.platform.application.settings import SettingsError, SettingsService
from egt.platform.presentation.api import PaneArea, PaneHandle, PanePlacement, PaneSpec
from egt.platform.presentation.host_adapter import ToolHostAdapter
from egt.platform.presentation.log_panel import LogPanel
from egt.platform.presentation.theme import (
    SETTING_THEME,
    Theme,
    apply_theme_to_widget,
    theme_from_setting,
    theme_setting_value,
)
from egt.shared.events import EventBus

WINDOW_TITLE = "EGT 嵌入式工具箱"
DEFAULT_SIZE = QSize(1360, 860)
#: Sidebar and bottom panel defaults; both are user-resizable.
DEFAULT_SIDEBAR_WIDTH = 260
DEFAULT_PANEL_HEIGHT = 190
ACTIVITY_WIDTH = 52

KEY_GEOMETRY = "shell.geometry"
KEY_STATE = "shell.state"

#: Object names kept for tests/tools that address the shell's parts.
TOOLBOX_DOCK_ID = "shell.toolbox"
STATUS_TIMEOUT_MS = 5000

#: Stable switch shortcuts for the built-in tools (Ctrl+1..9).
TOOL_SHORTCUTS = {
    "serial": "Ctrl+1",
    "ppk2": "Ctrl+2",
    "plot": "Ctrl+3",
    "heatmap": "Ctrl+4",
    "crc": "Ctrl+5",
    "socket": "Ctrl+6",
    "firmware": "Ctrl+7",
    "rtt": "Ctrl+8",
    "hci": "Ctrl+9",
    "autotest": "Ctrl+0",
}

#: One or two readable glyphs for the activity rail (icons are style-dependent;
#: a glyph stays legible in both themes and in the frozen app).
_ACTIVITY_GLYPHS = {
    "serial": "串",
    "ppk2": "功",
    "plot": "绘",
    "heatmap": "热",
    "crc": "CRC",
    "socket": "网",
    "firmware": "固",
    "rtt": "RTT",
    "hci": "HCI",
    "autotest": "测",
}

_ACTIVITY_COLORS = {
    "serial": "#1a7f37",
    "ppk2": "#0969da",
    "plot": "#8250df",
    "heatmap": "#bf3989",
    "crc": "#6e7781",
    "socket": "#cf222e",
    "firmware": "#9a6700",
    "rtt": "#3192aa",
    "hci": "#bf8700",
    "autotest": "#bc4c00",
}

_LOG = logging.getLogger(__name__)

_SIDEBAR = "sidebar"
_PRIMARY = "primary"
_SECONDARY = "secondary"
_BOTTOM = "bottom"


class DockPaneHandle:
    """Concrete :class:`egt.platform.presentation.api.PaneHandle` for one pane."""

    def __init__(self, pane_id: str, closer: Callable[[str], None]) -> None:
        self._pane_id = pane_id
        self._closer = closer

    @property
    def pane_id(self) -> str:
        return self._pane_id

    def close(self) -> None:
        """Close the pane exactly like a user click on its tab close button would."""
        self._closer(self._pane_id)


@dataclass(slots=True)
class _PaneRecord:
    """Everything the shell knows about one live pane."""

    pane_id: str
    tool_id: str
    spec: PaneSpec
    widget: QWidget
    tabs: QTabWidget
    location: str
    handle: DockPaneHandle


def _activity_icon(tool_id: str, glyph: str) -> QIcon:
    """A small rounded badge: readable in both themes and independent of style."""
    pixmap = QPixmap(28, 28)
    pixmap.fill(Qt.GlobalColor.transparent)
    painter = QPainter(pixmap)
    try:
        painter.setRenderHint(QPainter.RenderHint.Antialiasing)
        painter.setPen(Qt.PenStyle.NoPen)
        painter.setBrush(QColor(_ACTIVITY_COLORS.get(tool_id, "#6e7781")))
        painter.drawRoundedRect(0, 0, 28, 28, 8, 8)
        painter.setPen(QColor("#ffffff"))
        font = QFont()
        font.setBold(True)
        font.setPixelSize(9 if len(glyph) > 2 else 12)
        painter.setFont(font)
        painter.drawText(pixmap.rect(), Qt.AlignmentFlag.AlignCenter, glyph)
    finally:
        painter.end()
    return QIcon(pixmap)


class _EditorTabs(QTabWidget):
    """A tab group that may shrink below its pages' own minimum widths.

    QTabWidget's default minimum is the widest page, so one wide plot/PPK2 pane
    would keep the whole window off a 1280 px screen even while another tab is
    on show. The splitter enforces a small floor; pages clip instead.
    """

    def minimumSizeHint(self) -> QSize:  # noqa: N802 - Qt naming
        return QSize(180, 120)


class MainWindow(QMainWindow):
    """VS Code-like platform main window."""

    def __init__(
        self,
        registry: ToolRegistry,
        settings: SettingsService,
        event_bus: EventBus,
        *,
        workspace_dir: Path,
        services: Mapping[str, object] | None = None,
        parent: QWidget | None = None,
    ) -> None:
        super().__init__(parent)
        self._registry = registry
        self._settings = settings
        self._event_bus = event_bus
        self._workspace_dir = Path(workspace_dir)
        self._services: dict[str, object] = dict(services or {})
        # Reading the setting is safe; only a user switch ever writes it.
        self._theme = theme_from_setting(self._settings.get(SETTING_THEME))

        self._panes: dict[str, _PaneRecord] = {}
        self._hosts: dict[str, ToolHostAdapter] = {}
        self._activity_buttons: dict[str, QToolButton] = {}
        self._sidebar_visible = True
        self._panel_visible = True

        self._activator = ToolActivator(
            on_activate=self._activate_module,
            on_deactivate=self._deactivate_module,
            on_error=self._on_tool_error,
        )

        self.setWindowTitle(WINDOW_TITLE)
        self.resize(DEFAULT_SIZE)
        self._build_central()
        self._build_menus()
        self._build_status_bar()
        self._watch_system_theme()
        self._apply_theme(self._theme)
        self._refresh_toolbox()

    # ------------------------------------------------------------------ UI

    def _build_central(self) -> None:
        root = QWidget()
        root.setObjectName("shell.root")
        layout = QHBoxLayout(root)
        layout.setContentsMargins(0, 0, 0, 0)
        layout.setSpacing(0)

        self._activity_bar = self._build_activity_bar()
        layout.addWidget(self._activity_bar)

        self._sidebar = self._build_sidebar()
        self._editor_stack = self._build_editor_area()
        self._bottom_panel = self._build_bottom_panel()

        self._right_splitter = QSplitter(Qt.Orientation.Vertical)
        self._right_splitter.setObjectName("shell.right_splitter")
        self._right_splitter.setChildrenCollapsible(False)
        self._right_splitter.addWidget(self._editor_stack)
        self._right_splitter.addWidget(self._bottom_panel)
        self._right_splitter.setStretchFactor(0, 1)
        self._right_splitter.setStretchFactor(1, 0)

        self._workspace_splitter = QSplitter(Qt.Orientation.Horizontal)
        self._workspace_splitter.setObjectName("shell.workspace_splitter")
        self._workspace_splitter.setChildrenCollapsible(False)
        self._workspace_splitter.addWidget(self._sidebar)
        self._workspace_splitter.addWidget(self._right_splitter)
        self._workspace_splitter.setStretchFactor(0, 0)
        self._workspace_splitter.setStretchFactor(1, 1)
        layout.addWidget(self._workspace_splitter, 1)

        self.setCentralWidget(root)
        self._workspace_splitter.setSizes([DEFAULT_SIDEBAR_WIDTH, 1000])
        self._right_splitter.setSizes([650, DEFAULT_PANEL_HEIGHT])

    def _build_activity_bar(self) -> QWidget:
        bar = QFrame()
        bar.setObjectName("shell.activity_bar")
        bar.setFixedWidth(ACTIVITY_WIDTH)
        column = QVBoxLayout(bar)
        column.setContentsMargins(6, 8, 6, 8)
        column.setSpacing(4)

        for module in self._registry.all():
            descriptor = module.descriptor
            button = QToolButton()
            button.setObjectName(f"shell.activity.{descriptor.id}")
            glyph = _ACTIVITY_GLYPHS.get(descriptor.id, descriptor.name[:2])
            button.setIcon(_activity_icon(descriptor.id, glyph))
            button.setIconSize(QSize(28, 28))
            button.setToolTip(
                f"{descriptor.name}（{descriptor.id} {descriptor.version}）"
                + (
                    f" · {TOOL_SHORTCUTS[descriptor.id]}"
                    if descriptor.id in TOOL_SHORTCUTS
                    else ""
                )
            )
            button.setCheckable(True)
            button.setAutoRaise(True)
            button.setFixedSize(38, 38)
            button.setCursor(Qt.CursorShape.PointingHandCursor)
            button.clicked.connect(
                lambda _checked=False, tid=descriptor.id: self._on_activity_clicked(tid)
            )
            column.addWidget(button)
            self._activity_buttons[descriptor.id] = button

        column.addStretch(1)
        return bar

    def _build_sidebar(self) -> QTabWidget:
        """The primary sidebar: only PaneArea.LEFT panes, not a second tool list."""
        tabs = QTabWidget()
        tabs.setObjectName(TOOLBOX_DOCK_ID)
        tabs.setDocumentMode(True)
        tabs.setTabsClosable(False)
        tabs.setMovable(False)
        tabs.setElideMode(Qt.TextElideMode.ElideRight)
        tabs.setMinimumWidth(180)
        tabs.hide()  # no LEFT pane yet
        return tabs

    @staticmethod
    def _install_tab_close_button(
        tabs: QTabWidget, index: int, on_close: Callable[[], None], tip: str = "关闭"
    ) -> None:
        """A small themed × instead of the platform's red title-bar close icon."""
        button = QToolButton(tabs)
        button.setObjectName("tabCloseButton")
        button.setText("×")
        button.setToolTip(tip)
        button.setAutoRaise(True)
        button.setFixedSize(16, 16)
        button.setCursor(Qt.CursorShape.PointingHandCursor)
        button.clicked.connect(lambda _checked=False: on_close())
        tabs.tabBar().setTabButton(index, QTabBar.ButtonPosition.RightSide, button)

    def _build_editor_area(self) -> QStackedWidget:
        stack = QStackedWidget()
        stack.setObjectName("shell.editor_stack")

        welcome = QWidget()
        welcome.setObjectName("shell.welcome")
        welcome_layout = QVBoxLayout(welcome)
        welcome_layout.setContentsMargins(32, 32, 32, 32)
        text = QLabel(
            "<h2>EGT 嵌入式工具箱</h2>"
            "<p>从左侧活动栏选择一个工具，或按 Ctrl+1…9 快速打开。</p>"
            "<p>工具页签在中间打开；串口会话可以并排比较，日志在底部面板。</p>"
        )
        text.setObjectName("shell.welcome.text")
        text.setAlignment(Qt.AlignmentFlag.AlignCenter)
        text.setWordWrap(True)
        welcome_layout.addStretch(1)
        welcome_layout.addWidget(text)
        welcome_layout.addStretch(1)
        self._welcome = text

        self._primary_tabs = self._new_editor_tabs("shell.editor_tabs")
        # SPLIT panes each get their own column of the secondary splitter, so
        # every one of them stays on screen (the contract of PanePlacement.SPLIT).
        self._split_columns: list[QTabWidget] = []
        self._secondary_splitter = QSplitter(Qt.Orientation.Horizontal)
        self._secondary_splitter.setObjectName("shell.editor_splitter_secondary")
        self._secondary_splitter.setChildrenCollapsible(False)
        self._secondary_splitter.hide()
        self._secondary_tabs = self._new_split_column()  # first column, reused first

        self._editor_splitter = QSplitter(Qt.Orientation.Horizontal)
        self._editor_splitter.setObjectName("shell.editor_splitter")
        self._editor_splitter.setChildrenCollapsible(False)
        self._editor_splitter.addWidget(self._primary_tabs)
        self._editor_splitter.addWidget(self._secondary_splitter)
        self._editor_splitter.setStretchFactor(0, 1)
        self._editor_splitter.setStretchFactor(1, 1)

        stack.addWidget(welcome)
        stack.addWidget(self._editor_splitter)
        stack.setCurrentWidget(welcome)
        return stack

    def _new_split_column(self) -> QTabWidget:
        tabs = self._new_editor_tabs("shell.editor_tabs_secondary")
        tabs.hide()
        self._secondary_splitter.addWidget(tabs)
        self._split_columns.append(tabs)
        return tabs

    def _allocate_split_column(self) -> tuple[QTabWidget, bool]:
        """An empty column if one exists, else a new one; ``created`` is for sizing."""
        for column in self._split_columns:
            if column.count() == 0:
                return column, False
        return self._new_split_column(), True

    def _equalize_split_columns(self) -> None:
        # One entry per splitter child: empty (hidden) columns must not steal a
        # share from the active ones, and the list length must match them all.
        self._secondary_splitter.setSizes(
            [1 if column.count() > 0 else 0 for column in self._split_columns]
        )

    def _new_editor_tabs(self, object_name: str) -> QTabWidget:
        tabs = _EditorTabs()
        tabs.setObjectName(object_name)
        tabs.setDocumentMode(True)
        tabs.setTabsClosable(False)
        tabs.setMovable(True)
        tabs.setElideMode(Qt.TextElideMode.ElideRight)
        tabs.setUsesScrollButtons(True)
        return tabs

    def _build_bottom_panel(self) -> QWidget:
        panel = QWidget()
        panel.setObjectName("shell.bottom_panel")
        layout = QVBoxLayout(panel)
        layout.setContentsMargins(0, 0, 0, 0)
        layout.setSpacing(0)

        self._bottom_tabs = QTabWidget()
        self._bottom_tabs.setObjectName("shell.panel_tabs")
        self._bottom_tabs.setDocumentMode(True)
        self._bottom_tabs.setTabsClosable(False)
        self._bottom_tabs.setElideMode(Qt.TextElideMode.ElideRight)

        self._log_panel = LogPanel()
        self._log_panel.attach()  # root logger: every context's records flow in
        self._log_panel.set_log_level(logging.INFO)
        self._bottom_tabs.addTab(self._log_panel, "日志")
        self._install_tab_close_button(
            self._bottom_tabs, 0, lambda: self._set_panel_visible(False), "关闭日志面板"
        )
        layout.addWidget(self._bottom_tabs)
        return panel

    def _build_menus(self) -> None:
        tools_menu = self.menuBar().addMenu("工具")
        self._tool_actions: dict[str, QAction] = {}
        for module in self._registry.all():
            descriptor = module.descriptor
            action = QAction(descriptor.name, self)
            sequence = TOOL_SHORTCUTS.get(descriptor.id)
            if sequence:
                action.setShortcut(QKeySequence(sequence))
            action.setStatusTip(f"激活 {descriptor.name}（{descriptor.id}）")
            action.triggered.connect(
                lambda _checked, tid=descriptor.id: self._on_activity_clicked(tid)
            )
            tools_menu.addAction(action)
            self._tool_actions[descriptor.id] = action

        view_menu = self.menuBar().addMenu("视图")
        reset_action = QAction("重置布局", self)
        reset_action.triggered.connect(lambda _checked: self.reset_layout())
        view_menu.addAction(reset_action)

        self._sidebar_action = QAction("显示侧栏", self)
        self._sidebar_action.setCheckable(True)
        self._sidebar_action.setChecked(True)
        self._sidebar_action.toggled.connect(self._set_sidebar_visible)
        view_menu.addAction(self._sidebar_action)

        self._log_action = QAction("显示日志面板", self)
        self._log_action.setCheckable(True)
        self._log_action.setChecked(True)
        self._log_action.toggled.connect(self._set_panel_visible)
        view_menu.addAction(self._log_action)

        self._theme_menu = view_menu.addMenu("主题")
        self._theme_menu.setObjectName("shell.theme_menu")
        self._theme_group = QActionGroup(self)
        self._theme_group.setExclusive(True)
        self._theme_actions: dict[Theme, QAction] = {}
        for theme, label in (
            (Theme.LIGHT, "浅色"),
            (Theme.DARK, "深色"),
            (Theme.SYSTEM, "跟随系统"),
        ):
            action = QAction(label, self)
            action.setObjectName(f"shell.theme.{theme.value}")
            action.setCheckable(True)
            action.setChecked(theme is self._theme)
            action.setStatusTip(f"将界面主题切换为{label}")
            action.triggered.connect(lambda _checked, chosen=theme: self.set_theme(chosen))
            self._theme_group.addAction(action)
            self._theme_menu.addAction(action)
            self._theme_actions[theme] = action

        self._debug_action = QAction("调试日志", self)
        self._debug_action.setCheckable(True)
        self._debug_action.setChecked(False)
        self._debug_action.toggled.connect(self._on_debug_toggled)
        view_menu.addAction(self._debug_action)

        help_menu = self.menuBar().addMenu("帮助")
        about_action = QAction("关于", self)
        about_action.triggered.connect(lambda _checked: self._show_about())
        help_menu.addAction(about_action)

    def _build_status_bar(self) -> None:
        self._workspace_label = QLabel(str(self._workspace_dir))
        self._workspace_label.setObjectName("shell.workspace_label")
        self.statusBar().addPermanentWidget(self._workspace_label)
        self.statusBar().showMessage("就绪")

    # ------------------------------------------------------- tool lifecycle

    def activate_tool(self, tool_id: str) -> None:
        """Activate a registered tool (idempotent). Unregistered ids raise KeyError."""
        if tool_id not in self._registry:
            raise KeyError(tool_id)
        if self._activator.is_active(tool_id):
            return
        self._activator.activate(tool_id)
        if not self._activator.is_active(tool_id):
            host = self._hosts.pop(tool_id, None)
            self._teardown_tool_panes(tool_id, host)
        self._refresh_toolbox()

    def deactivate_tool(self, tool_id: str) -> None:
        """Deactivate an active tool (idempotent). Unregistered ids raise KeyError."""
        if tool_id not in self._registry:
            raise KeyError(tool_id)
        self._activator.deactivate(tool_id)
        self._refresh_toolbox()

    def active_tools(self) -> tuple[str, ...]:
        return self._activator.active_tools()

    def shutdown_tools(self) -> None:
        """Deactivate every active tool. Idempotent; used by closeEvent and the root."""
        self._activator.deactivate_all()
        self._refresh_toolbox()

    def _activate_module(self, tool_id: str) -> None:
        module = self._registry.get(tool_id)
        host = ToolHostAdapter(
            tool_id,
            self,
            self._settings,
            self._event_bus,
            self._workspace_dir,
            self._services,
        )
        self._hosts[tool_id] = host
        module.activate(host)  # exceptions propagate to the activator's handler

    def _deactivate_module(self, tool_id: str) -> None:
        host = self._hosts.get(tool_id)
        self._teardown_tool_panes(tool_id, host)
        self._hosts.pop(tool_id, None)
        self._refresh_toolbox()
        module = self._registry.get(tool_id) if tool_id in self._registry else None
        if module is not None:
            try:
                module.deactivate()
            except Exception as exc:  # noqa: BLE001 - zero trust in tool code
                self.report_error(f"工具 {tool_id} 出错", f"deactivation failed: {exc!r}")

    def _on_tool_error(self, tool_id: str, message: str) -> None:
        self.report_error(f"工具 {tool_id} 出错", message)

    def _on_activity_clicked(self, tool_id: str) -> None:
        """Activate/focus a tool; reveal its sidebar pane or its first editor tab."""
        if tool_id not in self._registry:
            return
        if tool_id not in self._activator.active_tools():
            self.activate_tool(tool_id)
        if self._focus_tool_pane(tool_id):
            return
        self._select_sidebar_tool(tool_id)

    def _focus_tool_pane(self, tool_id: str) -> bool:
        for record in self._panes.values():
            if record.tool_id == tool_id and record.location in (_SIDEBAR, _BOTTOM):
                self.focus_pane(record.pane_id)
                return True
        for record in self._panes.values():
            if record.tool_id == tool_id and record.location in (_PRIMARY, _SECONDARY):
                self.focus_pane(record.pane_id)
                return True
        return False

    def _select_sidebar_tool(self, tool_id: str) -> None:
        for record in self._panes.values():
            if record.tool_id == tool_id and record.location == _SIDEBAR:
                self._set_sidebar_visible(True)
                self._sidebar.setCurrentWidget(record.widget)
                return
        # No LEFT pane for this tool: the editor tabs are the only content.
        return

    def _refresh_toolbox(self) -> None:
        active = set(self._activator.active_tools())
        for tool_id, button in self._activity_buttons.items():
            button.setChecked(tool_id in active)
        self._sync_pane_visibility()

    # ------------------------------------------------------------ pane mgmt

    def pane_count(self) -> int:
        """Number of live tool panes (sidebar list/log are shell-owned)."""
        return len(self._panes)

    def install_pane(self, tool_id: str, spec: PaneSpec) -> PaneHandle:
        """Add a pane as a sidebar/editor/panel tab. Duplicate ids raise ValueError."""
        if not self._activator.is_active(tool_id):
            raise RuntimeError(f"tool {tool_id!r} is not active; cannot add panes")
        if spec.pane_id in self._panes:
            raise ValueError(f"pane_id {spec.pane_id!r} already exists")

        created_column = False
        if spec.area is PaneArea.LEFT:
            tabs, location = self._sidebar, _SIDEBAR
        elif spec.area is PaneArea.BOTTOM:
            tabs, location = self._bottom_tabs, _BOTTOM
        elif spec.placement is PanePlacement.SPLIT:
            tabs, created_column = self._allocate_split_column()
            location = _SECONDARY
        else:
            tabs, location = self._primary_tabs, _PRIMARY

        widget = spec.widget
        widget.setProperty("egtPaneId", spec.pane_id)
        index = tabs.addTab(widget, spec.title)
        tabs.setTabToolTip(index, f"{spec.title}（{tool_id}）")
        if spec.closable:
            self._install_tab_close_button(
                tabs, index, lambda pid=spec.pane_id: self._user_close_pane(pid)
            )
        handle = DockPaneHandle(spec.pane_id, self._user_close_pane)
        record = _PaneRecord(spec.pane_id, tool_id, spec, widget, tabs, location, handle)
        self._panes[spec.pane_id] = record
        tabs.setCurrentWidget(widget)
        if location == _SIDEBAR:
            self._set_sidebar_visible(True)
        if created_column:
            self._equalize_split_columns()
        self._activator.note_pane_added(tool_id, spec.pane_id)
        self._refresh_toolbox()
        return handle

    def uninstall_pane(self, pane_id: str) -> None:
        """Fully remove a pane (used by tools via ``remove_pane``)."""
        self._user_close_pane(pane_id)

    def pane_exists(self, pane_id: str) -> bool:
        return pane_id in self._panes

    def pane_owner(self, pane_id: str) -> str | None:
        record = self._panes.get(pane_id)
        return record.tool_id if record else None

    def focus_pane(self, pane_id: str) -> bool:
        record = self._panes.get(pane_id)
        if record is None:
            return False
        if record.location in (_PRIMARY, _SECONDARY):
            self._editor_stack.setCurrentWidget(self._editor_splitter)
        record.tabs.setCurrentWidget(record.widget)
        record.tabs.setFocus()
        self.raise_()
        self.activateWindow()
        return True

    def _user_close_pane(self, pane_id: str) -> None:
        record = self._panes.get(pane_id)
        if record is None:
            return
        host = self._hosts.get(record.tool_id)
        self._remove_pane_record(record)
        if host is not None:
            host.notify_pane_closed(pane_id)
        self._activator.note_pane_closed(pane_id)
        self._refresh_toolbox()

    def _remove_pane_record(self, record: _PaneRecord) -> None:
        self._panes.pop(record.pane_id, None)
        index = record.tabs.indexOf(record.widget)
        if index >= 0:
            record.tabs.removeTab(index)
        record.widget.deleteLater()
        if record.location == _SECONDARY and record.tabs.count() == 0:
            record.tabs.hide()  # kept as a reusable column, never shown empty
        if record.location == _SIDEBAR and self._sidebar.currentIndex() < 0:
            self._sidebar.setCurrentIndex(0)
        self._sync_pane_visibility()

    def _teardown_tool_panes(self, tool_id: str, host: ToolHostAdapter | None) -> None:
        for pane_id, record in list(self._panes.items()):
            if record.tool_id != tool_id:
                continue
            self._remove_pane_record(record)
            if host is not None:
                host.notify_pane_closed(pane_id)

    def _sync_pane_visibility(self) -> None:
        primary = self._primary_tabs.count()
        for column in self._split_columns:
            column.setVisible(column.count() > 0)
        secondary = sum(column.count() for column in self._split_columns)
        self._secondary_splitter.setVisible(secondary > 0)
        self._primary_tabs.setVisible(primary > 0 or secondary == 0)
        active_editor = primary > 0 or secondary > 0
        self._editor_stack.setCurrentWidget(
            self._editor_splitter if active_editor else self._editor_stack.widget(0)
        )
        if primary > 0 and secondary > 0:
            sizes = self._editor_splitter.sizes()
            if sizes[0] <= 0 or sizes[1] <= 0:  # a group just became visible
                half = max(300, self._editor_splitter.width() // 2)
                self._editor_splitter.setSizes([half, half])
        self._welcome.setVisible(not active_editor)
        self._sidebar.setVisible(self._sidebar_visible and self._sidebar.count() > 0)
        self._bottom_panel.setVisible(self._panel_visible)
        self._sidebar_action.blockSignals(True)
        self._sidebar_action.setChecked(self._sidebar_visible)
        self._sidebar_action.blockSignals(False)
        self._log_action.blockSignals(True)
        self._log_action.setChecked(self._panel_visible)
        self._log_action.blockSignals(False)

    # ---------------------------------------------------------------- theme

    def theme(self) -> Theme:
        """The selected theme; ``SYSTEM`` stays ``SYSTEM`` after resolution."""
        return self._theme

    def set_theme(self, theme: Theme) -> None:
        """Apply ``theme`` now and persist it. Never raises (it is a slot target)."""
        self._apply_theme(theme_from_setting(theme))
        try:
            self._settings.set(SETTING_THEME, theme_setting_value(self._theme))
        except SettingsError as exc:
            self.report_error("无法保存主题设置", str(exc))

    def _apply_theme(self, theme: Theme) -> None:
        self._theme = theme
        self._sync_theme_actions()
        app = QApplication.instance()
        if not isinstance(app, QApplication):
            return
        try:
            apply_theme_to_widget(self, theme)
        except Exception as exc:  # noqa: BLE001 - a theme must never break the shell
            self.report_error("无法应用主题", repr(exc))

    def _sync_theme_actions(self) -> None:
        for candidate, action in self._theme_actions.items():
            action.blockSignals(True)
            try:
                action.setChecked(candidate is self._theme)
            finally:
                action.blockSignals(False)

    def _watch_system_theme(self) -> None:
        QGuiApplication.styleHints().colorSchemeChanged.connect(
            self._on_system_color_scheme_changed
        )

    def _on_system_color_scheme_changed(self, *_scheme: object) -> None:
        if self._theme is Theme.SYSTEM:
            self._apply_theme(Theme.SYSTEM)

    # ----------------------------------------------------------- log/errors

    def set_log_level(self, level: int) -> None:
        self._log_panel.set_log_level(level)

    def log_panel(self) -> LogPanel:
        return self._log_panel

    def report_error(self, message: str, detail: str = "") -> None:
        _LOG.error("%s%s", message, f"：{detail}" if detail else "")
        self.statusBar().showMessage(f"错误：{message}", STATUS_TIMEOUT_MS)

    def show_status_message(self, message: str, timeout_ms: int = 0) -> None:
        self.statusBar().showMessage(message, timeout_ms)

    def _on_debug_toggled(self, checked: bool) -> None:
        self._log_panel.set_log_level(logging.DEBUG if checked else logging.INFO)

    def _set_sidebar_visible(self, visible: bool) -> None:
        self._sidebar_visible = bool(visible)
        self._sidebar.setVisible(self._sidebar_visible and self._sidebar.count() > 0)
        self._sidebar_action.blockSignals(True)
        self._sidebar_action.setChecked(self._sidebar_visible)
        self._sidebar_action.blockSignals(False)

    def _set_panel_visible(self, visible: bool) -> None:
        self._panel_visible = bool(visible)
        self._bottom_panel.setVisible(self._panel_visible)
        self._log_action.blockSignals(True)
        self._log_action.setChecked(self._panel_visible)
        self._log_action.blockSignals(False)

    def _show_about(self) -> None:
        QMessageBox.about(
            self,
            "关于 EGT",
            f"<b>{WINDOW_TITLE}</b><br>跨平台嵌入式 GUI 工具箱<br>"
            f"工作目录：{self._workspace_dir}",
        )

    # ------------------------------------------------------------ layout IO

    def _current_editor_pane(self) -> str | None:
        for tabs in (self._primary_tabs, *self._split_columns):
            widget = tabs.currentWidget()
            pane_id = widget.property("egtPaneId") if widget is not None else None
            if isinstance(pane_id, str):
                return pane_id
        return None

    def save_layout(self) -> None:
        """Persist window geometry and the shell's splitter/visibility state."""
        geometry = bytes(self.saveGeometry().toBase64()).decode("ascii")
        sidebar_widget = self._sidebar.currentWidget()
        state = {
            "sidebar_visible": self._sidebar_visible,
            "panel_visible": self._panel_visible,
            "workspace_split": list(self._workspace_splitter.sizes()),
            "editor_split": list(self._editor_splitter.sizes()),
            "secondary_split": list(self._secondary_splitter.sizes()),
            "right_split": list(self._right_splitter.sizes()),
            "active_pane": self._current_editor_pane(),
            "sidebar_current": (
                sidebar_widget.property("egtPaneId") if sidebar_widget is not None else None
            ),
        }
        try:
            self._settings.set(KEY_GEOMETRY, geometry, save=False)
            self._settings.set(KEY_STATE, json.dumps(state), save=False)
            self._settings.save()
        except SettingsError as exc:
            self.report_error("无法保存布局", str(exc))

    def restore_layout(self) -> None:
        """Restore geometry/layout; corrupted or missing data is tolerated."""
        try:
            geometry = self._settings.get(KEY_GEOMETRY)
            if isinstance(geometry, str) and geometry:
                self.restoreGeometry(QByteArray.fromBase64(geometry.encode("ascii")))
            raw = self._settings.get(KEY_STATE)
            if not isinstance(raw, str) or not raw:
                return
            state = json.loads(raw)
            if not isinstance(state, dict):
                return
            self._set_sidebar_visible(bool(state.get("sidebar_visible", True)))
            self._set_panel_visible(bool(state.get("panel_visible", True)))
            self._restore_sizes(self._workspace_splitter, state.get("workspace_split"))
            self._restore_sizes(self._editor_splitter, state.get("editor_split"))
            self._restore_sizes(self._secondary_splitter, state.get("secondary_split"))
            self._restore_sizes(self._right_splitter, state.get("right_split"))
            pane_id = state.get("active_pane")
            if isinstance(pane_id, str):
                self.focus_pane(pane_id)
            sidebar_pane = state.get("sidebar_current")
            if isinstance(sidebar_pane, str):
                for record in self._panes.values():
                    if record.pane_id == sidebar_pane and record.location == _SIDEBAR:
                        self._sidebar.setCurrentWidget(record.widget)
                        break
        except Exception as exc:  # noqa: BLE001 - a broken layout must not kill startup
            self.report_error("无法恢复布局", repr(exc))

    @staticmethod
    def _restore_sizes(splitter: QSplitter, sizes: object) -> None:
        """Apply saved sizes only when they still describe every current child."""
        if not isinstance(sizes, list) or len(sizes) != splitter.count():
            return
        values = [value for value in sizes if isinstance(value, int) and value > 0]
        if len(values) == len(sizes):
            splitter.setSizes(values)

    def reset_layout(self) -> None:
        """Forget persisted layout; restore default visibility and splitter sizes."""
        try:
            self._settings.remove(KEY_GEOMETRY, save=False)
            self._settings.remove(KEY_STATE, save=False)
            self._settings.save()
        except SettingsError as exc:
            self.report_error("无法重置布局", str(exc))
        self._set_sidebar_visible(True)
        self._set_panel_visible(True)
        self._workspace_splitter.setSizes(
            [DEFAULT_SIDEBAR_WIDTH, max(600, self.width() - DEFAULT_SIDEBAR_WIDTH)]
        )
        self._right_splitter.setSizes(
            [max(300, self.height() - DEFAULT_PANEL_HEIGHT), DEFAULT_PANEL_HEIGHT]
        )
        self._editor_splitter.setSizes([max(300, self.width() // 2)] * 2)
        self._equalize_split_columns()
        if self._panes:
            self.focus_pane(next(iter(self._panes)))
        self.resize(DEFAULT_SIZE)

    # ---------------------------------------------------------------- close

    def closeEvent(self, event: Any) -> None:  # noqa: N802 - Qt naming
        self.save_layout()
        self.shutdown_tools()
        self._log_panel.detach()
        super().closeEvent(event)
