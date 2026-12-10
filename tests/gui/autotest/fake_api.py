"""In-memory ``AutotestApi`` for GUI tests - no worker, no serial session.

Listeners are called synchronously on the caller's thread, like the real
runtime calls them from its worker; a test may therefore emit from a
``threading.Thread`` to exercise the bridge. Validation mirrors the service:
``load_plan`` raises the same ``PlanError``, ``attach`` rejects unknown ids,
and ``start`` requires an attached, open session.
"""

from __future__ import annotations

import threading
from dataclasses import replace

from egt.tools.autotest.application.dtos import (
    RunSnapshot,
    RunState,
    SerialDirection,
    SourceChoice,
    StepResult,
    TranscriptEntry,
)
from egt.tools.autotest.application.facade import AutotestListener
from egt.tools.autotest.domain.errors import RunError
from egt.tools.autotest.domain.plan import TestPlan, parse_plan


class FakeAutotestApi:
    def __init__(self) -> None:
        self.sessions_list = [SourceChoice("s1", "模拟口", True)]
        self._snapshot = RunSnapshot()
        self._results: list[StepResult] = []
        self._listeners: list[AutotestListener] = []
        self._lock = threading.RLock()
        self.attached: list[str] = []
        self.detach_calls: list[bool] = []
        self.started: list[tuple[TestPlan, int, bool]] = []
        self.stop_calls = 0
        self.shutdown_calls = 0
        self.attach_error: Exception | None = None
        self.load_error: Exception | None = None
        self.start_error: Exception | None = None

    # ---- test steering ------------------------------------------------------------

    def publish(self, **changes: object) -> RunSnapshot:
        with self._lock:
            self._snapshot = replace(
                self._snapshot, revision=self._snapshot.revision + 1, **changes  # type: ignore[arg-type]
            )
            snapshot = self._snapshot
        for listener in list(self._listeners):
            listener.on_snapshot(snapshot)
        return snapshot

    def emit_result(self, result: StepResult) -> None:
        with self._lock:
            self._results.append(result)
        for listener in list(self._listeners):
            listener.on_result(result)

    def emit_transcript(self, entry: TranscriptEntry) -> None:
        for listener in list(self._listeners):
            listener.on_transcript(entry)

    def finish_run(self, *, passed: int = 0, failed: int = 0, skipped: int = 0) -> None:
        self.publish(
            state=RunState.FINISHED,
            passed=passed,
            failed=failed,
            skipped=skipped,
            finished_ns=2,
        )

    # ---- AutotestApi --------------------------------------------------------------

    def list_sessions(self) -> list[SourceChoice]:
        return list(self.sessions_list)

    def list_serial_ports(self):
        return []

    def is_endpoint_busy(self, endpoint: str) -> bool:
        return False

    def open_serial(self, endpoint: str, *, baudrate: int = 115200, label=None) -> str:  # noqa: ANN001
        session_id = "owned"
        self.sessions_list.append(SourceChoice(session_id, label or endpoint, True))
        self.attach(session_id)
        return session_id

    def attach(self, session_id: str) -> None:
        if self.attach_error is not None:
            raise self.attach_error
        known = {choice.session_id: choice for choice in self.sessions_list}
        choice = known.get(session_id)
        if choice is None:
            raise RunError("请先选择一条串口会话（或打开串口）")
        if not choice.is_open:
            raise RunError(f"串口会话「{choice.label}」不是打开状态")
        if self._snapshot.state.is_active:
            raise RunError("产测正在运行，请先停止")
        self.attached.append(session_id)
        self.publish(source_id=session_id, source_label=choice.label)

    def detach(self, *, force: bool = False) -> None:
        if self._snapshot.state.is_active and not force:
            raise RunError("产测正在运行，请先停止")
        self.detach_calls.append(force)
        self.publish(source_id=None, source_label=None)

    def load_plan(self, text: str) -> TestPlan:
        if self.load_error is not None:
            raise self.load_error
        return parse_plan(text)

    def start(self, plan_text: str, *, repeat: int = 1, stop_on_fail: bool = True) -> None:
        if self.start_error is not None:
            raise self.start_error
        if isinstance(repeat, bool) or not isinstance(repeat, int) or not 1 <= repeat <= 10_000:
            raise RunError("重复次数必须在 1..10000 之间")
        plan = parse_plan(plan_text)
        if self._snapshot.source_id is None:
            raise RunError("请先选择一条串口会话（或打开串口）")
        self.started.append((plan, repeat, stop_on_fail))
        self.publish(
            state=RunState.RUNNING,
            plan_name=plan.name,
            iteration=1,
            total_iterations=repeat,
            step_index=0,
            total_steps=len(plan.steps),
            current_step=plan.steps[0].name,
            passed=0,
            failed=0,
            skipped=0,
            error=None,
            started_ns=1,
            finished_ns=0,
        )

    def stop(self) -> None:
        self.stop_calls += 1
        if self._snapshot.state.is_active:
            self.publish(state=RunState.STOPPED)

    def snapshot(self) -> RunSnapshot:
        return self._snapshot

    def results(self) -> tuple[StepResult, ...]:
        return tuple(self._results)

    def subscribe(self, listener: AutotestListener):
        self._listeners.append(listener)
        return lambda: self._listeners.remove(listener)

    def shutdown(self, timeout_s: float = 3.0) -> None:
        self.shutdown_calls += 1


def transcript_line(
    text: str, direction: SerialDirection = SerialDirection.SYS
) -> TranscriptEntry:
    return TranscriptEntry(
        wall_ns=1_700_000_000_000_000_000, direction=direction, data=text.encode()
    )
