"""The tool's main pane: session overview table plus the open/close toolbar.

Pure presentation + orchestration signals: opening (including the virtual-endpoint
shortcuts) is delegated upward via ``open_requested(config, capture)``; the
module performs the facade calls and owns the session panes.
"""

from __future__ import annotations

from collections.abc import Callable

from PyQt6.QtCore import Qt, pyqtSignal
from PyQt6.QtWidgets import (
    QAbstractItemView,
    QDialog,
    QHBoxLayout,
    QHeaderView,
    QMenu,
    QPushButton,
    QTableWidget,
    QTableWidgetItem,
    QToolButton,
    QVBoxLayout,
    QWidget,
)

from egt.platform.application.settings import SettingsService
from egt.tools.serial.application.dtos import SessionSnapshot
from egt.tools.serial.application.facade import SerialToolApi
from egt.tools.serial.domain.config import SerialConfig
from egt.tools.serial.presentation.formatters import format_rate_bps
from egt.tools.serial.presentation.open_dialog import OpenSessionDialog

WORKBENCH_PANE_ID = "serial.workbench"
WORKBENCH_PANE_TITLE = "串口会话"

_STATE_LABELS = {
    "open": "已打开",
    "opening": "打开中",
    "closing": "关闭中",
    "closed": "已关闭",
    "error": "错误",
}

_COLUMNS = ("端口/名称", "状态", "RX 字节", "TX 字节", "RX 速率", "TX 速率", "分帧", "落盘")
_SESSION_ROLE = Qt.ItemDataRole.UserRole


class SerialWorkbenchPane(QWidget):
    """Session table + toolbar; one instance per activated tool."""

    #: A session should be opened with this config (bool = start capture).
    open_requested = pyqtSignal(object, bool)
    #: The user wants a session pane focused (double-click on its row).
    focus_requested = pyqtSignal(str)
    #: The user asked to close one session.
    close_requested = pyqtSignal(str)
    #: The user asked to close every session.
    close_all_requested = pyqtSignal()

    def __init__(
        self,
        api: SerialToolApi,
        settings: SettingsService,
        parent: QWidget | None = None,
        *,
        force_capture: bool = False,
    ) -> None:
        super().__init__(parent)
        self._api = api
        self._settings = settings
        self._force_capture = force_capture
        self._pair_counter = 0

        # ---- toolbar -----------------------------------------------------------
        self.open_button = QPushButton("打开串口…")
        self.open_button.clicked.connect(self._on_open_dialog)

        self.virtual_button = QToolButton()
        self.virtual_button.setText("虚拟串口 ▾")
        self.virtual_button.setPopupMode(QToolButton.ToolButtonPopupMode.InstantPopup)
        menu = QMenu(self.virtual_button)

        def _action(text: str, callback: Callable[[], None]) -> None:
            action = menu.addAction(text)
            action.triggered.connect(callback)

        _action("回环 loop://", lambda: self._open_virtual("loop://"))
        _action("虚拟串口对 #a", lambda: self._open_pair("a"))
        _action("虚拟串口对 #b", lambda: self._open_pair("b"))
        self.virtual_button.setMenu(menu)

        self.close_all_button = QPushButton("全部关闭")
        self.close_all_button.clicked.connect(self.close_all_requested.emit)

        toolbar = QHBoxLayout()
        toolbar.addWidget(self.open_button)
        toolbar.addWidget(self.virtual_button)
        toolbar.addWidget(self.close_all_button)
        toolbar.addStretch(1)

        # ---- session table ------------------------------------------------------
        self.table = QTableWidget(0, len(_COLUMNS))
        self.table.setHorizontalHeaderLabels(_COLUMNS)
        self.table.setSelectionBehavior(QAbstractItemView.SelectionBehavior.SelectRows)
        self.table.setEditTriggers(QAbstractItemView.EditTrigger.NoEditTriggers)
        self.table.verticalHeader().setVisible(False)
        self.table.horizontalHeader().setSectionResizeMode(QHeaderView.ResizeMode.ResizeToContents)
        self.table.horizontalHeader().setStretchLastSection(True)
        self.table.itemDoubleClicked.connect(self._on_row_double_clicked)

        layout = QVBoxLayout(self)
        layout.addLayout(toolbar)
        layout.addWidget(self.table, 1)

    # ---- data in -----------------------------------------------------------------

    def update_sessions(self, snapshots: list[SessionSnapshot]) -> None:
        """Rebuild the table from the given snapshots (creation order preserved)."""
        self.table.setRowCount(0)
        for row, snapshot in enumerate(snapshots):
            self.table.insertRow(row)
            stats = snapshot.stats
            values = (
                snapshot.display_name,
                _STATE_LABELS[snapshot.state.value],
                str(stats.rx_bytes),
                str(stats.tx_bytes),
                format_rate_bps(stats.rx_rate_bps),
                format_rate_bps(stats.tx_rate_bps),
                "按行" if snapshot.framing.value == "line" else "按块",
                "●" if snapshot.capture is not None else "—",
            )
            for column, value in enumerate(values):
                item = QTableWidgetItem(value)
                if column == 0:
                    item.setData(_SESSION_ROLE, snapshot.session_id)
                self.table.setItem(row, column, item)
            if snapshot.state.value == "error" and snapshot.error is not None:
                self.table.item(row, 1).setToolTip(snapshot.error.message)

    # ---- actions -------------------------------------------------------------------

    def _on_open_dialog(self) -> None:
        dialog = OpenSessionDialog(
            self._api, self._settings, self, force_capture=self._force_capture
        )
        if dialog.exec() != QDialog.DialogCode.Accepted:
            return
        config = dialog.result_config()
        self.open_requested.emit(config, dialog.wants_capture())

    def _open_virtual(self, endpoint: str) -> None:
        self.open_requested.emit(SerialConfig(endpoint=endpoint), False)

    def _open_pair(self, slot: str) -> None:
        """Auto-named pair endpoint, e.g. ``pair://egt1#a`` / ``pair://egt1#b``."""
        self._pair_counter += 1
        name = f"egt{self._pair_counter}"
        self.open_requested.emit(SerialConfig(endpoint=f"pair://{name}#{slot}"), False)

    def _on_row_double_clicked(self, item: QTableWidgetItem) -> None:
        session_item = self.table.item(item.row(), 0)
        session_id = session_item.data(_SESSION_ROLE) if session_item is not None else None
        if session_id:
            self.focus_requested.emit(str(session_id))
