"""Plugin entry point: wires the production-test tool into the platform shell.

The module owns the :class:`AutotestBridge` (one per activation), dispatches its
signals to the single :class:`AutotestPane`, and registers the pane. It talks to
the worker only through the ``AutotestApi`` facade protocol and the
:class:`ToolHost` - never to infrastructure.

Closing the pane stops a run (if any), detaches from the serial session and
closes a session this tool opened itself. ``api.shutdown`` stays with the
composition root.
"""

from __future__ import annotations

import logging

from egt.platform.domain.tools import ToolDescriptor
from egt.platform.presentation.api import PaneArea, PaneSpec, ToolHost, ToolModule
from egt.tools.autotest.application.dtos import RunSnapshot, StepResult, TranscriptEntry
from egt.tools.autotest.application.facade import AutotestApi, Unsubscribe
from egt.tools.autotest.presentation.bridge import AutotestBridge
from egt.tools.autotest.presentation.view import AutotestPane

_LOGGER = logging.getLogger(__name__)

PANE_ID = "autotest.main"
PANE_TITLE = "产测自动化"


class AutotestToolModule(ToolModule):
    """The production-test automation tool (one plan, one pane)."""

    def __init__(self, api: AutotestApi) -> None:
        self._api = api
        self._active = False
        self._host: ToolHost | None = None
        self._bridge: AutotestBridge | None = None
        self._unsubscribe_api: Unsubscribe | None = None
        self._unsubscribe_pane_closed: Unsubscribe | None = None
        self._pane: AutotestPane | None = None

    # ---- ToolModule -----------------------------------------------------------------

    @property
    def descriptor(self) -> ToolDescriptor:
        return ToolDescriptor(
            id="autotest",
            name="产测自动化",
            description="按 JSON 计划自动收发串口指令：判 PASS/FAIL、重试、逐台重复、落盘报告",
        )

    def activate(self, host: ToolHost) -> None:
        if self._active:
            self.deactivate()
        self._active = True
        self._host = host

        bridge = AutotestBridge()
        bridge.snapshot_changed.connect(self._on_snapshot)
        bridge.result_ready.connect(self._on_result)
        bridge.transcript_ready.connect(self._on_transcript)
        bridge.overflow_notice.connect(self._on_overflow)
        bridge.start()
        self._bridge = bridge

        self._unsubscribe_api = self._api.subscribe(bridge)
        self._unsubscribe_pane_closed = host.on_pane_closed(self._on_pane_closed)

        pane = AutotestPane(self._api, settings=host.settings)
        self._pane = pane
        host.add_pane(
            PaneSpec(
                widget=pane,
                title=PANE_TITLE,
                pane_id=PANE_ID,
                area=PaneArea.TOP,
            )
        )
        # Subscribe first, read second: whatever happened in between is in the
        # snapshot or still queued for the pane.
        try:
            pane.apply_snapshot(self._api.snapshot())
            for result in self._api.results():
                pane.apply_result(result)
        except Exception as exc:  # noqa: BLE001 - a dead service must not break activation
            _LOGGER.exception("autotest: initial read failed")
            host.report_error("产测自动化：读取当前状态失败", str(exc))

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
        try:
            self._api.detach(force=True)
        except Exception as exc:  # noqa: BLE001 - deactivate must always finish
            _LOGGER.exception("autotest: detach on deactivation failed")
            if host is not None:
                host.report_error(f"断开产测串口会话失败：{exc}")

    # ---- pane lifecycle ---------------------------------------------------------------

    def _on_pane_closed(self, pane_id: str) -> None:
        if pane_id != PANE_ID:
            return
        # the shell calls deactivate() now that the last pane is gone
        self._pane = None

    # ---- bridge dispatch (GUI thread) -------------------------------------------------

    def _on_snapshot(self, snapshot: RunSnapshot) -> None:
        if self._pane is not None:
            self._pane.apply_snapshot(snapshot)

    def _on_result(self, result: StepResult) -> None:
        if self._pane is not None:
            self._pane.apply_result(result)

    def _on_transcript(self, entry: TranscriptEntry) -> None:
        if self._pane is not None:
            self._pane.apply_transcript(entry)

    def _on_overflow(self, dropped: int) -> None:
        if self._pane is not None:
            self._pane.show_overflow(dropped)

    # ---- introspection -----------------------------------------------------------------

    @property
    def pane(self) -> AutotestPane | None:
        return self._pane

    @property
    def bridge(self) -> AutotestBridge | None:
        return self._bridge
