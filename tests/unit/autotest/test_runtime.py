"""The automation worker: verdicts, retries, stop/repeat, report lifecycle."""

from __future__ import annotations

import json
import time
from collections.abc import Callable

import pytest

from egt.tools.autotest.application.dtos import RunState, SerialDirection, SourceChoice
from egt.tools.autotest.application.ports import SerialEvent
from egt.tools.autotest.application.runtime import AutotestRuntime
from egt.tools.autotest.domain.plan import parse_plan


def _plan(*steps: dict, name: str = "demo") -> tuple[str, object]:
    text = json.dumps({"name": name, "steps": list(steps)}, ensure_ascii=False)
    return text, parse_plan(text)


def _wait(runtime: AutotestRuntime, state: RunState, timeout: float = 3.0) -> None:
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        if runtime.snapshot().state is state:
            return
        time.sleep(0.01)
    raise AssertionError(f"state is {runtime.snapshot().state}, wanted {state}")


class FakePort:
    def __init__(self) -> None:
        self.sent: list[bytes] = []
        self.listeners: list[object] = []
        self.on_send: Callable[[bytes], None] | None = None
        self.sessions_list = [SourceChoice("s1", "模拟口", True)]

    def sessions(self) -> list[SourceChoice]:
        return self.sessions_list

    def list_ports(self):  # noqa: ANN201
        return []

    def is_endpoint_busy(self, endpoint: str) -> bool:
        return False

    def open(self, endpoint: str, *, baudrate: int = 115200, label=None) -> str:  # noqa: ANN001
        return "s1"

    def close(self, session_id: str) -> None:
        pass

    def send(self, session_id: str, payload: bytes) -> int:
        self.sent.append(payload)
        if self.on_send is not None:
            self.on_send(payload)
        return len(payload)

    def subscribe(self, listener) -> Callable[[], None]:  # noqa: ANN001
        self.listeners.append(listener)
        return lambda: self.listeners.remove(listener)

    def emit(self, data: bytes, *, direction: SerialDirection = SerialDirection.RX) -> None:
        event = SerialEvent("s1", direction, data, 1)
        for listener in list(self.listeners):
            listener.on_serial_event(event)

    def emit_other(self, data: bytes) -> None:
        event = SerialEvent("other", SerialDirection.RX, data, 1)
        for listener in list(self.listeners):
            listener.on_serial_event(event)


class FakeReport:
    def __init__(self, *, fail_begin: bool = False) -> None:
        self.fail_begin = fail_begin
        self.directory = "fake-report"
        self.results = []
        self.entries = []
        self.summary = None
        self.aborted = None

    def begin(self, plan, plan_text) -> None:  # noqa: ANN001
        if self.fail_begin:
            raise OSError("disk full")

    def append(self, result) -> None:  # noqa: ANN001
        self.results.append(result)

    def transcript(self, entry) -> None:  # noqa: ANN001
        self.entries.append(entry)

    def abort(self, reason: str) -> None:
        self.aborted = reason

    def finish(self, summary) -> None:  # noqa: ANN001
        self.summary = summary


@pytest.fixture()
def runtime():
    port = FakePort()
    reports: list[FakeReport] = []

    def factory() -> FakeReport:
        report = FakeReport()
        reports.append(report)
        return report

    rt = AutotestRuntime(port, factory)
    off = port.subscribe(rt)
    rt.attach("s1", "模拟口")
    try:
        yield rt, port, reports
    finally:
        off()
        rt.shutdown()


def test_a_matching_reply_passes_and_is_recorded(runtime) -> None:
    rt, port, reports = runtime
    text, plan = _plan({"name": "握手", "send": "AT", "expect": "OK", "timeout_ms": 500})
    port.on_send = lambda _payload: port.emit(b"OK")
    rt.start(plan, text, repeat=1, stop_on_fail=True)
    _wait(rt, RunState.FINISHED)

    result = rt.results()[0]
    assert result.verdict.value == "PASS"
    assert result.sent == b"AT" and result.received == b"OK"
    assert reports[0].summary.passed == 1
    assert [entry.direction for entry in reports[0].entries] == [
        SerialDirection.TX,
        SerialDirection.RX,
    ]


def test_a_missing_reply_fails_after_the_timeout(runtime) -> None:
    rt, _port, _reports = runtime
    text, plan = _plan({"name": "握手", "send": "AT", "expect": "OK", "timeout_ms": 30})
    rt.start(plan, text, repeat=1, stop_on_fail=True)
    _wait(rt, RunState.FINISHED)
    result = rt.results()[0]
    assert result.verdict.value == "FAIL"
    assert "超时" in (result.error or "")


def test_a_retry_resends_until_the_reply_arrives(runtime) -> None:
    rt, port, _reports = runtime
    text, plan = _plan(
        {"name": "握手", "send": "AT", "expect": "OK", "timeout_ms": 30, "retries": 1}
    )
    calls = []

    def on_send(_payload: bytes) -> None:
        calls.append(1)
        if len(calls) == 2:
            port.emit(b"OK")

    port.on_send = on_send
    rt.start(plan, text, repeat=1, stop_on_fail=True)
    _wait(rt, RunState.FINISHED)
    result = rt.results()[0]
    assert result.verdict.value == "PASS" and result.attempts == 2
    assert len(port.sent) == 2


def test_stop_ends_a_waiting_run_and_counts_the_rest_as_skipped(runtime) -> None:
    rt, _port, reports = runtime
    text, plan = _plan({"name": "等", "send": "AT", "expect": "NEVER", "timeout_ms": 5000})
    rt.start(plan, text, repeat=1, stop_on_fail=True)
    _wait(rt, RunState.RUNNING)
    rt.stop()
    _wait(rt, RunState.STOPPED)
    assert rt.snapshot().skipped == 1
    assert reports[0].summary.skipped == 1


def test_stop_on_fail_skips_the_rest_of_every_iteration(runtime) -> None:
    rt, _port, reports = runtime
    text, plan = _plan(
        {"name": "失败", "send": "A", "expect": "OK", "timeout_ms": 20},
        {"name": "后续", "send": "B", "expect": "OK", "timeout_ms": 20},
    )
    rt.start(plan, text, repeat=2, stop_on_fail=True)
    _wait(rt, RunState.FINISHED)
    snapshot = rt.snapshot()
    assert (snapshot.passed, snapshot.failed, snapshot.skipped) == (0, 1, 3)
    assert len(rt.results()) == 1
    assert reports[0].summary.skipped == 3


def test_continue_on_fail_keeps_going(runtime) -> None:
    rt, port, _reports = runtime
    text, plan = _plan(
        {"name": "失败", "send": "A", "expect": "OK", "timeout_ms": 20, "continue_on_fail": True},
        {"name": "后续", "send": "B", "expect": "OK", "timeout_ms": 200},
    )
    port.on_send = lambda payload: port.emit(b"OK") if payload == b"B" else None
    rt.start(plan, text, repeat=1, stop_on_fail=True)
    _wait(rt, RunState.FINISHED)
    assert (rt.snapshot().passed, rt.snapshot().failed) == (1, 1)


def test_repeat_runs_the_whole_plan_again(runtime) -> None:
    rt, port, _reports = runtime
    text, plan = _plan({"name": "握手", "send": "AT", "expect": "OK", "timeout_ms": 200})
    port.on_send = lambda _payload: port.emit(b"OK")
    rt.start(plan, text, repeat=2, stop_on_fail=True)
    _wait(rt, RunState.FINISHED)
    assert len(rt.results()) == 2
    assert rt.snapshot().passed == 2


def test_a_receive_only_step_waits_for_unsolicited_data(runtime) -> None:
    rt, port, _reports = runtime
    text, plan = _plan({"name": "启动", "expect": "READY", "timeout_ms": 500})
    rt.start(plan, text, repeat=1, stop_on_fail=True)
    _wait(rt, RunState.RUNNING)
    port.emit(b"READY")
    _wait(rt, RunState.FINISHED)
    assert rt.results()[0].verdict.value == "PASS"


def test_events_from_another_session_are_ignored(runtime) -> None:
    rt, port, _reports = runtime
    text, plan = _plan({"name": "握手", "send": "AT", "expect": "OK", "timeout_ms": 80})
    rt.start(plan, text, repeat=1, stop_on_fail=True)
    _wait(rt, RunState.RUNNING)
    port.emit_other(b"OK")
    _wait(rt, RunState.FINISHED)
    assert rt.results()[0].verdict.value == "FAIL"


def test_a_report_that_cannot_start_is_an_error_not_a_run(runtime) -> None:
    rt, port, _reports = runtime
    port.on_send = lambda _payload: port.emit(b"OK")
    rt._report_factory = lambda: FakeReport(fail_begin=True)  # noqa: SLF001
    text, plan = _plan({"name": "握手", "send": "AT", "expect": "OK", "timeout_ms": 100})
    rt.start(plan, text, repeat=1, stop_on_fail=True)
    _wait(rt, RunState.ERROR)
    assert "报告" in (rt.snapshot().error or "")


def test_a_new_run_starts_with_a_clean_result_list(runtime) -> None:
    rt, port, _reports = runtime
    port.on_send = lambda _payload: port.emit(b"OK")
    text, plan = _plan({"name": "握手", "send": "AT", "expect": "OK", "timeout_ms": 200})
    rt.start(plan, text, repeat=1, stop_on_fail=True)
    _wait(rt, RunState.FINISHED)
    assert len(rt.results()) == 1
    rt.start(plan, text, repeat=1, stop_on_fail=True)
    _wait(rt, RunState.FINISHED)
    assert len(rt.results()) == 1


def _run_plan(rt: AutotestRuntime, text: str, repeat: int = 1) -> None:
    rt.start(parse_plan(text), text, repeat=repeat, stop_on_fail=True)
    _wait(rt, RunState.FINISHED)


def test_a_read_value_can_be_written_in_the_next_command(runtime) -> None:
    rt, port, _reports = runtime

    def on_send(payload: bytes) -> None:
        if payload == b"\x01\x03":
            port.emit(b"\x01\x03\x00\x64")

    port.on_send = on_send
    text = json.dumps(
        {
            "steps": [
                {
                    "name": "读",
                    "send_hex": "01 03",
                    "expect_hex": "01 03",
                    "save": "v",
                    "save_hex": "2:2",
                    "save_int": "u16be",
                    "min": 100,
                    "max": 100,
                },
                {"name": "写", "send_hex": "01 06 {{v}}"},
            ]
        }
    )
    _run_plan(rt, text)
    assert port.sent == [b"\x01\x03", b"\x01\x06\x00\x64"]
    assert [result.verdict.value for result in rt.results()] == ["PASS", "PASS"]


def test_an_out_of_range_value_fails_and_retries(runtime) -> None:
    rt, port, _reports = runtime
    replies = [b"\x01\x03\x00\x32", b"\x01\x03\x00\x64"]
    calls = []

    def on_send(_payload: bytes) -> None:
        port.emit(replies[min(len(calls), 1)])
        calls.append(1)

    port.on_send = on_send
    text = json.dumps(
        {
            "steps": [
                {
                    "name": "读",
                    "send_hex": "01 03",
                    "expect_hex": "01 03",
                    "retries": 1,
                    "save": "v",
                    "save_hex": "2:2",
                    "save_int": "u16be",
                    "min": 100,
                }
            ]
        }
    )
    _run_plan(rt, text)
    result = rt.results()[0]
    assert result.verdict.value == "PASS" and result.attempts == 2
    assert len(port.sent) == 2


def test_an_if_runs_only_the_matching_branch(runtime) -> None:
    rt, port, _reports = runtime

    def on_send(payload: bytes) -> None:
        if payload == b"READ":
            port.emit(b"1")

    port.on_send = on_send
    text = json.dumps(
        {
            "steps": [
                {
                    "name": "读",
                    "send": "READ",
                    "expect": r"\d+",
                    "save": "x",
                    "save_regex": r"(\d+)",
                    "save_int": "u8",
                },
                {
                    "type": "if",
                    "name": "分支",
                    "condition": {"var": "x", "op": "==", "value": 1},
                    "then": [{"name": "是", "send": "A"}],
                    "else": [{"name": "否", "send": "B"}],
                },
            ]
        }
    )
    _run_plan(rt, text)
    assert port.sent == [b"READ", b"A"]
    assert rt.results()[-1].path == "2.then.1"


def test_a_fixed_repeat_runs_its_body_n_times(runtime) -> None:
    rt, port, _reports = runtime
    text = json.dumps(
        {
            "steps": [
                {
                    "type": "repeat",
                    "name": "三次",
                    "times": 3,
                    "steps": [{"name": "发", "send": "X"}],
                }
            ]
        }
    )
    _run_plan(rt, text)
    assert port.sent == [b"X", b"X", b"X"]
    assert [result.path for result in rt.results()] == [
        "1.1.1",
        "1.2.1",
        "1.3.1",
    ]


def test_a_while_loop_stops_when_its_condition_turns_false(runtime) -> None:
    rt, port, _reports = runtime
    replies = [b"3", b"2", b"1", b"0"]
    calls = []

    def on_send(payload: bytes) -> None:
        if payload == b"READ":
            port.emit(replies[min(len(calls), len(replies) - 1)])
            calls.append(1)

    port.on_send = on_send
    text = json.dumps(
        {
            "steps": [
                {
                    "name": "初值",
                    "send": "READ",
                    "expect": r"\d+",
                    "save": "n",
                    "save_regex": r"(\d+)",
                    "save_int": "u8",
                },
                {
                    "type": "repeat",
                    "name": "倒数",
                    "while": {"var": "n", "op": ">", "value": 0},
                    "max_iterations": 10,
                    "steps": [
                        {
                            "name": "读下一个",
                            "send": "READ",
                            "expect": r"\d+",
                            "save": "n",
                            "save_regex": r"(\d+)",
                            "save_int": "u8",
                        }
                    ],
                },
            ]
        }
    )
    _run_plan(rt, text)
    # Initial read + three loop reads (3 -> 2 -> 1 -> 0); the fourth check stops.
    assert len(port.sent) == 4
    assert rt.snapshot().failed == 0


def test_a_save_waits_for_the_value_bytes_after_the_header(runtime) -> None:
    rt, port, _reports = runtime
    import threading

    def on_send(_payload: bytes) -> None:
        port.emit(b"\x01\x03")
        threading.Thread(
            target=lambda: (time.sleep(0.05), port.emit(b"\x00\x64")), daemon=True
        ).start()

    port.on_send = on_send
    text = json.dumps(
        {
            "steps": [
                {
                    "name": "读",
                    "send_hex": "01 03",
                    "expect_hex": "01 03",
                    "timeout_ms": 1000,
                    "save": "v",
                    "save_hex": "2:2",
                    "save_int": "u16be",
                    "equals": 100,
                }
            ]
        }
    )
    _run_plan(rt, text)
    assert rt.results()[0].verdict.value == "PASS"
