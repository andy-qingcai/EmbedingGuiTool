"""Application tests: validation, the state machine, sending/receiving, shutdown."""

from __future__ import annotations

import threading

import pytest

from egt.tools.socket.application.dtos import Endpoint, NetState
from egt.tools.socket.application.ports import TransportError, TransportErrorKind
from egt.tools.socket.application.service import SocketService
from egt.tools.socket.domain.errors import (
    AlreadyActiveError,
    LoopbackRequiredError,
    NotConnectedError,
    SocketToolError,
)
from tests.unit.socket.fakes import (
    FakeTransportFactory,
    Recorder,
    wait_until,
)

LOOPBACK = Endpoint("127.0.0.1", 9000)
REMOTE = Endpoint("192.0.2.1", 9000)


@pytest.fixture
def build():
    services: list[SocketService] = []

    def _build(**kwargs) -> tuple[SocketService, FakeTransportFactory]:
        factory = FakeTransportFactory()
        service = SocketService(factory, poll_interval_s=0.01, **kwargs)
        services.append(service)
        return service, factory

    yield _build
    for service in services:
        service.shutdown(2.0)


class TestOpening:
    def test_construction_opens_nothing(self, build) -> None:
        service, factory = build()
        assert factory.instances == []
        assert service.snapshot().state is NetState.IDLE

    def test_connect_reaches_connected_and_says_so(self, build) -> None:
        service, factory = build()
        recorder = Recorder()
        service.subscribe(recorder)
        service.connect(LOOPBACK)
        wait_until(lambda: service.snapshot().state is NetState.CONNECTED)
        assert factory.latest.opens == [(factory.latest.opens[0][0], LOOPBACK)]
        assert recorder.has_text("已连接 127.0.0.1:9000")
        assert service.snapshot().peer == "127.0.0.1:9000"

    def test_connect_publishes_connecting_before_the_dial(self, build) -> None:
        gate = threading.Event()
        factory = FakeTransportFactory(open_gate=gate)
        service = SocketService(factory, poll_interval_s=0.01)
        recorder = Recorder()
        service.subscribe(recorder)
        try:
            service.connect(LOOPBACK)
            wait_until(lambda: service.snapshot().state is NetState.CONNECTING)
            assert [s.state for s in recorder.snapshot_list()] == [NetState.CONNECTING]
        finally:
            gate.set()
        wait_until(lambda: service.snapshot().state is NetState.CONNECTED)
        states = [s.state for s in recorder.snapshot_list()]
        assert states[:2] == [NetState.CONNECTING, NetState.CONNECTED]
        service.shutdown(2.0)

    def test_a_second_open_while_connecting_is_refused(self, build) -> None:
        gate = threading.Event()
        factory = FakeTransportFactory(open_gate=gate)
        service = SocketService(factory, poll_interval_s=0.01)
        try:
            service.connect(LOOPBACK)
            wait_until(lambda: service.snapshot().state is NetState.CONNECTING)
            with pytest.raises(AlreadyActiveError):
                service.connect(LOOPBACK)
            with pytest.raises(AlreadyActiveError):
                service.listen(Endpoint("127.0.0.1", 9001))
            with pytest.raises(AlreadyActiveError):
                service.bind(Endpoint("127.0.0.1", 9002))
        finally:
            gate.set()
            service.shutdown(2.0)

    @pytest.mark.parametrize("host", ["192.168.1.10", "example.test", "0.0.0.0"])
    def test_listen_accepts_loopback_only(self, build, host: str) -> None:
        service, factory = build()
        with pytest.raises(LoopbackRequiredError, match="回环"):
            service.listen(Endpoint(host, 9000))
        assert factory.instances == []
        assert service.snapshot().state is NetState.IDLE

    @pytest.mark.parametrize("host", ["192.168.1.10", "example.test", "0.0.0.0"])
    def test_udp_bind_accepts_loopback_only(self, build, host: str) -> None:
        service, factory = build()
        with pytest.raises(LoopbackRequiredError, match="回环"):
            service.bind(Endpoint(host, 9000))
        assert factory.instances == []

    def test_connect_may_target_a_remote_host(self, build) -> None:
        service, factory = build()
        service.connect(REMOTE)
        wait_until(lambda: service.snapshot().state is NetState.CONNECTED)
        assert factory.latest.opens[0][1] == REMOTE

    def test_bad_endpoint_objects_are_refused(self, build) -> None:
        service, factory = build()
        with pytest.raises(SocketToolError, match="Endpoint"):
            service.connect("127.0.0.1:9000")  # type: ignore[arg-type]
        assert factory.instances == []

    def test_a_failed_dial_reports_the_reason_and_returns_to_idle(self, build) -> None:
        factory = FakeTransportFactory(
            open_error=TransportError(TransportErrorKind.OPEN_FAILED, "连接被拒绝")
        )
        service = SocketService(factory, poll_interval_s=0.01)
        recorder = Recorder()
        service.subscribe(recorder)
        service.connect(LOOPBACK)
        wait_until(lambda: service.snapshot().error is not None)
        snapshot = service.snapshot()
        assert snapshot.error is not None
        assert "打开失败" in snapshot.error and "连接被拒绝" in snapshot.error
        assert recorder.has_text("打开失败")
        assert factory.latest.close_calls >= 1


class TestTraffic:
    def test_received_bytes_become_rx_messages_and_counters(self, build) -> None:
        service, factory = build()
        recorder = Recorder()
        service.subscribe(recorder)
        service.connect(LOOPBACK)
        wait_until(lambda: service.snapshot().state is NetState.CONNECTED)
        factory.latest.receive_items.put((b"hello", None))
        wait_until(lambda: recorder.payloads("rx") == [b"hello"])
        assert service.snapshot().rx_bytes == 5

    def test_sent_bytes_reach_the_transport_and_become_tx_messages(self, build) -> None:
        service, factory = build()
        recorder = Recorder()
        service.subscribe(recorder)
        service.connect(LOOPBACK)
        wait_until(lambda: service.snapshot().state is NetState.CONNECTED)
        service.send(b"ping")
        wait_until(lambda: recorder.payloads("tx") == [b"ping"])
        assert factory.latest.sent == [b"ping"]
        assert service.snapshot().tx_bytes == 4

    def test_udp_peer_address_updates_the_snapshot(self, build) -> None:
        service, factory = build()
        service.bind(LOOPBACK)
        wait_until(lambda: service.snapshot().state is NetState.CONNECTED)
        factory.latest.receive_items.put((b"dgram", "127.0.0.1:5000"))
        wait_until(lambda: service.snapshot().peer == "127.0.0.1:5000")
        assert service.snapshot().rx_bytes == 5

    def test_send_is_refused_while_idle_or_listening(self, build) -> None:
        service, _factory = build()
        with pytest.raises(NotConnectedError):
            service.send(b"x")
        service.listen(LOOPBACK)
        wait_until(lambda: service.snapshot().state is NetState.LISTENING)
        with pytest.raises(NotConnectedError):
            service.send(b"x")

    def test_empty_and_non_byte_payloads_are_refused(self, build) -> None:
        service, _factory = build()
        service.connect(LOOPBACK)
        wait_until(lambda: service.snapshot().state is NetState.CONNECTED)
        with pytest.raises(SocketToolError, match="为空"):
            service.send(b"")
        with pytest.raises(SocketToolError, match="字节"):
            service.send("text")  # type: ignore[arg-type]

    def test_a_send_failure_closes_the_connection_and_is_reported(self, build) -> None:
        service, factory = build()
        service.connect(LOOPBACK)
        wait_until(lambda: service.snapshot().state is NetState.CONNECTED)
        factory.latest.send_error = TransportError(TransportErrorKind.SEND_FAILED, "broken pipe")
        service.send(b"x")
        wait_until(lambda: service.snapshot().state is NetState.IDLE)
        assert "发送失败" in (service.snapshot().error or "")
        assert factory.latest.close_calls >= 1

    def test_a_receive_failure_closes_the_connection(self, build) -> None:
        service, factory = build()
        service.connect(LOOPBACK)
        wait_until(lambda: service.snapshot().state is NetState.CONNECTED)
        factory.latest.receive_items.put(
            TransportError(TransportErrorKind.RECEIVE_FAILED, "reset")
        )
        wait_until(lambda: service.snapshot().state is NetState.IDLE)
        assert "接收失败" in (service.snapshot().error or "")

    def test_a_client_that_hangs_up_is_a_notice_not_an_error(self, build) -> None:
        service, factory = build()
        recorder = Recorder()
        service.subscribe(recorder)
        service.connect(LOOPBACK)
        wait_until(lambda: service.snapshot().state is NetState.CONNECTED)
        factory.latest.receive_items.put(
            TransportError(TransportErrorKind.PEER_CLOSED, "closed")
        )
        wait_until(lambda: service.snapshot().state is NetState.IDLE)
        assert service.snapshot().error is None
        assert recorder.has_text("对端已关闭连接")

    def test_udp_send_without_a_peer_fails_asynchronously(self, build) -> None:
        service, _factory = build()
        service.bind(LOOPBACK)
        wait_until(lambda: service.snapshot().state is NetState.CONNECTED)
        service.send(b"x")  # the transport has no destination yet
        wait_until(lambda: service.snapshot().error is not None)
        assert "发送失败" in (service.snapshot().error or "")


class TestServerLifecycle:
    def test_a_client_comes_and_goes_while_the_listener_stays(self, build) -> None:
        service, factory = build()
        recorder = Recorder()
        service.subscribe(recorder)
        service.listen(LOOPBACK)
        wait_until(lambda: service.snapshot().state is NetState.LISTENING)
        transport = factory.latest
        transport.accept_items.put("127.0.0.1:50001")
        wait_until(lambda: service.snapshot().state is NetState.CONNECTED)
        assert recorder.has_text("客户端已连接：127.0.0.1:50001")
        transport.receive_items.put(
            TransportError(TransportErrorKind.PEER_CLOSED, "closed")
        )
        wait_until(lambda: service.snapshot().state is NetState.LISTENING)
        assert recorder.has_text("继续监听")
        assert service.snapshot().peer is None
        assert transport.close_calls == 0  # the listening socket lives on
        transport.accept_items.put("127.0.0.1:50002")
        wait_until(lambda: service.snapshot().peer == "127.0.0.1:50002")

    def test_an_accept_failure_closes_the_listener(self, build) -> None:
        service, factory = build()
        service.listen(LOOPBACK)
        wait_until(lambda: service.snapshot().state is NetState.LISTENING)
        factory.latest.accept_items.put(
            TransportError(TransportErrorKind.ACCEPT_FAILED, "accept broke")
        )
        wait_until(lambda: service.snapshot().state is NetState.IDLE)
        assert "接受客户端连接失败" in (service.snapshot().error or "")


class TestLifecycle:
    def test_disconnect_closes_the_transport_and_returns_to_idle(self, build) -> None:
        service, factory = build()
        recorder = Recorder()
        service.subscribe(recorder)
        service.connect(LOOPBACK)
        wait_until(lambda: service.snapshot().state is NetState.CONNECTED)
        service.disconnect()
        wait_until(lambda: service.snapshot().state is NetState.IDLE)
        assert recorder.has_text("已断开")
        assert service.snapshot().peer is None
        assert factory.latest.close_calls >= 1
        service.disconnect()  # idempotent

    def test_a_full_command_queue_is_refused_synchronously(self, build) -> None:
        gate = threading.Event()
        factory = FakeTransportFactory(open_gate=gate)
        service = SocketService(factory, poll_interval_s=0.01, command_capacity=1)
        try:
            service.connect(LOOPBACK)
            wait_until(lambda: service.snapshot().state is NetState.CONNECTING)
            service.disconnect()  # queued behind the blocked dial
            with pytest.raises(SocketToolError, match="队列已满"):
                service.disconnect()
        finally:
            gate.set()
            service.shutdown(2.0)

    def test_shutdown_closes_and_is_idempotent(self, build) -> None:
        service, factory = build()
        service.connect(LOOPBACK)
        wait_until(lambda: service.snapshot().state is NetState.CONNECTED)
        service.shutdown(2.0)
        assert service.snapshot().state is NetState.IDLE
        assert factory.latest.close_calls >= 1
        service.shutdown(2.0)
        with pytest.raises(RuntimeError, match="已关闭"):
            service.connect(LOOPBACK)
        with pytest.raises(RuntimeError, match="已关闭"):
            service.send(b"x")
        with pytest.raises(RuntimeError, match="已关闭"):
            service.disconnect()

    def test_subscribing_after_shutdown_delivers_nothing(self, build) -> None:
        service, _factory = build()
        service.shutdown(2.0)
        recorder = Recorder()
        unsubscribe = service.subscribe(recorder)
        unsubscribe()
        assert recorder.messages == [] and recorder.snapshots == []

    def test_a_listener_may_call_back_into_the_service(self, build) -> None:
        service, _factory = build()

        class Reentrant(Recorder):
            def __init__(self) -> None:
                super().__init__()
                self.acted = False

            def on_snapshot(self, snapshot) -> None:
                super().on_snapshot(snapshot)
                if snapshot.state is NetState.CONNECTED and not self.acted:
                    self.acted = True
                    assert service.snapshot() is not None
                    service.disconnect()  # takes the service lock, must not deadlock

        recorder = Reentrant()
        service.subscribe(recorder)
        service.connect(LOOPBACK)
        wait_until(lambda: recorder.acted and service.snapshot().state is NetState.IDLE)
