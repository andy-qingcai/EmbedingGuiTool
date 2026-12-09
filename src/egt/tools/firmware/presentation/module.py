"""Plugin entry point: the firmware analysis tool in the workbench shell.

The module owns the bridge of one activation, docks the single
:class:`FirmwarePane`, and talks to the worker only through ``FirmwareApi``.
The pane's data flow is one-way: worker -> ``FirmwareBridge`` (queued signal)
-> ``FirmwarePane.apply_snapshot``; user actions go the other way through the
facade.

``deactivate`` unsubscribes, stops the bridge, drops the pane and shuts the
service down. A later ``activate`` on a module constructed without an api
builds a fresh service through the tool-local composition helper, so the
module is safe to open and close repeatedly.
"""

from __future__ import annotations

import logging

from egt.platform.domain.tools import ToolDescriptor
from egt.platform.presentation.api import PaneArea, PanePlacement, PaneSpec, ToolHost, ToolModule
from egt.tools.firmware.application.facade import FirmwareApi
from egt.tools.firmware.composition import create_default_api
from egt.tools.firmware.presentation.bridge import FirmwareBridge
from egt.tools.firmware.presentation.view import FirmwarePane

_LOGGER = logging.getLogger(__name__)

PANE_ID = "firmware.main"
PANE_TITLE = "固件分析"


class FirmwareToolModule(ToolModule):
    """One data source, one pane: the workbench's ELF / map inspector."""

    def __init__(self, api: FirmwareApi | None = None) -> None:
        self._injected_api = api
        self._api: FirmwareApi | None = None
        self._active = False
        self._host: ToolHost | None = None
        self._bridge: FirmwareBridge | None = None
        self._unsubscribe_api = None
        self._pane: FirmwarePane | None = None

    # ---- ToolModule -------------------------------------------------------------------

    @property
    def descriptor(self) -> ToolDescriptor:
        return ToolDescriptor(
            id="firmware",
            name="固件分析",
            description="解析编译器 ELF 与 GNU ld map：内存布局、段大小、符号占用",
        )

    def activate(self, host: ToolHost) -> None:
        if self._active:
            self.deactivate()
        self._active = True
        self._host = host
        try:
            self._start(host)
        except Exception:
            # A half-started activation (service thread, bridge, subscription)
            # must not outlive the failure.
            self.deactivate()
            raise

    def _start(self, host: ToolHost) -> None:
        api = self._injected_api if self._injected_api is not None else create_default_api()
        self._api = api

        bridge = FirmwareBridge()
        self._bridge = bridge
        pane = FirmwarePane(api)
        self._pane = pane
        # Connect before subscribing: the worker may publish its first snapshot
        # as soon as the subscription exists.
        bridge.snapshot_ready.connect(pane.apply_snapshot)
        self._unsubscribe_api = api.subscribe(bridge)

        host.add_pane(
            PaneSpec(
                widget=pane,
                title=PANE_TITLE,
                pane_id=PANE_ID,
                area=PaneArea.TOP,
                placement=PanePlacement.TAB,
            )
        )
        # The subscription is already in place: whatever arrives between the
        # subscribe and this read is either in the snapshot or queued for the
        # pane.
        try:
            pane.apply_snapshot(api.snapshot())
        except Exception as exc:  # noqa: BLE001 - activation still succeeds
            _LOGGER.exception("firmware: the initial snapshot could not be shown")
            host.report_error("固件分析：读取当前状态失败", str(exc))

    def deactivate(self) -> None:
        if not self._active and self._api is None:
            return
        self._active = False
        unsubscribe = self._unsubscribe_api
        self._unsubscribe_api = None
        if unsubscribe is not None:
            try:
                unsubscribe()
            except Exception:  # noqa: BLE001 - deactivate must always finish
                _LOGGER.exception("firmware: unsubscribing the bridge failed")
        if self._bridge is not None:
            self._bridge.stop()
            self._bridge.deleteLater()
            self._bridge = None
        if self._pane is not None:
            self._pane.deleteLater()
            self._pane = None
        host = self._host
        self._host = None
        api = self._api
        self._api = None
        self._injected_api = None  # a shut-down service is not reusable
        if api is not None:
            try:
                api.shutdown()
            except Exception as exc:  # noqa: BLE001 - the last thing deactivate does
                _LOGGER.exception("firmware: shutting the service down failed")
                if host is not None:
                    host.report_error(f"停止固件分析服务失败：{exc}")

    # ---- introspection ----------------------------------------------------------------

    @property
    def pane(self) -> FirmwarePane | None:
        """The pane added by the current activation (``None`` when inactive)."""
        return self._pane

    @property
    def bridge(self) -> FirmwareBridge | None:
        return self._bridge
