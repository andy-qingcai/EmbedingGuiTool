"""The automation worker: one run at a time, on its own ``autotest-worker`` thread.

The worker owns the plan execution state, the per-step response buffer and the
report writer. The GUI only posts commands; serial bytes arrive through the
listener (on the serial tool's worker threads) and are only enqueued here. A
bounded pending-event count keeps a chatty device from growing memory without
limit; drops are counted and shown.

Stopping is cooperative: the wait loops poll the command queue, so ``stop``
and ``shutdown`` are handled even while a step is waiting for a reply.
"""

from __future__ import annotations

import logging
import queue
import threading
from collections import deque
from collections.abc import Callable
from dataclasses import dataclass, replace

from egt.shared.clock import Clock, SystemClock
from egt.tools.autotest.application import messages
from egt.tools.autotest.application.dtos import (
    RunSnapshot,
    RunState,
    SerialDirection,
    TranscriptEntry,
)
from egt.tools.autotest.application.ports import (
    AutotestListener,
    ReportFactory,
    ReportPort,
    SerialAutomationPort,
    SerialEvent,
    SerialEventListener,
)
from egt.tools.autotest.domain.matching import ResponseBuffer
from egt.tools.autotest.domain.plan import IfStep, RepeatStep, Step, StepSpec, TestPlan
from egt.tools.autotest.domain.report import RunSummary, StepResult, Verdict
from egt.tools.autotest.domain.variables import (
    SavedValue,
    ValueFormatError,
    check_assertions,
    condition_holds,
    extract_value,
    parse_hex_template,
    substitute_hex,
    substitute_text,
)

_LOG = logging.getLogger(__name__)

MAX_RESULTS = 10_000
MAX_PENDING_EVENTS = 4096
_POLL_S = 0.02


@dataclass(frozen=True, slots=True)
class _Attach:
    session_id: str
    label: str


@dataclass(frozen=True, slots=True)
class _Detach:
    pass


@dataclass(frozen=True, slots=True)
class _Start:
    plan: TestPlan
    plan_text: str
    repeat: int
    stop_on_fail: bool


@dataclass(frozen=True, slots=True)
class _Stop:
    pass


@dataclass(frozen=True, slots=True)
class _Shutdown:
    pass


@dataclass(frozen=True, slots=True)
class _Serial:
    event: SerialEvent


@dataclass(slots=True)
class _RunContext:
    plan: TestPlan
    iteration: int
    source_id: str
    report: ReportPort
    variables: dict[str, SavedValue]
    stop_on_fail: bool
    passed: int = 0
    failed: int = 0
    executed: int = 0


class _StopRun(Exception):
    """Internal: a stop/shutdown request unwound the current run."""


class _FailStop(Exception):
    """Internal: ``stop_on_fail`` ended the run after a recorded failure."""


class AutotestRuntime(SerialEventListener):
    """The ``autotest-worker`` thread and the state it exclusively owns."""

    def __init__(
        self,
        port: SerialAutomationPort,
        report_factory: ReportFactory,
        *,
        clock: Clock | None = None,
    ) -> None:
        self._port = port
        self._report_factory = report_factory
        self._clock = clock if clock is not None else SystemClock()
        self._queue: queue.Queue[object] = queue.Queue()
        self._lock = threading.Lock()
        self._listeners: list[AutotestListener] = []
        self._snapshot = RunSnapshot()
        self._results: deque[StepResult] = deque(maxlen=MAX_RESULTS)
        self._dropped_results = 0
        self._dropped_events = 0
        self._shutdown = threading.Event()
        self._thread = threading.Thread(
            target=self._loop, name="autotest-worker", daemon=True
        )
        self._thread.start()

    # ---- SerialEventListener (serial worker threads) ---------------------------

    def on_serial_event(self, event: SerialEvent) -> None:
        """Enqueue only; a chatty device must not block its own serial worker."""
        if self._shutdown.is_set():
            return
        if self._queue.qsize() >= MAX_PENDING_EVENTS:
            with self._lock:
                self._dropped_events += 1
            return
        self._queue.put(_Serial(event))

    # ---- commands (GUI thread) -------------------------------------------------

    def attach(self, session_id: str, label: str) -> None:
        self._queue.put(_Attach(session_id, label))

    def detach(self) -> None:
        self._queue.put(_Detach())

    def start(self, plan: TestPlan, plan_text: str, *, repeat: int, stop_on_fail: bool) -> None:
        self._queue.put(_Start(plan, plan_text, repeat, stop_on_fail))

    def stop(self) -> None:
        self._queue.put(_Stop())

    def shutdown(self, timeout_s: float = 3.0) -> None:
        self._shutdown.set()
        self._queue.put(_Shutdown())
        if self._thread.is_alive():
            self._thread.join(timeout_s)

    # ---- observation -----------------------------------------------------------

    def snapshot(self) -> RunSnapshot:
        with self._lock:
            return self._snapshot

    def results(self) -> tuple[StepResult, ...]:
        with self._lock:
            return tuple(self._results)

    def subscribe(self, listener: AutotestListener) -> Callable[[], None]:
        with self._lock:
            self._listeners.append(listener)

        def _unsubscribe() -> None:
            with self._lock:
                try:
                    self._listeners.remove(listener)
                except ValueError:
                    pass

        return _unsubscribe

    # ---- worker ------------------------------------------------------------------

    def _loop(self) -> None:
        while not self._shutdown.is_set():
            item = self._queue.get()
            if isinstance(item, _Shutdown):
                break
            if isinstance(item, _Attach):
                self._set_snapshot(source_id=item.session_id, source_label=item.label)
            elif isinstance(item, _Detach):
                self._set_snapshot(source_id=None, source_label=None)
            elif isinstance(item, _Start):
                self._run(item)
            # _Stop / _Serial while idle: nothing to stop, nothing to match.

    def _run(self, start: _Start) -> None:
        plan = start.plan
        source_id = self.snapshot().source_id
        if source_id is None:
            self._set_snapshot(state=RunState.ERROR, error=messages.no_source())
            return
        report: ReportPort | None = None
        try:
            report = self._report_factory()
            report.begin(plan, start.plan_text)
        except Exception as exc:  # noqa: BLE001 - a report that cannot start stops the run
            _LOG.exception("autotest: report cannot start")
            if report is not None:
                try:
                    report.abort(str(exc))
                except Exception:  # noqa: BLE001 - the run is already failing
                    _LOG.exception("autotest: report abort failed")
            self._set_snapshot(state=RunState.ERROR, error=messages.report_failed(str(exc)))
            return

        assert report is not None
        with self._lock:
            self._results.clear()
            self._dropped_results = 0
            self._dropped_events = 0
        started_ns = self._clock.now_ns()
        total_actions = _count_actions(plan.steps)
        stopped = False
        stopped_early = False
        error: str | None = None
        context = _RunContext(
            plan=plan,
            iteration=1,
            source_id=source_id,
            report=report,
            variables={},
            stop_on_fail=start.stop_on_fail,
        )
        self._set_snapshot(
            state=RunState.RUNNING,
            plan_name=plan.name,
            iteration=1,
            total_iterations=start.repeat,
            step_index=0,
            total_steps=total_actions,
            current_step="",
            passed=0,
            failed=0,
            skipped=0,
            error=None,
            report_dir=report.directory,
            started_ns=started_ns,
            finished_ns=0,
            dropped_results=0,
            dropped_events=0,
        )
        try:
            for iteration in range(1, start.repeat + 1):
                context.iteration = iteration
                self._set_snapshot(iteration=iteration)
                self._execute_block(plan.steps, context, "")
        except _FailStop:
            stopped_early = True
        except _StopRun:
            stopped = True
            stopped_early = True
        except Exception as exc:  # noqa: BLE001 - one bad step must not kill the worker
            _LOG.exception("autotest: run failed")
            error = str(exc)
            stopped_early = True
        planned = total_actions * start.repeat
        skipped = max(0, planned - context.executed) if stopped_early else 0
        finished_ns = self._clock.now_ns()
        summary = RunSummary(
            plan_name=plan.name,
            started_ns=started_ns,
            finished_ns=finished_ns,
            passed=context.passed,
            failed=context.failed,
            skipped=skipped,
            report_dir=report.directory,
        )
        try:
            if error is not None:
                report.abort(error)
            report.finish(summary)
        except Exception as exc:  # noqa: BLE001 - the report failure is the error to show
            _LOG.exception("autotest: report cannot finish")
            error = messages.report_failed(str(exc))
        state = RunState.ERROR if error else (RunState.STOPPED if stopped else RunState.FINISHED)
        self._set_snapshot(
            state=state,
            error=error,
            passed=context.passed,
            failed=context.failed,
            skipped=skipped,
            finished_ns=finished_ns,
            current_step="",
        )

    def _execute_block(self, steps: tuple[Step, ...], context: _RunContext, prefix: str) -> None:
        """Run nested steps in order; blocks recurse, actions produce results."""
        for index, step in enumerate(steps):
            path = f"{prefix}{index + 1}"
            if isinstance(step, StepSpec):
                self._set_snapshot(step_index=context.executed, current_step=step.name)
                result = self._execute_action(step, context, path)
                self._record(result)
                context.report.append(result)
                context.executed += 1
                if result.verdict is Verdict.PASS:
                    context.passed += 1
                else:
                    context.failed += 1
                self._set_snapshot(
                    passed=context.passed,
                    failed=context.failed,
                    step_index=context.executed,
                )
                if (
                    result.verdict is Verdict.FAIL
                    and context.stop_on_fail
                    and not step.continue_on_fail
                ):
                    raise _FailStop
            elif isinstance(step, IfStep):
                self._set_snapshot(current_step=step.name)
                condition = condition_holds(step.condition, context.variables)
                branch = step.then_steps if condition else step.else_steps
                label = "then" if branch is step.then_steps else "else"
                self._execute_block(branch, context, f"{path}.{label}.")
            else:
                assert isinstance(step, RepeatStep)
                self._set_snapshot(current_step=step.name)
                if step.times is not None:
                    iteration_range = range(1, step.times + 1)
                else:
                    assert step.while_condition is not None
                    iteration_range = range(1, step.max_iterations + 1)
                for loop_no in iteration_range:
                    if step.while_condition is not None and not condition_holds(
                        step.while_condition, context.variables
                    ):
                        break
                    self._execute_block(step.steps, context, f"{path}.{loop_no}.")
                    if step.interval_s > 0:
                        self._delay(step.interval_s, context.source_id, context.report)
                else:
                    if step.while_condition is not None and condition_holds(
                        step.while_condition, context.variables
                    ):
                        raise RuntimeError(
                            f"循环「{step.name}」超过 max_iterations={step.max_iterations}"
                        )

    def _execute_action(
        self, step: StepSpec, context: _RunContext, path: str
    ) -> StepResult:
        try:
            payload = self._resolve_send(step, context)
        except Exception as exc:  # noqa: BLE001 - a bad template fails this step
            message = f"步骤「{step.name}」发送内容无法解析：{exc}"
            self._transcript(SerialDirection.SYS, message.encode("utf-8"), context.report)
            return StepResult(
                context.iteration,
                0,
                step.name,
                Verdict.FAIL,
                1,
                0,
                b"",
                b"",
                message,
                path,
            )
        attempts = 0
        last_received = b""
        last_error: str | None = None
        started_all = self._clock.monotonic_ns()
        for attempt in range(1, step.retries + 2):
            attempts = attempt
            if attempt == 1 and step.delay_s > 0:
                self._delay(step.delay_s, context.source_id, context.report)
            buffer = ResponseBuffer(step, context.plan.encoding)
            if payload:
                try:
                    self._port.send(context.source_id, payload)
                except Exception as exc:  # noqa: BLE001 - a dead session fails this step
                    last_error = messages.send_failed(step.name, str(exc))
                    self._transcript(
                        SerialDirection.SYS, last_error.encode("utf-8"), context.report
                    )
                    return StepResult(
                        context.iteration,
                        0,
                        step.name,
                        Verdict.FAIL,
                        attempts,
                        self._elapsed_ms(started_all),
                        payload,
                        b"",
                        last_error,
                        path,
                    )
                self._transcript(SerialDirection.TX, payload, context.report)
            if not step.has_expectation:
                return StepResult(
                    context.iteration,
                    0,
                    step.name,
                    Verdict.PASS,
                    attempts,
                    self._elapsed_ms(started_all),
                    payload,
                    b"",
                    None,
                    path,
                )
            required = 0
            if step.save is not None and step.save.hex_offset is not None:
                required = step.save.hex_offset + (step.save.hex_length or 0)
            matched = self._wait_for_match(
                step,
                context.plan.encoding,
                context.source_id,
                buffer,
                context.report,
                required_bytes=required,
            )
            last_received = buffer.data
            if matched:
                try:
                    self._save_and_check(step, last_received, context)
                except ValueFormatError as exc:
                    last_error = f"步骤「{step.name}」保存/断言失败：{exc}"
                    self._transcript(
                        SerialDirection.SYS, last_error.encode("utf-8"), context.report
                    )
                    if attempt <= step.retries:
                        continue
                    return StepResult(
                        context.iteration,
                        0,
                        step.name,
                        Verdict.FAIL,
                        attempts,
                        self._elapsed_ms(started_all),
                        payload,
                        last_received,
                        last_error,
                        path,
                    )
                return StepResult(
                    context.iteration,
                    0,
                    step.name,
                    Verdict.PASS,
                    attempts,
                    self._elapsed_ms(started_all),
                    payload,
                    last_received,
                    None,
                    path,
                )
            last_error = (
                messages.response_too_large(step.name)
                if buffer.overflowed
                else f"步骤「{step.name}」等待回复超时（{int(step.timeout_s * 1000)} ms）"
            )
            self._transcript(SerialDirection.SYS, last_error.encode("utf-8"), context.report)
        return StepResult(
            context.iteration,
            0,
            step.name,
            Verdict.FAIL,
            attempts,
            self._elapsed_ms(started_all),
            payload,
            last_received,
            last_error,
            path,
        )

    def _resolve_send(self, step: StepSpec, context: _RunContext) -> bytes:
        if step.send is not None:
            return step.send
        if step.send_text is not None:
            text = substitute_text(step.send_text, context.variables)
            try:
                return text.encode(context.plan.encoding)
            except UnicodeEncodeError as exc:
                raise ValueFormatError(
                    f"发送文本无法用 {context.plan.encoding} 编码：{exc}"
                ) from exc
        if step.send_hex is not None:
            return parse_hex_template(substitute_hex(step.send_hex, context.variables))
        return b""

    def _save_and_check(
        self, step: StepSpec, received: bytes, context: _RunContext
    ) -> None:
        if step.save is None:
            return
        value = extract_value(step.save, received, context.plan.encoding)
        if step.assertions is not None:
            check_assertions(
                step.save,
                value,
                step.assertions.minimum,
                step.assertions.maximum,
                step.assertions.equals,
            )
        context.variables[step.save.name] = value

    def _wait_for_match(
        self,
        step: StepSpec,
        encoding: str,
        source_id: str,
        buffer: ResponseBuffer,
        report: ReportPort,
        *,
        required_bytes: int = 0,
    ) -> bool:
        deadline = self._clock.monotonic_ns() + int(step.timeout_s * 1_000_000_000)
        while True:
            remaining_s = (deadline - self._clock.monotonic_ns()) / 1_000_000_000
            if remaining_s <= 0:
                return buffer.matches() and len(buffer.data) >= required_bytes
            item = self._next_item(min(_POLL_S, remaining_s))
            if isinstance(item, _Serial):
                if self._consume(item.event, source_id, buffer, report, encoding):
                    if len(buffer.data) >= required_bytes:
                        return True
            elif isinstance(item, _Stop):
                raise _StopRun
            elif isinstance(item, _Shutdown):
                self._shutdown.set()
                raise _StopRun

    def _delay(self, seconds: float, source_id: str, report: ReportPort) -> None:
        deadline = self._clock.monotonic_ns() + int(seconds * 1_000_000_000)
        while True:
            remaining_s = (deadline - self._clock.monotonic_ns()) / 1_000_000_000
            if remaining_s <= 0:
                return
            item = self._next_item(min(_POLL_S, remaining_s))
            if isinstance(item, _Serial):
                # Record what arrived during the delay, but do not match it: the
                # next step starts with a clean response buffer.
                self._consume(item.event, source_id, None, report, "utf-8")
            elif isinstance(item, _Stop):
                raise _StopRun
            elif isinstance(item, _Shutdown):
                self._shutdown.set()
                raise _StopRun

    def _next_item(self, timeout_s: float) -> object | None:
        try:
            return self._queue.get(timeout=timeout_s)
        except queue.Empty:
            return None

    def _consume(
        self,
        event: SerialEvent,
        source_id: str,
        buffer: ResponseBuffer | None,
        report: ReportPort,
        encoding: str,
    ) -> bool:
        if event.session_id != source_id:
            return False
        self._transcript(event.direction, event.data, report, wall_ns=event.wall_ns)
        if buffer is not None and event.direction is SerialDirection.RX:
            return buffer.feed(event.data)
        return False

    # ---- reporting ---------------------------------------------------------------

    def _record(self, result: StepResult) -> None:
        with self._lock:
            if len(self._results) == self._results.maxlen:
                self._dropped_results += 1
            self._results.append(result)
        for listener in self._listeners_snapshot():
            try:
                listener.on_result(result)
            except Exception:  # noqa: BLE001 - a listener must not kill the run
                _LOG.exception("autotest: result listener failed")

    def _transcript(
        self,
        direction: SerialDirection,
        data: bytes,
        report: ReportPort,
        *,
        wall_ns: int | None = None,
    ) -> None:
        entry = TranscriptEntry(
            wall_ns=self._clock.now_ns() if wall_ns is None else wall_ns,
            direction=direction,
            data=bytes(data),
        )
        try:
            report.transcript(entry)
        except Exception:  # noqa: BLE001 - a transcript failure is reported, not fatal
            _LOG.exception("autotest: transcript write failed")
        for listener in self._listeners_snapshot():
            try:
                listener.on_transcript(entry)
            except Exception:  # noqa: BLE001 - a listener must not kill the run
                _LOG.exception("autotest: transcript listener failed")

    def _elapsed_ms(self, started_ns: int) -> int:
        return max(0, (self._clock.monotonic_ns() - started_ns) // 1_000_000)

    # ---- snapshot ----------------------------------------------------------------

    def _set_snapshot(self, **changes: object) -> None:
        with self._lock:
            changes.setdefault("dropped_results", self._dropped_results)
            changes.setdefault("dropped_events", self._dropped_events)
            self._snapshot = replace(
                self._snapshot,
                revision=self._snapshot.revision + 1,
                **changes,  # type: ignore[arg-type]
            )
            snapshot = self._snapshot
        for listener in self._listeners_snapshot():
            try:
                listener.on_snapshot(snapshot)
            except Exception:  # noqa: BLE001 - a listener must not kill the run
                _LOG.exception("autotest: snapshot listener failed")

    def _listeners_snapshot(self) -> tuple[AutotestListener, ...]:
        with self._lock:
            return tuple(self._listeners)


def _count_actions(steps: tuple[Step, ...]) -> int:
    total = 0
    for step in steps:
        if isinstance(step, StepSpec):
            total += 1
        elif isinstance(step, IfStep):
            total += _count_actions(step.then_steps) + _count_actions(step.else_steps)
        else:
            total += _count_actions(step.steps)
    return total
