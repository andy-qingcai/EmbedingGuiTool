"""The one application-layer facade the automation display may talk to.

Widgets depend on :class:`AutotestApi` (a protocol) and receive an
implementation by injection - in production ``AutotestService``, in GUI tests a
fake. The display never touches serial sessions, threads or files; the service
never touches Qt.

Threading contract
------------------
* ``start`` / ``stop`` / ``attach`` / ``detach`` validate synchronously (and
  raise), then the run happens on the ``autotest-worker`` thread. Progress,
  verdicts and transcript lines arrive through the listener.
* Every listener callback runs on the automation worker thread. Callbacks must
  return quickly and must not touch widgets; the display bridges them with a
  queued Qt timer.
* ``snapshot`` / ``results`` / ``subscribe`` are safe from any thread;
  ``shutdown`` stops the worker and is idempotent.
"""

from __future__ import annotations

from collections.abc import Callable
from typing import Protocol, runtime_checkable

from egt.shared.sources import SourcePort
from egt.tools.autotest.application.dtos import (
    RunSnapshot,
    SourceChoice,
    StepResult,
    TestPlan,
)
from egt.tools.autotest.application.ports import AutotestListener

#: Key under which a composition root may publish the automation api in ToolHost.get_service.
SERVICE_KEY = "egt.autotest.api"

Unsubscribe = Callable[[], None]


@runtime_checkable
class AutotestApi(Protocol):
    """Use cases of the production-test context, as seen by the display."""

    def list_sessions(self) -> list[SourceChoice]:
        """Alive serial sessions this tool may attach to."""

    def list_serial_ports(self) -> list[SourcePort]: ...

    def is_endpoint_busy(self, endpoint: str) -> bool: ...

    def open_serial(
        self, endpoint: str, *, baudrate: int = 115200, label: str | None = None
    ) -> str:
        """Open a session through the serial service and attach to it.

        The session records to disk like any serial session. It is closed by
        this tool when it detaches or shuts down; a session that was merely
        attached is left alone.
        """

    def attach(self, session_id: str) -> None:
        """Use an existing serial session; the serial tool keeps ownership."""

    def detach(self, *, force: bool = False) -> None:
        """Stop using the current session; an owned one is closed.

        ``force`` stops a running plan first (used when the pane closes mid-run);
        the normal path refuses to detach while a run is active.
        """

    def load_plan(self, text: str) -> TestPlan:
        """Validate and return a plan; raises ``PlanError`` with a Chinese message."""

    def start(self, plan_text: str, *, repeat: int = 1, stop_on_fail: bool = True) -> None:
        """Validate and start a run on the current source. Raises when idle cannot start."""

    def stop(self) -> None:
        """Ask the run to stop; idempotent."""

    def snapshot(self) -> RunSnapshot: ...

    def results(self) -> tuple[StepResult, ...]: ...

    def subscribe(self, listener: AutotestListener) -> Unsubscribe: ...

    def shutdown(self, timeout_s: float = 3.0) -> None:
        """Stop the worker, close an owned session. Idempotent."""
