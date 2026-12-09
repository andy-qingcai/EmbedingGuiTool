"""Plugin entry point: wires the serial tool into the platform shell.

The module owns the :class:`SessionBridge` (one per activation), dispatches its
signals to per-session :class:`SessionView` panes, and keeps the workbench table
in sync. It only talks to the tool through the facade protocol and the
:class:`ToolHost` - it never touches infrastructure.

Closing rules: closing a session pane closes the session; the CLOSED snapshot
(the service removed the session) closes the pane. ``deactivate`` unsubscribes,
stops the bridge and asks the facade to close everything; ``api.shutdown`` stays
with the composition root.
"""

from __future__ import annotations

import logging

from egt.platform.domain.tools import ToolDescriptor
from egt.platform.presentation.api import (
    PaneArea,
    PanePlacement,
    PaneSpec,
    ToolHost,
    ToolModule,
)
from egt.shared.errors import EgtError
from egt.tools.serial.application.dtos import SessionSnapshot
from egt.tools.serial.application.facade import SerialToolApi, Unsubscribe
from egt.tools.serial.domain.config import SerialConfig
from egt.tools.serial.domain.errors import SessionNotFoundError
from egt.tools.serial.domain.stream import StreamRecord
from egt.tools.serial.presentation.bridge import SessionBridge
from egt.tools.serial.presentation.formatters import DisplayMode
from egt.tools.serial.presentation.session_view import SessionView
from egt.tools.serial.presentation.workbench import (
    WORKBENCH_PANE_ID,
    WORKBENCH_PANE_TITLE,
    SerialWorkbenchPane,
)

_LOGGER = logging.getLogger(__name__)

_SESSION_PANE_PREFIX = "serial.session."


class SerialToolModule(ToolModule):
    """The multi-serial studio tool."""

    def __init__(self, api: SerialToolApi, *, auto_capture: bool = True) -> None:
        self._api = api
        self._auto_capture = auto_capture
        self._active = False
        self._host: ToolHost | None = None
        self._bridge: SessionBridge | None = None
        self._unsubscribe_api: Unsubscribe | None = None
        self._unsubscribe_pane_closed: Unsubscribe | None = None
        self._workbench: SerialWorkbenchPane | None = None
        self._views: dict[str, SessionView] = {}
        self._snapshots: dict[str, SessionSnapshot] = {}

    # ---- ToolModule -----------------------------------------------------------------

    @property
    def descriptor(self) -> ToolDescriptor:
        return ToolDescriptor(
            id="serial",
            name="串口调试",
            description="多串口同时调试：收发、HEX/文本显示、落盘记录",
        )

    def activate(self, host: ToolHost) -> None:
        if self._active:
            self.deactivate()
        self._active = True
        self._host = host

        bridge = SessionBridge()
        bridge.records_ready.connect(self._on_records)
        bridge.session_changed.connect(self._on_session_changed)
        bridge.stats_updated.connect(self._on_stats)
        bridge.overflowed.connect(self._resync_sessions)
        bridge.start()
        self._bridge = bridge

        self._unsubscribe_api = self._api.subscribe(bridge)
        self._unsubscribe_pane_closed = host.on_pane_closed(self._on_pane_closed)

        workbench = SerialWorkbenchPane(
            self._api, host.settings, force_capture=self._auto_capture
        )
        workbench.open_requested.connect(self._on_open_requested)
        workbench.focus_requested.connect(self._on_focus_requested)
        workbench.close_requested.connect(self._on_close_requested)
        workbench.close_all_requested.connect(self._close_all)
        self._workbench = workbench
        host.add_pane(
            PaneSpec(
                widget=workbench,
                title=WORKBENCH_PANE_TITLE,
                pane_id=WORKBENCH_PANE_ID,
                area=PaneArea.LEFT,
            )
        )
        self._refresh_workbench()

    def deactivate(self) -> None:
        if not self._active:
            return
        self._active = False
        if self._unsubscribe_api is not None:
            self._unsubscribe_api()
            self._unsubscribe_api = None
        if self._unsubscribe_pane_closed is not None:
            self._unsubscribe_pane_closed()
            self._unsubscribe_pane_closed = None
        if self._bridge is not None:
            self._bridge.stop()
            self._bridge.deleteLater()
            self._bridge = None
        if self._workbench is not None:
            self._workbench.deleteLater()
            self._workbench = None
        self._close_all()
        self._views.clear()
        self._snapshots.clear()
        self._host = None

    # ---- opening / closing ------------------------------------------------------------

    def open_session(
        self,
        config: SerialConfig,
        *,
        capture: bool = False,
        display_mode: DisplayMode | None = None,
    ) -> str | None:
        """Open a session and dock its pane - what the workbench dialog does.

        Returns the session id, or ``None`` when the facade refused the request
        (the failure is then reported through the host, exactly like a
        user-triggered open). ``display_mode`` preselects the receive format.
        """
        host = self._host
        if host is None or self._bridge is None:
            return None
        # auto_capture=True is the tool policy: every session records unless the
        # module was built with auto_capture=False (then only explicit requests do).
        effective_capture = True if self._auto_capture else bool(capture)
        try:
            session_id = self._api.open_session(config, capture=effective_capture)
        except EgtError as exc:
            host.report_error(f"打开串口失败：{exc}")
            return None
        snapshot = self._api.session(session_id)
        if snapshot is None:  # closed again before we could show it
            return None
        self._snapshots[session_id] = snapshot
        view = SessionView(snapshot, self._api)
        view.close_requested.connect(self._on_view_close_requested)
        self._views[session_id] = view
        if display_mode is not None:
            view.set_display_mode(display_mode)
        # Sessions are meant to be watched together: SPLIT keeps every port on
        # screen instead of hiding all but one behind tabs.
        spec = PaneSpec(
            widget=view,
            title=snapshot.display_name,
            pane_id=view.pane_id,
            area=PaneArea.RIGHT,
            placement=PanePlacement.SPLIT,
        )
        try:
            host.add_pane(spec)
        except ValueError:
            host.remove_pane(view.pane_id)  # stale pane from a reused session id
            host.add_pane(spec)
        self._refresh_workbench()
        host.show_status_message(f"已打开 {snapshot.display_name}", 3000)
        return session_id

    def _on_open_requested(self, config: SerialConfig, capture: bool) -> None:
        self.open_session(config, capture=capture)

    def _on_view_close_requested(self, session_id: str) -> None:
        self._close_session(session_id)

    def _on_close_requested(self, session_id: str) -> None:
        self._close_session(session_id)

    def _close_session(self, session_id: str) -> None:
        host = self._host
        if host is None:
            return
        try:
            self._api.close_session(session_id)
        except SessionNotFoundError:
            self._drop_session_pane(session_id)  # already gone: remove the pane ourselves
        except EgtError as exc:
            host.report_error(f"关闭串口失败：{exc}")

    def _close_all(self) -> None:
        host = self._host
        if host is None:
            return
        try:
            self._api.close_all()
        except EgtError as exc:
            host.report_error(f"批量关闭失败：{exc}")

    def _on_focus_requested(self, session_id: str) -> None:
        host = self._host
        if host is None:
            return
        pane_id = f"{_SESSION_PANE_PREFIX}{session_id}"
        if not host.focus_pane(pane_id):
            host.show_status_message("该会话的面板不存在或已关闭", 3000)

    # ---- pane lifecycle ------------------------------------------------------------------

    def _on_pane_closed(self, pane_id: str) -> None:
        if pane_id == WORKBENCH_PANE_ID:
            self._workbench = (
                None  # shell-level cleanup; deactivate follows when all panes are gone
            )
            return
        if not pane_id.startswith(_SESSION_PANE_PREFIX):
            return
        session_id = pane_id.removeprefix(_SESSION_PANE_PREFIX)
        if self._views.pop(session_id, None) is None:
            return  # already handled by the CLOSED-snapshot path
        try:
            self._api.close_session(session_id)
        except SessionNotFoundError:
            pass  # benign race: the service already closed and removed it
        except EgtError as exc:
            host = self._host
            if host is not None:
                host.report_error(f"关闭串口失败：{exc}")

    def _drop_session_pane(self, session_id: str) -> None:
        self._views.pop(session_id, None)
        self._snapshots.pop(session_id, None)
        host = self._host
        if host is not None:
            pane_id = f"{_SESSION_PANE_PREFIX}{session_id}"
            if host.has_pane(pane_id):
                host.remove_pane(pane_id)

    # ---- bridge dispatch (GUI thread) ------------------------------------------------------

    def _on_records(self, session_id: str, records: list[StreamRecord]) -> None:
        view = self._views.get(session_id)
        if view is not None:
            view.apply_records(records)

    def _on_session_changed(self, snapshot: SessionSnapshot) -> None:
        session_id = snapshot.session_id
        if snapshot.state.is_active:
            self._snapshots[session_id] = snapshot
        else:
            self._snapshots.pop(session_id, None)
        view = self._views.get(session_id)
        if view is not None:
            view.apply_snapshot(snapshot)
            if not snapshot.state.is_active:
                # CLOSED: service removed the session; the pane goes with it.
                self._views.pop(session_id, None)
                self._drop_session_pane(session_id)
        self._refresh_workbench()

    def _on_stats(self, snapshot: SessionSnapshot) -> None:
        session_id = snapshot.session_id
        if snapshot.state.is_active:
            self._snapshots[session_id] = snapshot
        view = self._views.get(session_id)
        if view is not None:
            view.apply_stats(snapshot)
        self._refresh_workbench()

    def _resync_sessions(self) -> None:
        """The bridge dropped events, so the facade's table has the last word.

        A queued snapshot may have been evicted, and the ERROR that ends a
        session - or the CLOSED that removes it - is the last one that session
        ever gets. Trusted to the queue alone, the pane would show it open
        forever; the user would only find out by trying to send.
        """
        try:
            live = {snapshot.session_id: snapshot for snapshot in self._api.sessions()}
        except EgtError as exc:  # the display keeps what it has; the failure is shown
            if self._host is not None:
                self._host.report_error(f"显示溢出后重新同步会话失败：{exc}")
            return
        known = set(self._snapshots) | set(self._views)
        for session_id in known - set(live):
            # Its CLOSED snapshot was among the dropped events: the pane goes with it.
            self._views.pop(session_id, None)
            self._drop_session_pane(session_id)
        for snapshot in live.values():
            self._on_session_changed(snapshot)
        self._refresh_workbench()  # also when only panes were dropped: the table follows

    def _refresh_workbench(self) -> None:
        if self._workbench is not None:
            self._workbench.update_sessions(list(self._snapshots.values()))
