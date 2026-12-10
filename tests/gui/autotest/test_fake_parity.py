"""``FakeAutotestApi`` against ``AutotestService``: the same request, the same refusal."""

from __future__ import annotations

import json
import time

import pytest
from tests.gui.autotest.fake_api import FakeAutotestApi

from egt.tools.autotest.application.dtos import RunState, SerialDirection, SourceChoice
from egt.tools.autotest.application.ports import SerialEvent
from egt.tools.autotest.application.service import AutotestService

pytestmark = pytest.mark.gui


def outcome(call) -> str:  # noqa: ANN001 - the class name is the observation
    try:
        call()
    except Exception as exc:  # noqa: BLE001
        return type(exc).__name__
    return "ok"


class _Port:
    def __init__(self) -> None:
        self.sessions_list = [SourceChoice("s1", "模拟口", True)]
        self.listeners: list[object] = []

    def sessions(self):
        return self.sessions_list

    def list_ports(self):
        return []

    def is_endpoint_busy(self, endpoint: str) -> bool:
        return False

    def open(self, endpoint: str, *, baudrate: int = 115200, label=None) -> str:  # noqa: ANN001
        return "s1"

    def close(self, session_id: str) -> None:
        pass

    def send(self, session_id: str, payload: bytes) -> int:
        return len(payload)

    def subscribe(self, listener):  # noqa: ANN001
        self.listeners.append(listener)
        return lambda: self.listeners.remove(listener)

    def emit(self, data: bytes) -> None:
        for listener in list(self.listeners):
            listener.on_serial_event(SerialEvent("s1", SerialDirection.RX, data, 1))


class _Report:
    directory = "r"

    def begin(self, plan, text) -> None:  # noqa: ANN001
        pass

    def append(self, result) -> None:  # noqa: ANN001
        pass

    def transcript(self, entry) -> None:  # noqa: ANN001
        pass

    def finish(self, summary) -> None:  # noqa: ANN001
        pass

    def abort(self, reason: str) -> None:
        pass


def _plan(expect: str = "OK", timeout: int = 5000) -> str:
    return json.dumps(
        {"steps": [{"name": "s", "send": "AT", "expect": expect, "timeout_ms": timeout}]}
    )


def _real() -> AutotestService:
    return AutotestService(_Port(), _Report)


def _wait_running(service: AutotestService) -> None:
    deadline = time.monotonic() + 3
    while time.monotonic() < deadline:
        if service.snapshot().state is RunState.RUNNING:
            return
        time.sleep(0.01)
    raise AssertionError("run did not start")


def test_an_invalid_plan_is_the_same_error() -> None:
    service = _real()
    fake = FakeAutotestApi()
    try:
        assert outcome(lambda: service.load_plan("{")) == outcome(lambda: fake.load_plan("{"))
        assert outcome(lambda: service.load_plan("{")) == "PlanError"
    finally:
        service.shutdown()


def test_attaching_an_unknown_session_is_the_same_error() -> None:
    service = _real()
    fake = FakeAutotestApi()
    try:
        assert outcome(lambda: service.attach("ghost")) == outcome(lambda: fake.attach("ghost"))
        assert outcome(lambda: service.attach("ghost")) == "RunError"
    finally:
        service.shutdown()


def test_starting_without_a_source_is_the_same_error() -> None:
    service = _real()
    fake = FakeAutotestApi()
    try:
        assert outcome(lambda: service.start(_plan())) == outcome(lambda: fake.start(_plan()))
        assert outcome(lambda: service.start(_plan())) == "RunError"
    finally:
        service.shutdown()


def test_a_bad_repeat_count_is_the_same_error() -> None:
    service = _real()
    fake = FakeAutotestApi()
    service.attach("s1")
    fake.attach("s1")
    try:
        assert outcome(lambda: service.start(_plan(), repeat=0)) == outcome(
            lambda: fake.start(_plan(), repeat=0)
        )
        assert outcome(lambda: service.start(_plan(), repeat=0)) == "RunError"
    finally:
        service.shutdown()


def test_detaching_while_running_is_the_same_error() -> None:
    service = _real()
    fake = FakeAutotestApi()
    service.attach("s1")
    fake.attach("s1")
    service.start(_plan(expect="NEVER"))
    fake.start(_plan(expect="NEVER"))
    _wait_running(service)
    try:
        assert outcome(service.detach) == outcome(fake.detach) == "RunError"
    finally:
        service.detach(force=True)
        service.shutdown()


def test_shutdown_is_idempotent_on_both() -> None:
    service = _real()
    fake = FakeAutotestApi()
    assert outcome(service.shutdown) == outcome(fake.shutdown) == "ok"
    assert outcome(service.shutdown) == outcome(fake.shutdown) == "ok"
