"""Plugin entry point: wires the PPK2 tool into the platform shell.

The module owns the :class:`ProbeBridge` (one per activation), dispatches its
signals to the single :class:`Ppk2ToolPane`, and registers the pane with the
workbench. It talks to the probe only through the ``Ppk2Api`` facade protocol
and the :class:`ToolHost` - never to infrastructure.

Closing rules: the pane is the tool's only pane, so when the user closes it
the shell calls ``deactivate``; ``deactivate`` unsubscribes, stops the bridge
and asks the facade to disconnect (``api.shutdown`` stays with the
composition root). Everything runs on the GUI thread.
"""

from __future__ import annotations

import logging

from egt.platform.domain.tools import ToolDescriptor
from egt.platform.presentation.api import PaneArea, PaneSpec, ToolHost, ToolModule
from egt.tools.ppk2.application.dtos import ProbeSnapshot, SampleBatch
from egt.tools.ppk2.application.facade import Ppk2Api, Unsubscribe
from egt.tools.ppk2.presentation.bridge import ProbeBridge
from egt.tools.ppk2.presentation.view import Confirmer, Ppk2ToolPane

_LOGGER = logging.getLogger(__name__)

PANE_ID = "ppk2.main"
PANE_TITLE = "功耗分析 (PPK2)"


class Ppk2ToolModule(ToolModule):
    """The PPK2 power profiler tool (one probe, one pane)."""

    def __init__(self, api: Ppk2Api, *, confirmer: Confirmer | None = None) -> None:
        self._api = api
        self._confirmer = confirmer
        self._active = False
        self._host: ToolHost | None = None
        self._bridge: ProbeBridge | None = None
        self._unsubscribe_api: Unsubscribe | None = None
        self._unsubscribe_pane_closed: Unsubscribe | None = None
        self._pane: Ppk2ToolPane | None = None

    # ---- ToolModule -----------------------------------------------------------------

    @property
    def descriptor(self) -> ToolDescriptor:
        return ToolDescriptor(
            id="ppk2",
            name="功耗分析 (PPK2)",
            description="Nordic PPK2 电流采集：实时曲线、统计、落盘 npz",
        )

    def activate(self, host: ToolHost) -> None:
        if self._active:
            self.deactivate()
        self._active = True
        self._host = host

        bridge = ProbeBridge()
        bridge.samples_ready.connect(self._on_samples)
        bridge.snapshot_changed.connect(self._on_snapshot)
        bridge.stats_updated.connect(self._on_stats)
        bridge.overflow_notice.connect(self._on_overflow)
        bridge.start()
        self._bridge = bridge

        self._unsubscribe_api = self._api.subscribe(bridge)
        self._unsubscribe_pane_closed = host.on_pane_closed(self._on_pane_closed)

        pane = Ppk2ToolPane(self._api, confirmer=self._confirmer)
        self._pane = pane
        host.add_pane(
            PaneSpec(
                widget=pane,
                title=PANE_TITLE,
                pane_id=PANE_ID,
                area=PaneArea.RIGHT,
            )
        )
        # populate the pane with the current state (list_devices/snapshot are
        # documented as safe from any thread; we are on the GUI thread here)
        try:
            pane.apply_snapshot(self._api.snapshot())
        except Exception:  # noqa: BLE001 - a dead service must not break activation
            _LOGGER.exception("PPK2: initial snapshot failed")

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
        host = self._host
        if host is not None:
            try:
                self._api.disconnect()
            except Exception as exc:  # noqa: BLE001 - deactivate must always finish
                _LOGGER.exception("PPK2: disconnect on deactivation failed")
                host.report_error(f"断开 PPK2 失败：{exc}")
        self._host = None

    # ---- pane lifecycle -----------------------------------------------------------------

    def _on_pane_closed(self, pane_id: str) -> None:
        if pane_id != PANE_ID:
            return
        # the shell will call deactivate() now that the last pane is gone;
        # we only drop the local reference
        self._pane = None

    # ---- bridge dispatch (GUI thread) ------------------------------------------------------

    def _on_samples(self, batch: SampleBatch) -> None:
        if self._pane is not None:
            self._pane.apply_batch(batch)

    def _on_snapshot(self, snapshot: ProbeSnapshot) -> None:
        if self._pane is not None:
            self._pane.apply_snapshot(snapshot)

    def _on_stats(self, snapshot: ProbeSnapshot) -> None:
        if self._pane is not None:
            self._pane.apply_stats(snapshot)

    def _on_overflow(self, dropped: int) -> None:
        if self._pane is not None:
            self._pane.show_overflow(dropped)

    # ---- introspection ------------------------------------------------------------------

    @property
    def pane(self) -> Ppk2ToolPane | None:
        """The pane added by the current activation (``None`` when inactive)."""
        return self._pane

    @property
    def bridge(self) -> ProbeBridge | None:
        return self._bridge
