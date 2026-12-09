"""The GDB session adapter and the whole service over a loopback fake server.

The fake server is a stdlib socket on 127.0.0.1:0, serving a synthetic memory
image. It is still completely offline: no probe, no debug hardware.
"""

from __future__ import annotations

import socket

import pytest

from egt.tools.rtt.application.dtos import RttState
from egt.tools.rtt.application.service import RttService
from egt.tools.rtt.domain.errors import RttConnectionError
from egt.tools.rtt.infrastructure.gdb_session import GdbRttSession, GdbRttSessionFactory
from tests.unit.rtt.fakes import (
    ChannelSpec,
    FakeGdbServer,
    Recorder,
    build_rtt_image,
    target_read_down,
    target_write_up,
    wait_until,
)


def _closed_port() -> int:
    """A local port nothing listens on (bound once, then released)."""
    probe = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    probe.bind(("127.0.0.1", 0))
    port = probe.getsockname()[1]
    probe.close()
    return port


class TestGdbSession:
    def test_reads_and_writes_memory_over_the_loopback(self) -> None:
        image, block = build_rtt_image(up=(ChannelSpec("Terminal", 16),))
        image.write(image.base + 0x300, b"abcdef")
        server = FakeGdbServer(image)
        port = server.start()
        session: GdbRttSession | None = None
        try:
            session = GdbRttSession.open("127.0.0.1", port, connect_timeout_s=1.0, timeout_s=1.0)
            assert session.read_memory(image.base + 0x300, 6) == b"abcdef"
            session.write_memory(image.base + 0x300, b"XY")
            assert image.read(image.base + 0x300, 6) == b"XYcdef"
            assert b"qSupported" in server.requests
            assert any(request.startswith(b"m") for request in server.requests)
            assert any(request.startswith(b"M") for request in server.requests)
            assert block.up[0].size == 16
        finally:
            if session is not None:
                session.close()
            server.stop()

    def test_a_closed_session_refuses_further_requests(self) -> None:
        image, _block = build_rtt_image()
        server = FakeGdbServer(image)
        port = server.start()
        session = GdbRttSession.open("127.0.0.1", port, connect_timeout_s=1.0, timeout_s=1.0)
        try:
            session.close()
            session.close()  # idempotent
            with pytest.raises(RttConnectionError):
                session.read_memory(image.base, 4)
        finally:
            server.stop()

    def test_a_refused_connection_is_a_typed_error(self) -> None:
        with pytest.raises(RttConnectionError):
            GdbRttSession.open("127.0.0.1", _closed_port(), connect_timeout_s=0.5, timeout_s=0.5)

    def test_the_factory_opens_one_socket_per_call(self) -> None:
        image, _block = build_rtt_image()
        server = FakeGdbServer(image)
        port = server.start()
        factory = GdbRttSessionFactory(connect_timeout_s=1.0, timeout_s=1.0)
        try:
            first = factory.open("127.0.0.1", port)
            first.close()
            second = factory.open("127.0.0.1", port)
            second.close()
        finally:
            server.stop()


class TestServiceOverLoopback:
    def test_connect_scan_stream_and_write(self) -> None:
        image, block = build_rtt_image(
            up=(ChannelSpec("Terminal", 32),), down=(ChannelSpec("Input", 16),)
        )
        server = FakeGdbServer(image)
        port = server.start()
        service = RttService(
            GdbRttSessionFactory(connect_timeout_s=1.0, timeout_s=1.0),
            poll_interval_s=0.005,
            stats_interval_s=0.01,
        )
        listener = Recorder()
        service.subscribe(listener)
        try:
            service.connect("127.0.0.1", port)
            wait_until(lambda: service.snapshot().connected, timeout_s=3.0)
            service.scan(image.base, 0x400)
            wait_until(
                lambda: service.snapshot().state is RttState.CONNECTED
                and bool(service.snapshot().up_channels),
                timeout_s=3.0,
            )
            assert service.snapshot().up_channels[0].name == "Terminal"
            service.start_streaming()
            wait_until(lambda: service.snapshot().streaming, timeout_s=3.0)
            target_write_up(image, block.up[0], b"loopback")
            wait_until(lambda: listener.text == b"loopback", timeout_s=3.0)
            service.write(0, b"ping")
            wait_until(lambda: service.snapshot().tx_bytes == 4, timeout_s=3.0)
            assert target_read_down(image, block.down[0]) == b"ping"
        finally:
            service.shutdown()
            server.stop()
