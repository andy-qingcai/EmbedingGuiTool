"""Plugin entry point: wires the heatmap tool into the platform shell.

The module owns the :class:`HeatmapBridge` (one per activation), dispatches its
signals to the single :class:`HeatmapPane`, and registers the pane with the
workbench. It talks to the worker only through the ``HeatmapApi`` facade protocol
and the :class:`ToolHost` - never to infrastructure.

Closing rules: the pane is the tool's only pane, so when the user closes it
the shell calls ``deactivate``; ``deactivate`` unsubscribes, stops the bridge
and asks the facade to detach - which closes a serial session this tool opened
itself and leaves alone one it only read. ``api.shutdown`` stays with the
composition root. Everything runs on the GUI thread.
"""

from __future__ import annotations

import logging

from egt.platform.domain.tools import ToolDescriptor
from egt.platform.presentation.api import PaneArea, PanePlacement, PaneSpec, ToolHost, ToolModule
from egt.tools.heatmap.application.dtos import FrameNotice, HeatmapSnapshot
from egt.tools.heatmap.application.facade import HeatmapApi, Unsubscribe
from egt.tools.heatmap.presentation.bridge import HeatmapBridge
from egt.tools.heatmap.presentation.view import HeatmapPane

_LOGGER = logging.getLogger(__name__)

PANE_ID = "heatmap.main"
PANE_TITLE = "热图"


class HeatmapToolModule(ToolModule):
    """The heatmap tool (one data source, one pane)."""

    def __init__(self, api: HeatmapApi) -> None:
        self._api = api
        self._active = False
        self._host: ToolHost | None = None
        self._bridge: HeatmapBridge | None = None
        self._unsubscribe_api: Unsubscribe | None = None
        self._unsubscribe_pane_closed: Unsubscribe | None = None
        self._pane: HeatmapPane | None = None

    # ---- ToolModule -------------------------------------------------------------------

    @property
    def descriptor(self) -> ToolDescriptor:
        return ToolDescriptor(
            id="heatmap",
            name="热图",
            description="矩阵数据的方格热图：串口 / 文件，按帧回放",
        )

    def activate(self, host: ToolHost) -> None:
        if self._active:
            self.deactivate()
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
        bridge = HeatmapBridge()
        bridge.frames_arrived.connect(self._on_frames)
        bridge.snapshot_changed.connect(self._on_snapshot)
        bridge.stats_updated.connect(self._on_stats)
        bridge.overflow_notice.connect(self._on_overflow)
        bridge.start()
        self._bridge = bridge

        self._unsubscribe_api = self._api.subscribe(bridge)
        self._unsubscribe_pane_closed = host.on_pane_closed(self._on_pane_closed)

        pane = HeatmapPane(self._api, settings=host.settings)
        self._pane = pane
        host.add_pane(
            PaneSpec(
                widget=pane,
                title=PANE_TITLE,
                pane_id=PANE_ID,
                # A strip across the top: the picture needs width, not height, and
                # it must stay visible next to the sessions (serial panes own
                # the right area; a tab there hides it behind another pane). As
                # a tab of the plot's strip, not as a strip of its own: two
                # strips asked for 1074 px of window height in the demo, one
                # strip for 917 - measured in a real window, ADR-0012. The tab
                # can be dragged apart by hand, and the layout is kept.
                area=PaneArea.TOP,
                placement=PanePlacement.TAB,
            )
        )
        # The pane subscribes first and reads the state second: whatever arrived
        # in between is either already in the copy or still queued for it.
        self._initial_sync(host, pane)

    def _initial_sync(self, host: ToolHost, pane: HeatmapPane) -> None:
        """Show the current state, then bring back the frame spec the user saved."""
        try:
            pane.rebuild()
        except Exception:  # noqa: BLE001 - a dead service must not break activation
            _LOGGER.exception("heatmap: initial read failed")
            host.report_error("热图：读取当前数据失败（详见日志）")
            return
        stored = pane.stored_spec()
        if stored is None:
            return
        try:
            if self._api.snapshot().spec != stored:
                self._api.set_spec(stored)
        except Exception as exc:  # noqa: BLE001 - reported, the pane still works
            _LOGGER.exception("heatmap: applying the saved frame spec failed")
            host.report_error("热图：应用保存的帧格式失败", str(exc))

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
        if self._pane is not None:
            self._pane.deleteLater()
            self._pane = None
        self._detach(self._host)
        self._host = None

    def _detach(self, host: ToolHost | None) -> None:
        """Stop reading; a session this tool opened is closed with the pane."""
        try:
            self._api.detach()
        except Exception as exc:  # noqa: BLE001 - deactivate must always finish
            _LOGGER.exception("heatmap: detach on deactivation failed")
            if host is not None:
                host.report_error(f"断开热图数据源失败：{exc}")

    # ---- pane lifecycle ----------------------------------------------------------------

    def _on_pane_closed(self, pane_id: str) -> None:
        if pane_id != PANE_ID:
            return
        # the shell will call deactivate() now that the last pane is gone;
        # we only drop the local reference
        self._pane = None

    # ---- bridge dispatch (GUI thread) ------------------------------------------------

    def _forward(self, name: str, payload: object) -> None:
        """Hand one bridge event to the pane; a pane defect is logged, not fatal."""
        pane = self._pane
        if pane is None:
            return
        try:
            getattr(pane, name)(payload)
        except Exception:  # noqa: BLE001 - this runs inside a Qt slot
            _LOGGER.exception("热图面板处理 %s 失败", name)

    def _on_frames(self, notice: FrameNotice) -> None:
        self._forward("apply_notice", notice)

    def _on_snapshot(self, snapshot: HeatmapSnapshot) -> None:
        self._forward("apply_snapshot", snapshot)

    def _on_stats(self, snapshot: HeatmapSnapshot) -> None:
        self._forward("apply_stats", snapshot)

    def _on_overflow(self, dropped: int) -> None:
        self._forward("show_overflow", dropped)

    # ---- introspection ----------------------------------------------------------------

    @property
    def pane(self) -> HeatmapPane | None:
        """The pane added by the current activation (``None`` when inactive)."""
        return self._pane

    @property
    def bridge(self) -> HeatmapBridge | None:
        return self._bridge
