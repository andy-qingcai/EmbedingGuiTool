"""Plugin entry point: wires the PPK2 tool into the platform shell.

The module owns the :class:`ProbeBridge` (one per activation), dispatches its
signals to the single :class:`Ppk2ToolPane`, and registers the pane with the
workbench. It talks to the probe only through the ``Ppk2Api`` facade protocol
and the :class:`ToolHost` - never to infrastructure.

Closing rules: the pane is the tool's only pane, so when the user closes it
the shell calls ``deactivate``; ``deactivate`` unsubscribes, stops the bridge
and asks the facade to disconnect (``api.shutdown`` stays with the
composition root). Everything runs on the GUI thread.

Leaving a probe that may still be powering the DUT is said out loud - see
:meth:`Ppk2ToolModule._leave_probe`.
"""

from __future__ import annotations

import logging
from collections.abc import Callable

from PyQt6.QtWidgets import QMessageBox

from egt.platform.domain.tools import ToolDescriptor
from egt.platform.presentation.api import PaneArea, PaneSpec, ToolHost, ToolModule
from egt.tools.ppk2.application.dtos import ProbeSnapshot, SampleBatch
from egt.tools.ppk2.application.facade import Ppk2Api, Unsubscribe
from egt.tools.ppk2.presentation.bridge import ProbeBridge
from egt.tools.ppk2.presentation.view import Confirmer, Ppk2ToolPane, default_confirmer

_LOGGER = logging.getLogger(__name__)

PANE_ID = "ppk2.main"
PANE_TITLE = "功耗分析 (PPK2)"

#: Shows the user something they must see before the pane goes away.
Notifier = Callable[[str, str], None]


def default_notifier(title: str, message: str) -> None:
    """The production notice: a modal message box (never used in tests)."""
    QMessageBox.warning(None, title, message, QMessageBox.StandardButton.Ok)


class Ppk2ToolModule(ToolModule):
    """The PPK2 power profiler tool (one probe, one pane)."""

    def __init__(
        self,
        api: Ppk2Api,
        *,
        confirmer: Confirmer | None = None,
        notifier: Notifier | None = None,
    ) -> None:
        self._api = api
        self._confirmer = confirmer
        self._notifier = notifier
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
        self._leave_probe(self._host)
        self._host = None

    def _leave_probe(self, host: ToolHost | None) -> None:
        """Disconnect; closing the tool must not silently leave the DUT powered.

        Closing the pane (or the whole workbench) ends the connection, and that
        does not cut the PPK2's output - so while DUT power is on, the user is
        asked whether to power off first, exactly as the pane's own disconnect
        button asks. Deactivation must always finish: a failed power-off is
        reported and the disconnect still happens (the snapshot keeps saying
        the supply may persist).

        With no connection left and nothing confirming the DUT is unpowered,
        there is nothing left to ask - only to tell: the pane's red warning is
        about to disappear with the pane, so it is said once more, where it is
        still seen.
        """
        if host is None:
            return
        try:
            snapshot = self._api.snapshot()
            if snapshot.dut_power:
                self._power_off_before_leaving(snapshot)
            elif snapshot.dut_power_may_persist:
                self._warn_supply_may_persist(host)
        except Exception as exc:  # noqa: BLE001 - reported, then the disconnect goes on
            _LOGGER.exception("PPK2: power-off before leaving failed")
            host.report_error("断电命令未能排队（被测设备可能仍带电）", str(exc))
        try:
            self._api.disconnect()
        except Exception as exc:  # noqa: BLE001 - deactivate must always finish
            _LOGGER.exception("PPK2: disconnect on deactivation failed")
            host.report_error(f"断开 PPK2 失败：{exc}")

    def _warn_supply_may_persist(self, host: ToolHost) -> None:
        message = (
            "PPK2 的连接已断开，但无法确认它已停止向被测设备供电："
            "断电命令未能送达，或连接在供电接通时结束。\n"
            "关闭串口不会切断这路供电。需要断电，请重新打开 PPK2 工具，连接后执行「DUT 断电」。"
        )
        try:
            (self._notifier or default_notifier)("PPK2 被测设备可能仍带电", message)
        finally:
            # The workbench log outlives the pane; its entry says it in one line.
            host.report_error("PPK2：被测设备可能仍带电（无法确认已断电）", message)

    def _power_off_before_leaving(self, snapshot: ProbeSnapshot) -> None:
        supply = (
            f"正在向被测设备输出 {snapshot.source_mv} mV"
            if snapshot.source_mv is not None
            else "的 DUT 供电处于接通状态"
        )
        power_off_first = (self._confirmer or default_confirmer)(
            "关闭 PPK2 工具确认",
            f"PPK2（端口 {snapshot.port or '未知端口'}）{supply}，"
            "关闭工具不会切断这路供电。\n是否先给被测设备断电？（选「No」= 保持供电）",
        )
        if power_off_first:
            self._api.set_dut_power(False)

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
