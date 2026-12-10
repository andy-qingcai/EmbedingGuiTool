"""Application facade implementation: source bookkeeping, validation, worker.

The service validates on the caller's thread (so a bad plan or a missing
source is an immediate, visible error) and posts the run to the worker. It
never touches a widget and never imports the serial tool: the adapter injected
here is the only bridge to that context.
"""

from __future__ import annotations

import logging
import threading
import time
from dataclasses import replace

from egt.shared.clock import Clock, SystemClock
from egt.shared.sources import SourceError, SourcePort
from egt.tools.autotest.application import messages
from egt.tools.autotest.application.dtos import RunSnapshot, SourceChoice, StepResult, TestPlan
from egt.tools.autotest.application.facade import AutotestListener, Unsubscribe
from egt.tools.autotest.application.ports import (
    ReportFactory,
    SerialAutomationPort,
)
from egt.tools.autotest.application.runtime import AutotestRuntime
from egt.tools.autotest.domain.errors import RunError
from egt.tools.autotest.domain.plan import parse_plan

_LOG = logging.getLogger(__name__)

MAX_REPEAT = 10_000


class AutotestService:
    """Owns the runtime, the current source and the owned-session rule."""

    def __init__(
        self,
        serial_port: SerialAutomationPort,
        report_factory: ReportFactory,
        *,
        clock: Clock | None = None,
    ) -> None:
        self._port = serial_port
        self._clock = clock if clock is not None else SystemClock()
        self._lock = threading.Lock()
        self._source_id: str | None = None
        self._source_label: str | None = None
        self._owned = False
        self._shut_down = False
        self._runtime = AutotestRuntime(serial_port, report_factory, clock=self._clock)
        # The runtime is the serial listener: every record is only enqueued.
        self._unsubscribe_serial = serial_port.subscribe(self._runtime)

    # ---- sources ---------------------------------------------------------------

    def list_sessions(self) -> list[SourceChoice]:
        return self._port.sessions()

    def list_serial_ports(self) -> list[SourcePort]:
        try:
            return self._port.list_ports()
        except SourceError:
            raise
        except Exception as exc:  # noqa: BLE001 - adapter errors are already user-facing
            raise SourceError(str(exc)) from exc

    def is_endpoint_busy(self, endpoint: str) -> bool:
        return self._port.is_endpoint_busy(endpoint)

    def open_serial(
        self, endpoint: str, *, baudrate: int = 115200, label: str | None = None
    ) -> str:
        self._require_idle()
        self._release_owned()
        try:
            session_id = self._port.open(endpoint, baudrate=baudrate, label=label)
        except SourceError as exc:
            raise RunError(messages.open_failed(endpoint, str(exc))) from exc
        with self._lock:
            self._source_id = session_id
            self._source_label = label or endpoint
            self._owned = True
        self._runtime.attach(session_id, label or endpoint)
        return session_id

    def attach(self, session_id: str) -> None:
        self._require_idle()
        sessions = {choice.session_id: choice for choice in self._port.sessions()}
        choice = sessions.get(session_id)
        if choice is None:
            raise RunError(messages.no_source())
        if not choice.is_open:
            raise RunError(messages.source_not_open(choice.label))
        self._release_owned()
        with self._lock:
            self._source_id = session_id
            self._source_label = choice.label
            self._owned = False
        self._runtime.attach(session_id, choice.label)

    def detach(self, *, force: bool = False) -> None:
        if force and self._runtime.snapshot().state.is_active:
            self._runtime.stop()
            deadline = time.monotonic() + 3.0
            while self._runtime.snapshot().state.is_active and time.monotonic() < deadline:
                time.sleep(0.02)
        if not force:
            self._require_idle()
        with self._lock:
            owned = self._owned
            session_id = self._source_id
            self._source_id = None
            self._source_label = None
            self._owned = False
        self._runtime.detach()
        if owned and session_id is not None:
            self._close_quietly(session_id)

    def _release_owned(self) -> None:
        with self._lock:
            owned = self._owned
            session_id = self._source_id
            self._source_id = None
            self._source_label = None
            self._owned = False
        if owned and session_id is not None:
            self._close_quietly(session_id)

    def _close_quietly(self, session_id: str) -> None:
        try:
            self._port.close(session_id)
        except Exception:  # noqa: BLE001 - an already-gone session is fine
            _LOG.exception("autotest: closing an owned session failed")

    # ---- plans and runs ---------------------------------------------------------

    def load_plan(self, text: str) -> TestPlan:
        return parse_plan(text)

    def start(self, plan_text: str, *, repeat: int = 1, stop_on_fail: bool = True) -> None:
        self._require_alive()
        if isinstance(repeat, bool) or not isinstance(repeat, int) or not 1 <= repeat <= MAX_REPEAT:
            raise RunError(f"重复次数必须在 1..{MAX_REPEAT} 之间")
        plan = parse_plan(plan_text)
        with self._lock:
            session_id = self._source_id
            label = self._source_label
        if session_id is None:
            raise RunError(messages.no_source())
        snapshot = self._runtime.snapshot()
        if snapshot.state.is_active:
            raise RunError(messages.already_running())
        current = {choice.session_id: choice for choice in self._port.sessions()}.get(session_id)
        if current is None or not current.is_open:
            raise RunError(messages.source_not_open(label or session_id))
        self._runtime.start(plan, plan_text, repeat=repeat, stop_on_fail=stop_on_fail)

    def stop(self) -> None:
        self._runtime.stop()

    def snapshot(self) -> RunSnapshot:
        snapshot = self._runtime.snapshot()
        with self._lock:
            source_id = self._source_id
            source_label = self._source_label
        if snapshot.source_id != source_id or snapshot.source_label != source_label:
            # Attach/detach is queued; show the requested source immediately.
            return replace(snapshot, source_id=source_id, source_label=source_label)
        return snapshot

    def results(self) -> tuple[StepResult, ...]:
        return self._runtime.results()

    def subscribe(self, listener: AutotestListener) -> Unsubscribe:
        return self._runtime.subscribe(listener)

    def shutdown(self, timeout_s: float = 3.0) -> None:
        with self._lock:
            if self._shut_down:
                return
            self._shut_down = True
            owned = self._owned
            session_id = self._source_id
            self._source_id = None
            self._source_label = None
            self._owned = False
        try:
            self._unsubscribe_serial()
        except Exception:  # noqa: BLE001 - teardown must always finish
            _LOG.exception("autotest: unsubscribing the serial listener failed")
        self._runtime.shutdown(timeout_s)
        if owned and session_id is not None:
            self._close_quietly(session_id)

    # ---- guards ------------------------------------------------------------------

    def _require_alive(self) -> None:
        with self._lock:
            if self._shut_down:
                raise RunError("产测服务已停止")

    def _require_idle(self) -> None:
        self._require_alive()
        if self._runtime.snapshot().state.is_active:
            raise RunError(messages.already_running())


__all__ = ["AutotestService"]
