"""The workbench shell: QMainWindow, dock pane management, toolbox, persistence.

The shell is tool-agnostic and zero-trust: tool code runs inside try/except
boundaries, its widgets become property of the shell, and every pane is a
QDockWidget keyed by a stable ``pane_id`` (``<tool_id>.<name>``).
"""

from __future__ import annotations

import logging
from collections.abc import Callable, Mapping
from dataclasses import dataclass
from pathlib import Path
from typing import Any

from PyQt6.QtCore import QByteArray, QSize, Qt
from PyQt6.QtGui import QAction, QActionGroup, QFont, QGuiApplication, QIcon, QKeySequence
from PyQt6.QtWidgets import (
    QApplication,
    QDockWidget,
    QLabel,
    QListWidget,
    QListWidgetItem,
    QMainWindow,
    QMessageBox,
    QSizePolicy,
    QStyle,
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
    apply_theme,
    theme_from_setting,
    theme_setting_value,
)
from egt.shared.events import EventBus

WINDOW_TITLE = "EGT 嵌入式工具箱"
DEFAULT_SIZE = QSize(1280, 800)
#: Initial height of the log panel; it must not crowd out the tool panes.
DEFAULT_LOG_HEIGHT = 170

KEY_GEOMETRY = "shell.geometry"
KEY_STATE = "shell.state"

TOOLBOX_DOCK_ID = "shell.toolbox"
TOOLBOX_LIST_NAME = "shell.toolbox_list"
STATUS_TIMEOUT_MS = 5000

#: Stable switch shortcuts for the built-in tools (Ctrl+1..5). Third-party
#: tools get none: their order is not ours to promise.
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
}

_AREA_MAP: dict[PaneArea, Qt.DockWidgetArea] = {
    PaneArea.LEFT: Qt.DockWidgetArea.LeftDockWidgetArea,
    PaneArea.RIGHT: Qt.DockWidgetArea.RightDockWidgetArea,
    PaneArea.TOP: Qt.DockWidgetArea.TopDockWidgetArea,
    PaneArea.BOTTOM: Qt.DockWidgetArea.BottomDockWidgetArea,
}

_LOG = logging.getLogger(__name__)


class DockPaneHandle:
    """Concrete :class:`egt.platform.presentation.api.PaneHandle` for one dock."""

    def __init__(self, pane_id: str, closer: Callable[[str], None]) -> None:
        self._pane_id = pane_id
        self._closer = closer

    @property
    def pane_id(self) -> str:
        return self._pane_id

    def close(self) -> None:
        """Close the pane exactly like a user click on its X button would."""
        self._closer(self._pane_id)


class _PaneDock(QDockWidget):
    """A tool pane that reports user-initiated closes (the X button) to the shell.

    ``closeEvent`` only fires for real user closes (or a floating pane's window
    close), never for tabification or restoreState, which keeps the semantics
    precise. Programmatic teardown sets ``tearing_down`` first.
    """

    def __init__(self, spec: PaneSpec, on_close_requested: Callable[[str], None]) -> None:
        super().__init__(spec.title)
        self.setObjectName(spec.pane_id)  # required for saveState/restoreState
        self._on_close_requested = on_close_requested
        self.tearing_down = False
        features = (
            QDockWidget.DockWidgetFeature.DockWidgetMovable
            | QDockWidget.DockWidgetFeature.DockWidgetFloatable
        )
        if spec.closable:
            features |= QDockWidget.DockWidgetFeature.DockWidgetClosable
        self.setFeatures(features)
        self.setWidget(spec.widget)  # ownership moves to the shell

    def closeEvent(self, event: Any) -> None:  # noqa: N802 - Qt naming
        if not self.tearing_down:
            self._on_close_requested(self.objectName())
        event.accept()


@dataclass(slots=True)
class _PaneRecord:
    """Everything the shell knows about one live pane."""

    pane_id: str
    tool_id: str
    spec: PaneSpec
    dock: _PaneDock
    handle: DockPaneHandle


class MainWindow(QMainWindow):
    """Platform main window: toolbox, dock panes, log panel, menus, status bar."""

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
        self._toolbox_items: dict[str, QListWidgetItem] = {}

        self._activator = ToolActivator(
            on_activate=self._activate_module,
            on_deactivate=self._deactivate_module,
            on_error=self._on_tool_error,
        )

        self.setWindowTitle(WINDOW_TITLE)
        self.resize(DEFAULT_SIZE)
        self._build_central()
        self._build_toolbox()
        self._build_log_panel()
        self._build_menus()
        self._build_status_bar()
        self._watch_system_theme()
        self._apply_theme(self._theme)

    # ------------------------------------------------------------------ UI

    def _build_central(self) -> None:
        # The central widget is a zero-hint spacer that holds the welcome text,
        # and it stays visible while tool panes are docked. QMainWindow needs an
        # expanding centre: with the centre hidden it hands the whole height a
        # growing window gains to the bottom dock (measured: +400 px window ->
        # +400 px log, +0 px panes), and no resizeDocks() after the fact sticks.
        # With the spacer the log keeps its height and the panes take the rest.
        # Horizontally it claims nothing, so the panes get the full width; only
        # the text hides - squeezed between panes it would collapse into a
        # one-character-wide column of wrapped text.
        holder = QWidget()
        holder.setObjectName("shell.welcome")
        # One pixel wide and no wider (left to its hints Qt still reserves a
        # ~250 px column, and Ignored/Expanding would swallow the leftover
        # width); vertically expanding, so it takes the height the window gains.
        holder.setFixedWidth(1)
        holder.setSizePolicy(QSizePolicy.Policy.Fixed, QSizePolicy.Policy.Expanding)
        layout = QVBoxLayout(holder)
        layout.setContentsMargins(0, 0, 0, 0)
        welcome = QLabel(
            "<h2>欢迎使用 EGT 嵌入式工具箱</h2>"
            "<p>从左侧工具箱选择一个工具，或通过「工具」菜单激活。</p>"
            "<p>工具面板停靠在工作区，可自由拖拽、浮动、并排或叠成标签页。</p>"
        )
        welcome.setObjectName("shell.welcome.text")
        welcome.setAlignment(Qt.AlignmentFlag.AlignCenter)
        welcome.setWordWrap(True)
        layout.addWidget(welcome)
        self._welcome = welcome
        self.setCentralWidget(holder)

    def _build_toolbox(self) -> None:
        self._toolbox = QDockWidget("工具箱", self)
        self._toolbox.setObjectName(TOOLBOX_DOCK_ID)
        # Not closable: the toolbox is the permanent entry point of the shell.
        self._toolbox.setFeatures(
            QDockWidget.DockWidgetFeature.DockWidgetMovable
            | QDockWidget.DockWidgetFeature.DockWidgetFloatable
        )
        self._tool_list = QListWidget()
        self._tool_list.setObjectName(TOOLBOX_LIST_NAME)
        icon_source: QIcon = self.style().standardIcon(QStyle.StandardPixmap.SP_ComputerIcon)
        for module in self._registry.all():
            descriptor = module.descriptor
            item = QListWidgetItem(icon_source, descriptor.name)
            item.setData(Qt.ItemDataRole.UserRole, descriptor.id)
            hint = TOOL_SHORTCUTS.get(descriptor.id)
            item.setToolTip(
                f"{descriptor.name}（{descriptor.id} {descriptor.version}）"
                + (f" · {hint}" if hint else "")
            )
            self._tool_list.addItem(item)
            self._toolbox_items[descriptor.id] = item
        self._tool_list.itemClicked.connect(self._on_toolbox_clicked)
        self._tool_list.itemDoubleClicked.connect(self._on_toolbox_clicked)
        self._toolbox.setWidget(self._tool_list)
        self.addDockWidget(Qt.DockWidgetArea.LeftDockWidgetArea, self._toolbox)

    def _build_log_panel(self) -> None:
        self._log_panel = LogPanel(self)
        self._log_panel.attach()  # root logger: every context's records flow in
        self._log_panel.set_log_level(logging.INFO)
        self.addDockWidget(Qt.DockWidgetArea.BottomDockWidgetArea, self._log_panel)
        self.resizeDocks([self._log_panel], [DEFAULT_LOG_HEIGHT], Qt.Orientation.Vertical)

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
            # Bind the id via a default argument: late-bound closures would all
            # fire for the last registered tool otherwise.
            action.triggered.connect(
                lambda _checked, tid=descriptor.id: self.activate_tool(tid)
            )
            tools_menu.addAction(action)
            self._tool_actions[descriptor.id] = action

        view_menu = self.menuBar().addMenu("视图")
        reset_action = QAction("重置布局", self)
        reset_action.triggered.connect(lambda _checked: self.reset_layout())
        view_menu.addAction(reset_action)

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
            # Default argument, like the tool actions: late binding would make
            # every entry switch to the last theme.
            action.triggered.connect(lambda _checked, chosen=theme: self.set_theme(chosen))
            self._theme_group.addAction(action)
            self._theme_menu.addAction(action)
            self._theme_actions[theme] = action

        self._log_action = QAction("显示日志面板", self)
        self._log_action.setCheckable(True)
        self._log_action.setChecked(True)
        self._log_action.toggled.connect(lambda checked: self._on_log_toggled(checked))
        self._log_panel.visibilityChanged.connect(self._on_log_visibility_changed)
        view_menu.addAction(self._log_action)
        self._debug_action = QAction("调试日志", self)
        self._debug_action.setCheckable(True)
        self._debug_action.setChecked(False)
        self._debug_action.toggled.connect(lambda checked: self._on_debug_toggled(checked))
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
            # Failed activation. A plugin that docked panes before raising must
            # not leave them behind: nobody owns them, so nobody could tear them down.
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
        """Activator callback: build a fresh host and hand it to the module."""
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
        """Activator callback: tear the tool's panes down, then deactivate it."""
        host = self._hosts.get(tool_id)
        self._teardown_tool_panes(tool_id, host)
        self._hosts.pop(tool_id, None)
        self._refresh_toolbox()
        module = self._registry.get(tool_id) if tool_id in self._registry else None
        if module is not None:
            # The activator has already left the active set; isolate tool defects.
            try:
                module.deactivate()
            except Exception as exc:  # noqa: BLE001 - zero trust in tool code
                self.report_error(f"工具 {tool_id} 出错", f"deactivation failed: {exc!r}")

    def _on_tool_error(self, tool_id: str, message: str) -> None:
        self.report_error(f"工具 {tool_id} 出错", message)

    def _on_toolbox_clicked(self, item: QListWidgetItem) -> None:
        tool_id = item.data(Qt.ItemDataRole.UserRole)
        if isinstance(tool_id, str):
            self.activate_tool(tool_id)

    def _refresh_toolbox(self) -> None:
        active = set(self._activator.active_tools())
        for tool_id, item in self._toolbox_items.items():
            font = QFont(item.font())
            font.setBold(tool_id in active)
            item.setFont(font)
        self._welcome.setVisible(not self._panes)

    # ------------------------------------------------------------ pane mgmt

    def pane_count(self) -> int:
        """Number of live tool panes (toolbox and log are shell-owned, not counted)."""
        return len(self._panes)

    def install_pane(self, tool_id: str, spec: PaneSpec) -> PaneHandle:
        """Dock a pane for ``tool_id``. Duplicate ids raise ValueError.

        An inactive tool (before activation / after deactivation) may not dock
        panes - such a pane could never be torn down again.
        """
        if not self._activator.is_active(tool_id):
            raise RuntimeError(f"tool {tool_id!r} is not active; cannot add panes")
        if spec.pane_id in self._panes:
            raise ValueError(f"pane_id {spec.pane_id!r} already exists")
        dock = _PaneDock(spec, on_close_requested=self._user_close_pane)
        handle = DockPaneHandle(spec.pane_id, self._user_close_pane)
        self._panes[spec.pane_id] = _PaneRecord(spec.pane_id, tool_id, spec, dock, handle)
        self._dock_in_area(spec.area, dock, spec.placement)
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
        dock: QDockWidget = record.dock
        dock.show()
        dock.raise_()
        dock.activateWindow()
        return True

    def _user_close_pane(self, pane_id: str) -> None:
        """Shared teardown for user X clicks, ``remove_pane`` and handle.close()."""
        record = self._panes.get(pane_id)
        if record is None:
            return
        host = self._hosts.get(record.tool_id)
        self._remove_pane_record(record)
        # The tool observes the close first; the activator may then immediately
        # deactivate the tool (this was its last pane) via module.deactivate().
        if host is not None:
            host.notify_pane_closed(pane_id)
        self._activator.note_pane_closed(pane_id)
        self._refresh_toolbox()

    def _remove_pane_record(self, record: _PaneRecord) -> None:
        self._panes.pop(record.pane_id, None)
        dock = record.dock
        dock.tearing_down = True
        self.removeDockWidget(dock)
        widget = dock.widget()
        if widget is not None:
            widget.deleteLater()
        dock.deleteLater()

    def _teardown_tool_panes(self, tool_id: str, host: ToolHostAdapter | None) -> None:
        """Remove all panes of a tool without going through the activator."""
        for pane_id, record in list(self._panes.items()):
            if record.tool_id != tool_id:
                continue
            self._remove_pane_record(record)
            if host is not None:
                host.notify_pane_closed(pane_id)

    def _dock_in_area(
        self, area: PaneArea, dock: QDockWidget, placement: PanePlacement
    ) -> None:
        """Dock ``dock`` in ``area`` next to the tool panes already there.

        ``TAB`` makes it a tab of the first pane in the area; ``SPLIT`` splits
        the newest one so every pane stays on screen. Both docks are shown
        explicitly: ``tabifyDockWidget`` silently does nothing when its target
        dock was never shown (offscreen included), so a pane added to an
        already-visible window would stay side-by-side instead of becoming a tab.
        """
        target = _AREA_MAP[area]
        neighbours = [
            record.dock
            for record in self._panes.values()
            if record.dock is not dock and self.dockWidgetArea(record.dock) == target
        ]
        if not neighbours:
            self.addDockWidget(target, dock)
        elif placement is PanePlacement.SPLIT:
            anchor = neighbours[-1]
            anchor.show()
            # Literal Qt semantics, verified against real geometry: Horizontal puts
            # the two docks side by side, Vertical stacks them.
            side_by_side = area in (PaneArea.LEFT, PaneArea.RIGHT)
            orientation = Qt.Orientation.Horizontal if side_by_side else Qt.Orientation.Vertical
            # splitDockWidget returns nothing in PyQt6 (void), so there is no failure
            # flag to check; a floating anchor is the one case known not to split.
            if anchor.isFloating():
                self.addDockWidget(target, dock)
            else:
                self.splitDockWidget(anchor, dock, orientation)
        else:
            first = neighbours[0]
            first.show()
            self.tabifyDockWidget(first, dock)
        dock.show()

    # ---------------------------------------------------------------- theme

    def theme(self) -> Theme:
        """The selected theme; ``SYSTEM`` stays ``SYSTEM`` after resolution."""
        return self._theme

    def set_theme(self, theme: Theme) -> None:
        """Apply ``theme`` now and persist it. Never raises (it is a slot target).

        The visual change happens even when the settings store refuses the
        write: the user asked for it, and the failure only concerns restoring
        it on the next start.
        """
        self._apply_theme(theme_from_setting(theme))
        try:
            self._settings.set(SETTING_THEME, theme_setting_value(self._theme))
        except SettingsError as exc:
            self.report_error("无法保存主题设置", str(exc))

    def _apply_theme(self, theme: Theme) -> None:
        """Re-palette the application; panes are re-polished, never rebuilt."""
        self._theme = theme
        self._sync_theme_actions()
        app = QApplication.instance()
        if not isinstance(app, QApplication):
            return
        try:
            apply_theme(app, theme)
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
        """Follow the desktop when it flips while 「跟随系统」 is selected."""
        QGuiApplication.styleHints().colorSchemeChanged.connect(
            self._on_system_color_scheme_changed
        )

    def _on_system_color_scheme_changed(self, *_scheme: object) -> None:
        if self._theme is Theme.SYSTEM:
            self._apply_theme(Theme.SYSTEM)

    # ----------------------------------------------------------- log/errors

    def set_log_level(self, level: int) -> None:
        """Adjust the log panel verbosity (menu 「调试日志」 / composition root)."""
        self._log_panel.set_log_level(level)

    def log_panel(self) -> LogPanel:
        return self._log_panel

    def report_error(self, message: str, detail: str = "") -> None:
        """Non-fatal problem: log panel (via logging) plus a transient status message."""
        _LOG.error("%s%s", message, f"：{detail}" if detail else "")
        self.statusBar().showMessage(f"错误：{message}", STATUS_TIMEOUT_MS)

    def show_status_message(self, message: str, timeout_ms: int = 0) -> None:
        self.statusBar().showMessage(message, timeout_ms)

    def _on_debug_toggled(self, checked: bool) -> None:
        self._log_panel.set_log_level(logging.DEBUG if checked else logging.INFO)

    def _on_log_toggled(self, visible: bool) -> None:
        if visible:
            self._log_panel.show()
        else:
            self._log_panel.hide()

    def _on_log_visibility_changed(self, visible: bool) -> None:
        self._log_action.blockSignals(True)
        try:
            self._log_action.setChecked(visible)
        finally:
            self._log_action.blockSignals(False)

    def _show_about(self) -> None:
        QMessageBox.about(
            self,
            "关于 EGT",
            f"<b>{WINDOW_TITLE}</b><br>跨平台嵌入式 GUI 工具箱<br>"
            f"工作目录：{self._workspace_dir}",
        )

    # ------------------------------------------------------------ layout IO

    def save_layout(self) -> None:
        """Persist window geometry and dock state as base64 settings."""
        geometry = bytes(self.saveGeometry().toBase64()).decode("ascii")
        state = bytes(self.saveState().toBase64()).decode("ascii")
        try:
            self._settings.set(KEY_GEOMETRY, geometry, save=False)
            self._settings.set(KEY_STATE, state, save=False)
            self._settings.save()
        except SettingsError as exc:
            self.report_error("无法保存布局", str(exc))

    def restore_layout(self) -> None:
        """Restore geometry/dock state; corrupted or missing data is tolerated."""
        try:
            geometry = self._settings.get(KEY_GEOMETRY)
            state = self._settings.get(KEY_STATE)
            if isinstance(geometry, str) and geometry:
                self.restoreGeometry(QByteArray.fromBase64(geometry.encode("ascii")))
            if isinstance(state, str) and state:
                self.restoreState(QByteArray.fromBase64(state.encode("ascii")))
        except Exception as exc:  # noqa: BLE001 - a broken layout must not kill startup
            self.report_error("无法恢复布局", repr(exc))

    def reset_layout(self) -> None:
        """Forget the persisted layout and re-dock everything at default positions."""
        try:
            self._settings.remove(KEY_GEOMETRY, save=False)
            self._settings.remove(KEY_STATE, save=False)
            self._settings.save()
        except SettingsError as exc:
            self.report_error("无法重置布局", str(exc))
        for record in list(self._panes.values()):
            self.removeDockWidget(record.dock)
        for record in list(self._panes.values()):
            self._dock_in_area(record.spec.area, record.dock, record.spec.placement)
        self.addDockWidget(Qt.DockWidgetArea.LeftDockWidgetArea, self._toolbox)
        self._toolbox.show()
        self.addDockWidget(Qt.DockWidgetArea.BottomDockWidgetArea, self._log_panel)
        self._log_panel.show()
        self.resizeDocks([self._log_panel], [DEFAULT_LOG_HEIGHT], Qt.Orientation.Vertical)
        self.resize(DEFAULT_SIZE)

    # ---------------------------------------------------------------- close

    def closeEvent(self, event: Any) -> None:  # noqa: N802 - Qt naming
        self.save_layout()
        self.shutdown_tools()
        self._log_panel.detach()
        super().closeEvent(event)
