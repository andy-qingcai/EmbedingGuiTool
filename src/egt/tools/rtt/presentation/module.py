"""Plugin entry point: wires the RTT terminal into the platform shell.

The module owns one :class:`RttBridge` per activation, dispatches its signals to
the single :class:`RttPane`, and registers the pane in the workbench's top
strip as a tab. It talks to the worker only through the ``RttApi`` facade and
the ``ToolHost`` - never to infrastructure.

A no-argument module builds its production service itself (see
:mod:`egt.tools.rtt.composition`): this change is scoped to the tool package and
does not touch the workbench's composition root. An injected api (a fake in a
test, a composition root later) is used as given, and its worker thread is left
to whoever built it; ``deactivate`` disconnects it either way. A service this
module built itself is shut down on deactivation, so no thread outlives the
pane.

Everything runs on the GUI thread; ``deactivate`` asks the facade for the
socket close and never raises into the shell.
"""

from __future__ import annotations

import logging

from egt.platform.domain.tools import ToolDescriptor
from egt.platform.presentation.api import PaneArea, PanePlacement, PaneSpec, ToolHost, ToolModule
from egt.tools.rtt.application.dtos import RttDataEvent, RttLogEvent, RttSnapshot
from egt.tools.rtt.application.facade import RttApi, Unsubscribe
from egt.tools.rtt.presentation.bridge import RttBridge
from egt.tools.rtt.presentation.view import RttPane

_LOGGER = logging.getLogger(__name__)

PANE_ID = "rtt.main"
PANE_TITLE = "RTT 终端"


class RttToolModule(ToolModule):
    """The RTT terminal tool (one pane, one GDB session at a time)."""

    def __init__(self, api: RttApi | None = None) -> None:
        self._api = api
        self._owns_api = api is None
        self._active = False
        self._host: ToolHost | None = None
        self._bridge: RttBridge | None = None
        self._unsubscribe_api: Unsubscribe | None = None
        self._unsubscribe_pane_closed: Unsubscribe | None = None
        self._pane: RttPane | None = None

    # ---- ToolModule -------------------------------------------------------------------

    @property
    def descriptor(self) -> ToolDescriptor:
        return ToolDescriptor(
            id="rtt",
            name="RTT 终端",
            description=(
                "通过 GDB Server（J-Link、pyOCD gdbserver、OpenOCD）接入 SEGGER RTT："
                "通道、收发、终端"
            ),
        )

    def activate(self, host: ToolHost) -> None:
        if self._active:
            self.deactivate()
        self._active = True
        self._host = host
        try:
            self._start(host)
        except Exception:
            # A half-built activation (a bridge timer, a subscription, a pane)
            # must not outlive the attempt.
            self.deactivate()
            raise

    def _start(self, host: ToolHost) -> None:
        api = self._ensure_api()
        bridge = RttBridge()
        bridge.data_arrived.connect(self._on_data)
        bridge.snapshot_changed.connect(self._on_snapshot)
        bridge.stats_updated.connect(self._on_stats)
        bridge.log_arrived.connect(self._on_log)
        bridge.overflow_notice.connect(self._on_overflow)
        bridge.start()
        self._bridge = bridge

        self._unsubscribe_api = api.subscribe(bridge)
        self._unsubscribe_pane_closed = host.on_pane_closed(self._on_pane_closed)

        pane = RttPane(api, settings=host.settings)
        self._pane = pane
        host.add_pane(
            PaneSpec(
                widget=pane,
                title=PANE_TITLE,
                pane_id=PANE_ID,
                # A strip across the top, as a tab of that strip (the plot and
                # heatmap panes live there too; one strip keeps the window
                # short). The user can drag it apart and the layout is kept.
                area=PaneArea.TOP,
                placement=PanePlacement.TAB,
            )
        )
        try:
            pane.rebuild()
        except Exception:  # noqa: BLE001 - a dead service must not break activation
            _LOGGER.exception("rtt: initial read failed")
            host.report_error("RTT 终端：读取当前状态失败（详见日志）")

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

    def _ensure_api(self) -> RttApi:
        if self._api is not None:
            return self._api
        # Deferred: building the service (and importing its adapter) should not
        # happen until the user opens the tool.
        from egt.tools.rtt.composition import build_default_api

        self._api = build_default_api()
        self._owns_api = True
        return self._api

    def _detach(self, host: ToolHost | None) -> None:
        """Close the socket; a service this module built also loses its thread."""
        api = self._api
        if api is None:
            return
        try:
            api.disconnect()
        except Exception as exc:  # noqa: BLE001 - deactivation must always finish
            _LOGGER.exception("rtt: disconnect on deactivation failed")
            if host is not None:
                host.report_error(f"断开 GDB Server 失败：{exc}")
        if not self._owns_api:
            return
        try:
            api.shutdown()
        except Exception as exc:  # noqa: BLE001 - deactivation must always finish
            _LOGGER.exception("rtt: shutdown on deactivation failed")
            if host is not None:
                host.report_error(f"停止 RTT 服务失败：{exc}")
        finally:
            self._api = None

    # ---- pane lifecycle ----------------------------------------------------------------

    def _on_pane_closed(self, pane_id: str) -> None:
        if pane_id != PANE_ID:
            return
        # The shell calls deactivate() once the last pane is gone; drop the
        # local reference now so no bridge event reaches a doomed widget.
        self._pane = None

    # ---- bridge dispatch (GUI thread) ------------------------------------------------

    def _forward(self, name: str, payload: object) -> None:
        pane = self._pane
        if pane is None:
            return
        try:
            getattr(pane, name)(payload)
        except Exception:  # noqa: BLE001 - this runs inside a Qt slot
            _LOGGER.exception("RTT 面板处理 %s 失败", name)

    def _on_data(self, event: RttDataEvent) -> None:
        self._forward("apply_data", event)

    def _on_snapshot(self, snapshot: RttSnapshot) -> None:
        self._forward("apply_snapshot", snapshot)

    def _on_stats(self, snapshot: RttSnapshot) -> None:
        self._forward("apply_stats", snapshot)

    def _on_log(self, event: RttLogEvent) -> None:
        self._forward("apply_log", event)

    def _on_overflow(self, dropped: int) -> None:
        self._forward("show_overflow", dropped)

    # ---- introspection ----------------------------------------------------------------

    @property
    def api(self) -> RttApi | None:
        return self._api

    @property
    def pane(self) -> RttPane | None:
        """The pane added by the current activation (``None`` when inactive)."""
        return self._pane

    @property
    def bridge(self) -> RttBridge | None:
        return self._bridge


__all__ = ["PANE_ID", "PANE_TITLE", "RttToolModule"]
