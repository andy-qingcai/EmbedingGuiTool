"""Outbound ports of the automation context (implemented in infrastructure).

The runtime knows a serial session only as a byte pipe: list sessions, send
bytes, receive events. Which serial tool owns the port, and how the report is
stored, stays outside the application layer.
"""

from __future__ import annotations

from collections.abc import Callable
from dataclasses import dataclass
from typing import Protocol, runtime_checkable

from egt.shared.sources import SourcePort
from egt.tools.autotest.application.dtos import (
    RunSnapshot,
    SerialDirection,
    SourceChoice,
    TranscriptEntry,
)
from egt.tools.autotest.domain.plan import TestPlan
from egt.tools.autotest.domain.report import RunSummary, StepResult

Unsubscribe = Callable[[], None]


@runtime_checkable
class AutotestListener(Protocol):
    """Observer of a run. Every callback runs on the automation worker thread."""

    def on_snapshot(self, snapshot: RunSnapshot) -> None: ...

    def on_result(self, result: StepResult) -> None: ...

    def on_transcript(self, entry: TranscriptEntry) -> None: ...


@dataclass(frozen=True, slots=True)
class SerialEvent:
    """One record from the serial tool, already reduced to what a plan needs."""

    session_id: str
    direction: SerialDirection
    data: bytes
    wall_ns: int


@runtime_checkable
class SerialEventListener(Protocol):
    """Called on a serial session worker thread; must only enqueue."""

    def on_serial_event(self, event: SerialEvent) -> None: ...


@runtime_checkable
class SerialAutomationPort(Protocol):
    """The serial tool's facade, narrowed to the automation use cases."""

    def sessions(self) -> list[SourceChoice]: ...

    def list_ports(self) -> list[SourcePort]: ...

    def is_endpoint_busy(self, endpoint: str) -> bool: ...

    def open(self, endpoint: str, *, baudrate: int = 115200, label: str | None = None) -> str: ...

    def close(self, session_id: str) -> None: ...

    def send(self, session_id: str, payload: bytes) -> int: ...

    def subscribe(self, listener: SerialEventListener) -> Unsubscribe: ...


@runtime_checkable
class ReportPort(Protocol):
    """Where one run's plan, verdicts and transcript land.

    Every method is called on the automation worker thread, one run at a time.
    """

    @property
    def directory(self) -> str: ...

    def begin(self, plan: TestPlan, plan_text: str) -> None: ...

    def append(self, result: StepResult) -> None: ...

    def transcript(self, entry: TranscriptEntry) -> None: ...

    def finish(self, summary: RunSummary) -> None: ...

    def abort(self, reason: str) -> None: ...


ReportFactory = Callable[[], ReportPort]
