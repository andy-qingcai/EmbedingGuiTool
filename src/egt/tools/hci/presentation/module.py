"""Plugin entry point: wires the HCI-log tool into the platform shell.

The module owns one :class:`~egt.tools.hci.presentation.bridge.HciBridge` per
activation, dispatches its signals to the single :class:`HciPane`, and
registers the pane as a tab of the workbench's top strip. It talks to the
worker only through the ``HciApi`` facade and the :class:`ToolHost` - never to
infrastructure.

The constructor takes no arguments (a lazily built tool is instantiated that
way): without an injected api it creates the production service through the
tool's own factory. ``deactivate`` stops that service; a later activation of a
module that owns its service builds a fresh one, so reopening the tool works.
An injected api is shut down too and cannot be reused - the caller that
injected it owns its lifetime.
"""

from __future__ import annotations

import logging

from egt.platform.domain.tools import ToolDescriptor
from egt.platform.presentation.api import PaneArea, PanePlacement, PaneSpec, ToolHost, ToolModule
from egt.tools.hci import create_service
from egt.tools.hci.application.dtos import HciSnapshot
from egt.tools.hci.application.facade import HciApi, Unsubscribe
from egt.tools.hci.presentation.bridge import HciBridge
from egt.tools.hci.presentation.view import HciPane

_LOG = logging.getLogger(__name__)

PANE_ID = "hci.main"
PANE_TITLE = "HCI 日志"

_DESCRIPTOR = ToolDescriptor(
    id="hci",
    name="HCI 日志",
    description="解析 Android btsnoop HCI 日志并解码常用命令、事件与 ACL 数据",
)


class HciToolModule(ToolModule):
    """The HCI-log tool: one log at a time, one pane."""

    def __init__(self, api: HciApi | None = None) -> None:
        self._owns_api = api is None
        self._api: HciApi = api if api is not None else create_service()
        self._active = False
        self._closed = False
        self._host: ToolHost | None = None
        self._bridge: HciBridge | None = None
        self._unsubscribe_api: Unsubscribe | None = None
        self._unsubscribe_pane_closed: Unsubscribe | None = None
        self._pane: HciPane | None = None

    # ---- ToolModule -------------------------------------------------------------------

    @property
    def descriptor(self) -> ToolDescriptor:
        return _DESCRIPTOR

    def activate(self, host: ToolHost) -> None:
        if self._active:
            self.deactivate()
        if self._closed:
            if self._owns_api:
                self._api = create_service()
                self._closed = False
            else:
                _LOG.warning("hci: the injected api was shut down; reopening it is the owner's job")
        self._active = True
        self._host = host
        try:
            self._start(host)
        except Exception:
            # Whatever was started (a bridge, a subscription, a pane) is taken
            # down again: a failed activation must not leave a timer running on
            # a listener nobody owns until the app quits.
            self.deactivate()
            raise

    def _start(self, host: ToolHost) -> None:
        bridge = HciBridge()
        bridge.snapshot_changed.connect(self._on_snapshot)
        bridge.progress_updated.connect(self._on_progress)
        bridge.overflow_notice.connect(self._on_overflow)
        bridge.start()
        self._bridge = bridge

        self._unsubscribe_api = self._api.subscribe(bridge)
        self._unsubscribe_pane_closed = host.on_pane_closed(self._on_pane_closed)

        pane = HciPane(self._api, settings=host.settings)
        self._pane = pane
        host.add_pane(
            PaneSpec(
                widget=pane,
                title=PANE_TITLE,
                pane_id=PANE_ID,
                # A strip across the top, as a tab of the row the plot and the
                # heatmap already have: the table needs width, and one strip
                # keeps the window inside a laptop screen (ADR-0012).
                area=PaneArea.TOP,
                placement=PanePlacement.TAB,
            )
        )
        self._initial_sync(host, pane)

    def _initial_sync(self, host: ToolHost, pane: HciPane) -> None:
        """Show what the service already holds (it may have been read before)."""
        try:
            pane.apply_snapshot(self._api.snapshot())
        except Exception as exc:  # noqa: BLE001 - a dead service must not break activation
            _LOG.exception("hci: initial read failed")
            host.report_error("HCI 日志：读取当前状态失败", str(exc))

    def deactivate(self) -> None:
        self._active = False
        host = self._host
        if self._unsubscribe_api is not None:
            try:
                self._unsubscribe_api()
            except Exception:  # noqa: BLE001 - deactivate must always finish
                _LOG.exception("hci: unsubscribing from the service failed")
            self._unsubscribe_api = None
        if self._unsubscribe_pane_closed is not None:
            self._unsubscribe_pane_closed()
            self._unsubscribe_pane_closed = None
        if self._bridge is not None:
            self._bridge.stop()
            self._bridge.deleteLater()
            self._bridge = None
        if self._pane is not None:
            self._pane.deleteLater()
            self._pane = None
        self._host = None
        if not self._closed:
            self._closed = True
            try:
                self._api.shutdown()
            except Exception as exc:  # noqa: BLE001 - deactivate must always finish
                _LOG.exception("hci: shutting the service down failed")
                if host is not None:
                    host.report_error(f"关闭 HCI 日志服务失败：{exc}")

    # ---- pane lifecycle ----------------------------------------------------------------

    def _on_pane_closed(self, pane_id: str) -> None:
        if pane_id != PANE_ID:
            return
        # the shell will call deactivate() now that the last pane is gone;
        # we only drop the local reference
        self._pane = None

    # ---- bridge dispatch (GUI thread) -------------------------------------------------

    def _forward(self, name: str, payload: object) -> None:
        """Hand one bridge event to the pane; a pane defect is logged, not fatal."""
        pane = self._pane
        if pane is None:
            return
        try:
            getattr(pane, name)(payload)
        except Exception:  # noqa: BLE001 - this runs inside a Qt slot
            _LOG.exception("HCI 日志面板处理 %s 失败", name)

    def _on_snapshot(self, snapshot: HciSnapshot) -> None:
        self._forward("apply_snapshot", snapshot)

    def _on_progress(self, snapshot: HciSnapshot) -> None:
        self._forward("apply_progress", snapshot)

    def _on_overflow(self, dropped: int) -> None:
        self._forward("show_overflow", dropped)

    # ---- introspection -----------------------------------------------------------------

    @property
    def pane(self) -> HciPane | None:
        """The pane added by the current activation (``None`` when inactive)."""
        return self._pane

    @property
    def bridge(self) -> HciBridge | None:
        return self._bridge
