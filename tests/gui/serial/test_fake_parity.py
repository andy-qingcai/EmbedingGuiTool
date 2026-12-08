"""The GUI fake's rules must be exactly the real service's.

An independent review found the fake answering "is this endpoint busy?" with a
plain string comparison: it called a shareable ``sim://`` endpoint busy and
ignored the platform's case rules, which the service never does. A fake that
disagrees with its service lets view code pass its tests on behaviour the
service does not have. Both get the same sessions and the same questions; the
answers - values or exception types - must match.

No Qt is involved: the fake is driven directly and the service runs on the
scripted fake transport factory.
"""

from __future__ import annotations

import threading
import time
from collections.abc import Callable

import pytest

from egt.shared.clock import ManualClock
from egt.tools.serial.application.ports import TransportError, TransportErrorKind
from egt.tools.serial.application.session_service import SerialSessionService
from egt.tools.serial.domain.config import SerialConfig
from egt.tools.serial.domain.session import SessionState
from tests.gui.serial.fake_api import FakeSerialApi
from tests.support.fake_transport import ScriptedTransportFactory

DEVICE = "/dev/ttyFAKE0"
VIRTUAL = "sim://sensor"
ASKED = (
    DEVICE,
    DEVICE.upper(),  # the platform's case rules decide, not the fake
    DEVICE.lower(),
    "/dev/ttyFAKE1",
    VIRTUAL,
    "sim://other",
    "pair://a#1",
)
STATES = {
    "opening": SessionState.OPENING,
    "open": SessionState.OPEN,
    "error": SessionState.ERROR,
}

Api = object
Question = Callable[[Api], object]


def wait_until(predicate: Callable[[], bool], timeout_s: float = 2.0) -> None:
    """Poll ``predicate`` on real time until it holds (bounded; no fixed sleeps)."""
    deadline = time.monotonic() + timeout_s
    while time.monotonic() < deadline:
        if predicate():
            return
        time.sleep(0.005)
    raise AssertionError(f"condition not met within {timeout_s}s")


def _outcome(question: Question, api: Api) -> str:
    """``"ok"`` or the exception's class name - the part a caller can rely on."""
    try:
        question(api)
    except Exception as exc:  # noqa: BLE001 - the class name is the observation
        return type(exc).__name__
    return "ok"


def _service() -> tuple[SerialSessionService, ScriptedTransportFactory]:
    factory = ScriptedTransportFactory(clock=ManualClock())
    return SerialSessionService(factory, None, ManualClock()), factory


@pytest.mark.parametrize("endpoint", ASKED)
def test_is_endpoint_busy_agrees(endpoint: str) -> None:
    service, _factory = _service()
    service.open_session(SerialConfig(endpoint=DEVICE))
    service.open_session(SerialConfig(endpoint=VIRTUAL))
    try:
        expected = service.is_endpoint_busy(endpoint)
    finally:
        service.shutdown(2.0)
    fake = FakeSerialApi()
    fake.open_session(SerialConfig(endpoint=DEVICE))
    fake.open_session(SerialConfig(endpoint=VIRTUAL))
    assert fake.is_endpoint_busy(endpoint) == expected


def test_a_device_endpoint_holds_one_session_and_a_virtual_one_shares() -> None:
    def open_device(api: Api) -> object:
        return api.open_session(SerialConfig(endpoint=DEVICE))  # type: ignore[attr-defined]

    def open_virtual(api: Api) -> object:
        return api.open_session(SerialConfig(endpoint=VIRTUAL))  # type: ignore[attr-defined]

    def drive(api: Api) -> list[str]:
        return [
            _outcome(open_device, api),
            _outcome(open_device, api),
            _outcome(open_virtual, api),
            _outcome(open_virtual, api),
        ]

    service, _factory = _service()
    try:
        expected = drive(service)
    finally:
        service.shutdown(2.0)
    assert expected == ["ok", "PortInUseError", "ok", "ok"]  # the rule itself, not just parity
    assert drive(FakeSerialApi()) == expected


@pytest.mark.parametrize("state", sorted(STATES))
def test_send_agrees_in_every_session_state(state: str) -> None:
    gate = threading.Event()
    service, factory = _service()
    if state == "opening":
        factory.prepare(DEVICE, open_gate=gate)  # the worker parks inside open()
    elif state == "error":
        factory.prepare(DEVICE, open_error=TransportError(TransportErrorKind.OPEN_FAILED, "x"))
    wanted = STATES[state]
    sid = service.open_session(SerialConfig(endpoint=DEVICE))
    try:
        wait_until(lambda: (s := service.session(sid)) is not None and s.state is wanted)
        expected = _outcome(lambda api: api.send(sid, b"x"), service)  # type: ignore[attr-defined]
    finally:
        gate.set()
        service.shutdown(2.0)

    assert expected == ("ok" if state == "open" else "SessionNotOpenError")  # the rule itself
    fake = FakeSerialApi()
    fake.add_ready_session(sid, state=wanted, config=SerialConfig(endpoint=DEVICE))
    assert _outcome(lambda api: api.send(sid, b"x"), fake) == expected  # type: ignore[attr-defined]
