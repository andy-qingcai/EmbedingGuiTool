"""``FakeNetApi`` against the real chain: the same request gets the same refusal.

The pane is tested against the fake. A fake looser than ``SocketService`` lets
view code pass along a path the service refuses; a stricter one hides a path
the service allows. Both get the same requests in the same states and their
outcomes - ``ok`` or the exception class - are compared. Nothing here touches a
real socket: the real service runs on ``FakeTransportFactory``.
"""

from __future__ import annotations

import threading

import pytest

from egt.tools.socket.application.dtos import Endpoint, NetState
from egt.tools.socket.application.service import SocketService
from tests.gui.socket.fake_api import FakeNetApi
from tests.unit.socket.fakes import FakeTransportFactory, wait_until

pytestmark = pytest.mark.gui

LOOPBACK = Endpoint("127.0.0.1", 9000)
REMOTE = Endpoint("192.0.2.1", 9000)


def outcome(call) -> str:  # noqa: ANN001 - the class name is the observation
    try:
        call()
    except Exception as exc:  # noqa: BLE001
        return type(exc).__name__
    return "ok"


def real_connected() -> tuple[SocketService, FakeTransportFactory]:
    factory = FakeTransportFactory()
    service = SocketService(factory, poll_interval_s=0.01)
    service.connect(LOOPBACK)
    wait_until(lambda: service.snapshot().state is NetState.CONNECTED)
    return service, factory


class TestRefusals:
    def test_a_non_endpoint_is_refused(self) -> None:
        service, _factory = real_connected()
        fake = FakeNetApi()
        try:
            expected = outcome(lambda: service.connect("127.0.0.1:9000"))
            assert outcome(lambda: fake.connect("127.0.0.1:9000")) == expected
            assert expected == "EndpointError"
        finally:
            service.shutdown(2.0)

    @pytest.mark.parametrize("method", ["listen", "bind"])
    def test_a_non_loopback_bind_is_refused(self, method: str) -> None:
        service, _factory = real_connected()
        fake = FakeNetApi()
        remote = Endpoint("192.168.1.10", 9000)
        try:
            expected = outcome(lambda: getattr(service, method)(remote))
            assert outcome(lambda: getattr(fake, method)(remote)) == expected
            assert expected == "LoopbackRequiredError"
        finally:
            service.shutdown(2.0)

    def test_sending_while_idle_is_refused(self) -> None:
        service = SocketService(FakeTransportFactory(), poll_interval_s=0.01)
        fake = FakeNetApi()
        try:
            expected = outcome(lambda: service.send(b"x"))
            assert outcome(lambda: fake.send(b"x")) == expected
            assert expected == "NotConnectedError"
        finally:
            service.shutdown(2.0)

    def test_empty_and_non_byte_payloads_are_refused_while_connected(self) -> None:
        service, _factory = real_connected()
        fake = FakeNetApi()
        fake.connect(LOOPBACK)
        try:
            assert outcome(lambda: service.send(b"")) == outcome(lambda: fake.send(b""))
            assert outcome(lambda: service.send("text")) == outcome(
                lambda: fake.send("text")
            )
            assert outcome(lambda: service.send(b"")) == "SocketToolError"
        finally:
            service.shutdown(2.0)

    def test_a_second_open_is_refused(self) -> None:
        gate = threading.Event()
        factory = FakeTransportFactory(open_gate=gate)
        service = SocketService(factory, poll_interval_s=0.01)
        try:
            service.connect(LOOPBACK)
            wait_until(lambda: service.snapshot().state is NetState.CONNECTING)
            expected = outcome(lambda: service.connect(LOOPBACK))
        finally:
            gate.set()
            service.shutdown(2.0)
        fake = FakeNetApi(auto_complete=False)
        fake.connect(LOOPBACK)
        assert outcome(lambda: fake.connect(LOOPBACK)) == expected == "AlreadyActiveError"

    def test_requests_after_shutdown_are_refused(self) -> None:
        service = SocketService(FakeTransportFactory(), poll_interval_s=0.01)
        fake = FakeNetApi()
        service.shutdown(2.0)
        fake.shutdown(2.0)
        assert outcome(lambda: service.connect(LOOPBACK)) == outcome(
            lambda: fake.connect(LOOPBACK)
        )
        assert outcome(lambda: service.connect(LOOPBACK)) == "RuntimeError"


class TestAcceptedRequests:
    @pytest.mark.parametrize("method", ["connect", "listen", "bind"])
    def test_loopback_requests_are_accepted(self, method: str) -> None:
        service = SocketService(FakeTransportFactory(), poll_interval_s=0.01)
        fake = FakeNetApi()
        try:
            assert outcome(lambda: getattr(service, method)(LOOPBACK)) == "ok"
            assert outcome(lambda: getattr(fake, method)(LOOPBACK)) == "ok"
        finally:
            service.shutdown(2.0)

    def test_a_remote_client_target_is_accepted(self) -> None:
        service = SocketService(FakeTransportFactory(), poll_interval_s=0.01)
        fake = FakeNetApi()
        try:
            assert outcome(lambda: service.connect(REMOTE)) == "ok"
            assert outcome(lambda: fake.connect(REMOTE)) == "ok"
            wait_until(lambda: service.snapshot().state is NetState.CONNECTED)
        finally:
            service.shutdown(2.0)

    def test_disconnect_is_idempotent_and_never_raises(self) -> None:
        service = SocketService(FakeTransportFactory(), poll_interval_s=0.01)
        fake = FakeNetApi()
        try:
            assert outcome(service.disconnect) == "ok"
            assert outcome(fake.disconnect) == "ok"
        finally:
            service.shutdown(2.0)
