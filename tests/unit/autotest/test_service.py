"""AutotestService: source ownership, synchronous validation and run lifecycle."""

from __future__ import annotations

import json
import time

import pytest

from egt.tools.autotest.application.dtos import RunState, SerialDirection, SourceChoice
from egt.tools.autotest.application.ports import SerialEvent
from egt.tools.autotest.application.service import AutotestService
from egt.tools.autotest.domain.errors import PlanError, RunError


class FakePort:
    def __init__(self) -> None:
        self.sessions_list = [SourceChoice("s1", "已有会话", True)]
        self.listeners: list[object] = []
        self.sent: list[bytes] = []
        self.opened: list[tuple[str, int]] = []
        self.closed: list[str] = []
        self.on_send = None

    def sessions(self):
        return self.sessions_list

    def list_ports(self):
        return []

    def is_endpoint_busy(self, endpoint: str) -> bool:
        return False

    def open(self, endpoint: str, *, baudrate: int = 115200, label=None) -> str:  # noqa: ANN001
        self.opened.append((endpoint, baudrate))
        self.sessions_list.append(SourceChoice("owned", label or endpoint, True))
        return "owned"

    def close(self, session_id: str) -> None:
        self.closed.append(session_id)

    def send(self, session_id: str, payload: bytes) -> int:
        self.sent.append(payload)
        if self.on_send is not None:
            self.on_send(payload)
        return len(payload)

    def subscribe(self, listener):  # noqa: ANN001
        self.listeners.append(listener)

        def _off() -> None:
            self.listeners.remove(listener)

        return _off

    def emit(self, data: bytes) -> None:
        for listener in list(self.listeners):
            listener.on_serial_event(SerialEvent("s1", SerialDirection.RX, data, 1))


class FakeReport:
    directory = "report"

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


def _plan_text(*, expect: str = "OK", timeout: int = 200) -> str:
    return json.dumps(
        {
            "name": "p",
            "steps": [
                {"name": "s", "send": "AT", "expect": expect, "timeout_ms": timeout}
            ],
        }
    )


def _service(port: FakePort | None = None) -> tuple[AutotestService, FakePort]:
    port = port or FakePort()
    return AutotestService(port, FakeReport), port


def _wait(service: AutotestService, state: RunState, timeout: float = 3.0) -> None:
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        if service.snapshot().state is state:
            return
        time.sleep(0.01)
    raise AssertionError(f"state {service.snapshot().state} != {state}")


class TestSources:
    def test_attach_uses_an_existing_session_without_owning_it(self) -> None:
        service, port = _service()
        service.attach("s1")
        assert service.snapshot().source_id == "s1"
        service.detach()
        assert port.closed == []  # the serial tool owns it

    def test_open_serial_owns_and_closes_its_session(self) -> None:
        service, port = _service()
        session_id = service.open_serial("sim://echo", baudrate=9600, label="板子")
        assert session_id == "owned"
        assert port.opened == [("sim://echo", 9600)]
        service.detach()
        assert port.closed == ["owned"]

    def test_attach_rejects_an_unknown_session(self) -> None:
        service, _port = _service()
        with pytest.raises(RunError, match="请先选择"):
            service.attach("ghost")

    def test_attach_rejects_a_session_that_is_not_open(self) -> None:
        port = FakePort()
        port.sessions_list = [SourceChoice("s1", "正在打开", False)]
        service, _port = _service(port)
        with pytest.raises(RunError, match="不是打开状态"):
            service.attach("s1")


class TestStart:
    def test_a_bad_plan_raises_synchronously(self) -> None:
        service, _port = _service()
        service.attach("s1")
        with pytest.raises(PlanError):
            service.start("{not json")

    def test_no_source_is_rejected(self) -> None:
        service, _port = _service()
        with pytest.raises(RunError, match="请先选择"):
            service.start(_plan_text())

    def test_a_bad_repeat_count_is_rejected(self) -> None:
        service, _port = _service()
        service.attach("s1")
        with pytest.raises(RunError, match="重复次数"):
            service.start(_plan_text(), repeat=0)

    def test_a_run_reaches_the_worker_and_passes(self) -> None:
        service, port = _service()
        port.on_send = lambda _payload: port.emit(b"OK")
        service.attach("s1")
        service.start(_plan_text(), repeat=1, stop_on_fail=True)
        _wait(service, RunState.FINISHED)
        assert service.results()[0].verdict.value == "PASS"
        assert service.snapshot().passed == 1

    def test_detach_is_refused_while_running_but_force_stops_it(self) -> None:
        service, _port = _service()
        service.attach("s1")
        service.start(_plan_text(expect="NEVER", timeout=5000))
        _wait(service, RunState.RUNNING)
        with pytest.raises(RunError, match="正在运行"):
            service.detach()
        service.detach(force=True)
        assert service.snapshot().source_id is None

    def test_shutdown_is_idempotent_and_closes_owned_sessions(self) -> None:
        service, port = _service()
        service.open_serial("sim://echo")
        service.shutdown()
        service.shutdown()
        assert port.closed == ["owned"]
        assert port.listeners == []
