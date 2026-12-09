"""Plugin entry point: wires the plot tool into the platform shell.

The module owns the :class:`PlotBridge` (one per activation), dispatches its
signals to the single :class:`PlotPane`, and registers the pane with the
workbench. It talks to the worker only through the ``PlotApi`` facade protocol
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
from egt.platform.presentation.api import PaneArea, PaneSpec, ToolHost, ToolModule
from egt.tools.plot.application.dtos import PlotSnapshot
from egt.tools.plot.application.facade import PlotApi, Unsubscribe
from egt.tools.plot.presentation.bridge import PlotBridge
from egt.tools.plot.presentation.view import PlotPane

_LOGGER = logging.getLogger(__name__)

PANE_ID = "plot.main"
PANE_TITLE = "绘图"


class PlotToolModule(ToolModule):
    """The plot tool (one data source, one pane)."""

    def __init__(self, api: PlotApi) -> None:
        self._api = api
        self._active = False
        self._host: ToolHost | None = None
        self._bridge: PlotBridge | None = None
        self._unsubscribe_api: Unsubscribe | None = None
        self._unsubscribe_pane_closed: Unsubscribe | None = None
        self._pane: PlotPane | None = None

    # ---- ToolModule -------------------------------------------------------------------

    @property
    def descriptor(self) -> ToolDescriptor:
        return ToolDescriptor(
            id="plot",
            name="绘图",
            description="串口 / 文件数据的多曲线图：缩放、滚动窗口、改颜色",
        )

    def activate(self, host: ToolHost) -> None:
        if self._active:
            self.deactivate()
        self._active = True
        self._host = host

        bridge = PlotBridge()
        bridge.rows_ready.connect(self._on_rows)
        bridge.snapshot_changed.connect(self._on_snapshot)
        bridge.stats_updated.connect(self._on_stats)
        bridge.overflow_notice.connect(self._on_overflow)
        bridge.start()
        self._bridge = bridge

        self._unsubscribe_api = self._api.subscribe(bridge)
        self._unsubscribe_pane_closed = host.on_pane_closed(self._on_pane_closed)

        pane = PlotPane(self._api, settings=host.settings)
        self._pane = pane
        host.add_pane(
            PaneSpec(
                widget=pane,
                title=PANE_TITLE,
                pane_id=PANE_ID,
                # A strip across the top: the chart needs width, not height, and
                # it must stay visible next to the sessions (serial panes own
                # the right area; a tab there hides it behind another pane).
                area=PaneArea.TOP,
            )
        )
        # The pane subscribes first and reads the state second: whatever arrived
        # in between is either already in the copy or still queued for it.
        self._initial_sync(host, pane)

    def _initial_sync(self, host: ToolHost, pane: PlotPane) -> None:
        """Show the current rows, then bring back the parser the user saved."""
        try:
            pane.rebuild()
        except Exception:  # noqa: BLE001 - a dead service must not break activation
            _LOGGER.exception("plot: initial read failed")
            host.report_error("绘图：读取当前数据失败（详见日志）")
            return
        stored = pane.stored_parser()
        if stored is None:
            return
        try:
            if self._api.snapshot().parser != stored:
                self._api.set_parser(stored)
        except Exception as exc:  # noqa: BLE001 - reported, the pane still works
            _LOGGER.exception("plot: applying the saved parser failed")
            host.report_error("绘图：应用保存的解析配置失败", str(exc))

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
            _LOGGER.exception("plot: detach on deactivation failed")
            if host is not None:
                host.report_error(f"断开绘图数据源失败：{exc}")

    # ---- pane lifecycle ----------------------------------------------------------------

    def _on_pane_closed(self, pane_id: str) -> None:
        if pane_id != PANE_ID:
            return
        # the shell will call deactivate() now that the last pane is gone;
        # we only drop the local reference
        self._pane = None

    # ---- bridge dispatch (GUI thread) ------------------------------------------------

    def _on_rows(self, batch) -> None:
        if self._pane is not None:
            self._pane.apply_batch(batch)

    def _on_snapshot(self, snapshot: PlotSnapshot) -> None:
        if self._pane is not None:
            self._pane.apply_snapshot(snapshot)

    def _on_stats(self, snapshot: PlotSnapshot) -> None:
        if self._pane is not None:
            self._pane.apply_stats(snapshot)

    def _on_overflow(self, dropped: int) -> None:
        if self._pane is not None:
            self._pane.show_overflow(dropped)

    # ---- introspection ----------------------------------------------------------------

    @property
    def pane(self) -> PlotPane | None:
        """The pane added by the current activation (``None`` when inactive)."""
        return self._pane

    @property
    def bridge(self) -> PlotBridge | None:
        return self._bridge
