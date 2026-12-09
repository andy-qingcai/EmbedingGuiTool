"""Real loopback sockets through the production transport and service.

Every address here is 127.0.0.1 and every server/client is started by the
test; nothing leaves the host.
"""

from __future__ import annotations

import socket

import pytest

from egt.tools.socket.application.dtos import Endpoint, NetState
from egt.tools.socket.application.service import SocketService
from egt.tools.socket.infrastructure.stdlib_transport import StdlibTransport
from tests.integration.socket.helpers import (
    HOST,
    EchoServer,
    Recorder,
    free_port,
    wait_until,
)


@pytest.fixture
def service():
    instance = SocketService(StdlibTransport, poll_interval_s=0.01)
    yield instance
    instance.shutdown(2.0)


def connect(service: SocketService, port: int, recorder: Recorder) -> None:
    service.subscribe(recorder)
    service.connect(Endpoint(HOST, port))
    wait_until(lambda: service.snapshot().state is NetState.CONNECTED)


class TestTcpClient:
    def test_echo_round_trip(self, service) -> None:
        server = EchoServer()
        recorder = Recorder()
        try:
            connect(service, server.port, recorder)
            service.send(b"hello")
            wait_until(lambda: recorder.payloads("rx") == [b"hello"])
            assert service.snapshot().tx_bytes == 5
            assert service.snapshot().rx_bytes == 5
        finally:
            server.close()

    def test_connecting_to_a_closed_port_reports_the_failure(self, service) -> None:
        recorder = Recorder()
        service.subscribe(recorder)
        service.connect(Endpoint(HOST, free_port()))
        wait_until(lambda: service.snapshot().error is not None)
        assert service.snapshot().error is not None
        assert "打开失败" in service.snapshot().error
        assert recorder.has_text("打开失败")

    def test_disconnect_releases_the_local_socket(self, service) -> None:
        server = EchoServer()
        recorder = Recorder()
        try:
            connect(service, server.port, recorder)
            service.disconnect()
            wait_until(lambda: service.snapshot().state is NetState.IDLE)
        finally:
            server.close()


class TestTcpServer:
    def test_serves_one_client_then_the_next(self, service) -> None:
        port = free_port()
        recorder = Recorder()
        service.subscribe(recorder)
        service.listen(Endpoint(HOST, port))
        wait_until(lambda: service.snapshot().state is NetState.LISTENING)

        client = socket.create_connection((HOST, port), timeout=3.0)
        try:
            wait_until(lambda: service.snapshot().state is NetState.CONNECTED)
            client.sendall(b"ping")
            wait_until(lambda: b"ping" in recorder.payloads("rx"))
            service.send(b"pong")
            client.settimeout(3.0)
            assert client.recv(4) == b"pong"
        finally:
            client.close()

        wait_until(lambda: service.snapshot().state is NetState.LISTENING)
        second = socket.create_connection((HOST, port), timeout=3.0)
        try:
            wait_until(lambda: service.snapshot().state is NetState.CONNECTED)
            second.sendall(b"again")
            wait_until(lambda: b"again" in recorder.payloads("rx"))
        finally:
            second.close()

    def test_a_busy_port_is_reported_asynchronously(self, service) -> None:
        blocker = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        blocker.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        blocker.bind((HOST, 0))
        blocker.listen(1)
        port = blocker.getsockname()[1]
        recorder = Recorder()
        service.subscribe(recorder)
        try:
            service.listen(Endpoint(HOST, port))
            wait_until(lambda: service.snapshot().error is not None)
            assert service.snapshot().error is not None
            assert "打开失败" in service.snapshot().error
        finally:
            blocker.close()

    def test_disconnect_stops_the_listener_and_frees_the_port(self, service) -> None:
        port = free_port()
        recorder = Recorder()
        service.subscribe(recorder)
        service.listen(Endpoint(HOST, port))
        wait_until(lambda: service.snapshot().state is NetState.LISTENING)
        service.disconnect()
        wait_until(lambda: service.snapshot().state is NetState.IDLE)
        probe = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        probe.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        try:
            probe.bind((HOST, port))
        finally:
            probe.close()


class TestUdp:
    def test_receives_and_replies_to_the_last_peer(self, service) -> None:
        port = free_port()
        recorder = Recorder()
        service.subscribe(recorder)
        service.bind(Endpoint(HOST, port))
        wait_until(lambda: service.snapshot().state is NetState.CONNECTED)
        probe = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        probe.bind((HOST, 0))
        probe.settimeout(3.0)
        try:
            probe.sendto(b"ping", (HOST, port))
            wait_until(lambda: recorder.payloads("rx") == [b"ping"])
            service.send(b"pong")
            data, _address = probe.recvfrom(64)
            assert data == b"pong"
            assert service.snapshot().tx_bytes == 4
        finally:
            probe.close()
