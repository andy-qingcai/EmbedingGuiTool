"""RttService: connect/scan/stream/write/disconnect, errors, shutdown.

No socket is opened: the service talks to an in-memory target through
``FakeSessionFactory``. The loopback TCP path is covered separately in
``test_gdb_session.py``.
"""

from __future__ import annotations

import contextlib

import pytest

from egt.tools.rtt.application.dtos import RttState
from egt.tools.rtt.application.service import RttService
from egt.tools.rtt.domain.errors import (
    RttChannelError,
    RttConnectionError,
    RttNotConnectedError,
    RttNotScannedError,
)
from tests.unit.rtt.fakes import (
    ChannelSpec,
    FakeSessionFactory,
    Recorder,
    build_rtt_image,
    target_read_down,
    target_write_up,
    wait_until,
)


@contextlib.contextmanager
def running(factory: FakeSessionFactory, **kwargs):
    options = {"poll_interval_s": 0.005, "stats_interval_s": 0.01, "read_chunk_bytes": 64}
    options.update(kwargs)
    service = RttService(factory, **options)
    try:
        yield service
    finally:
        service.shutdown()


def connect(service: RttService) -> None:
    service.connect("127.0.0.1", 2331)
    wait_until(lambda: service.snapshot().connected, timeout_s=3.0)


def scan(service: RttService, start: int, size: int = 0x400) -> None:
    before = service.snapshot().revision
    service.scan(start, size)
    wait_until(
        lambda: service.snapshot().revision > before
        and service.snapshot().state is not RttState.SCANNING,
        timeout_s=3.0,
    )


class TestConnect:
    def test_a_successful_connect_opens_one_session_and_publishes_it(self) -> None:
        image, _block = build_rtt_image()
        factory = FakeSessionFactory(image)
        with running(factory) as service:
            listener = Recorder()
            service.subscribe(listener)
            connect(service)
            snapshot = service.snapshot()
            assert snapshot.state is RttState.CONNECTED
            assert (snapshot.host, snapshot.port) == ("127.0.0.1", 2331)
            assert factory.opened == [("127.0.0.1", 2331)]
            assert any("已连接" in event.message for event in listener.logs)

    def test_a_failed_connect_is_reported_not_swallowed(self) -> None:
        factory = FakeSessionFactory(open_error=OSError("connection refused"))
        with running(factory) as service:
            service.connect("127.0.0.1", 2331)
            wait_until(lambda: service.snapshot().state is RttState.ERROR, timeout_s=3.0)
            snapshot = service.snapshot()
            assert snapshot.connected is False
            assert snapshot.error is not None and "connection refused" in snapshot.error
            assert "失败" in snapshot.error

    def test_arguments_are_checked_synchronously(self) -> None:
        with running(FakeSessionFactory()) as service:
            for host, port in (("", 2331), ("  ", 2331), (7, 2331), ("x", 0), ("x", 70000)):
                with pytest.raises(ValueError):
                    service.connect(host, port)  # type: ignore[arg-type]
            assert service.snapshot().state is RttState.DISCONNECTED

    def test_connecting_again_replaces_the_session(self) -> None:
        image, _block = build_rtt_image()
        factory = FakeSessionFactory(image)
        with running(factory) as service:
            connect(service)
            first = factory.sessions[0]
            service.connect("127.0.0.1", 2331)
            wait_until(lambda: len(factory.opened) == 2, timeout_s=3.0)
            assert first.closed
            assert len(factory.sessions) == 2


class TestScan:
    def test_scan_finds_the_block_and_resolves_names(self) -> None:
        image, _block = build_rtt_image(
            up=(ChannelSpec("Terminal", 32), ChannelSpec("SysView", 16)),
            down=(ChannelSpec("Input", 16),),
        )
        with running(FakeSessionFactory(image)) as service:
            connect(service)
            scan(service, image.base)
            snapshot = service.snapshot()
            assert snapshot.state is RttState.CONNECTED
            assert snapshot.control_block == image.base
            assert [channel.name for channel in snapshot.up_channels] == [
                "Terminal",
                "SysView",
            ]
            assert [(channel.index, channel.size) for channel in snapshot.down_channels] == [
                (0, 16)
            ]
            assert snapshot.error is None

    def test_scan_scans_the_requested_range(self) -> None:
        image, _block = build_rtt_image(up=(ChannelSpec("Terminal", 16),), prefix=0x80)
        factory = FakeSessionFactory(image)
        with running(factory) as service:
            connect(service)
            scan(service, image.base, 0x400)
            assert service.snapshot().control_block == image.base + 0x80
            # The whole range comes in one read for the fake adapter.
            assert (image.base, 0x400) in factory.sessions[0].reads

    def test_scan_detects_a_64_bit_block(self) -> None:
        image, _block = build_rtt_image(
            up=(ChannelSpec("Terminal", 16),), pointer_size=8
        )
        with running(FakeSessionFactory(image)) as service:
            connect(service)
            scan(service, image.base)
            snapshot = service.snapshot()
            assert snapshot.pointer_size == 8
            assert snapshot.up_channels[0].name == "Terminal"

    def test_a_missing_signature_is_reported_and_leaves_the_session_open(self) -> None:
        factory = FakeSessionFactory()
        with running(factory) as service:
            connect(service)
            scan(service, 0x20000000)
            snapshot = service.snapshot()
            assert snapshot.state is RttState.CONNECTED
            assert snapshot.connected
            assert snapshot.error is not None and "签名" in snapshot.error
            assert snapshot.up_channels == ()
            assert not factory.sessions[0].closed

    def test_an_unreadable_range_is_reported(self) -> None:
        factory = FakeSessionFactory(read_error=RttConnectionError("bus gone"))
        with running(factory) as service:
            connect(service)
            scan(service, 0x20000000)
            snapshot = service.snapshot()
            assert snapshot.state is RttState.CONNECTED
            assert snapshot.error is not None and "bus gone" in snapshot.error

    def test_scan_argument_checks(self) -> None:
        with running(FakeSessionFactory()) as service:
            with pytest.raises(RttNotConnectedError):
                service.scan(0x20000000, 0x400)
            connect(service)
            for start, size in ((-1, 0x400), (0x20000000, 0), (0x20000000, -4), (1.5, 4)):
                with pytest.raises(ValueError):
                    service.scan(start, size)  # type: ignore[arg-type]
            with pytest.raises(ValueError):
                service.scan(0x20000000, (4 << 20) + 1)

    def test_a_scan_stops_streaming(self) -> None:
        image, _block = build_rtt_image(up=(ChannelSpec("Terminal", 16),))
        with running(FakeSessionFactory(image)) as service:
            connect(service)
            scan(service, image.base)
            service.start_streaming()
            wait_until(lambda: service.snapshot().streaming, timeout_s=3.0)
            scan(service, image.base)
            assert not service.snapshot().streaming


class TestStreaming:
    def test_up_bytes_are_read_consumed_and_delivered(self) -> None:
        image, block = build_rtt_image(up=(ChannelSpec("Terminal", 32),))
        factory = FakeSessionFactory(image)
        with running(factory) as service:
            listener = Recorder()
            service.subscribe(listener)
            connect(service)
            scan(service, image.base)
            service.start_streaming()
            wait_until(lambda: service.snapshot().streaming, timeout_s=3.0)
            channel = block.up[0]
            target_write_up(image, channel, b"hello")
            wait_until(lambda: listener.text == b"hello", timeout_s=3.0)
            wait_until(
                lambda: image.u32(channel.rd_off_address) == 5, timeout_s=3.0
            )
            wait_until(lambda: service.snapshot().rx_bytes >= 5, timeout_s=3.0)
            snapshot = service.snapshot()
            assert snapshot.polls >= 1
            assert listener.data[0].channel == 0
            assert listener.data[0].timestamp_ns > 0

    def test_a_channel_read_is_capped_per_poll(self) -> None:
        image, block = build_rtt_image(up=(ChannelSpec("Terminal", 32),))
        with running(FakeSessionFactory(image), read_chunk_bytes=4) as service:
            listener = Recorder()
            service.subscribe(listener)
            connect(service)
            scan(service, image.base)
            service.start_streaming()
            wait_until(lambda: service.snapshot().streaming, timeout_s=3.0)
            target_write_up(image, block.up[0], b"0123456789")
            wait_until(lambda: len(listener.text) >= 10, timeout_s=3.0)
            assert listener.text == b"0123456789"

    def test_writing_a_down_channel(self) -> None:
        image, block = build_rtt_image(
            up=(ChannelSpec("Terminal", 16),), down=(ChannelSpec("Input", 16),)
        )
        with running(FakeSessionFactory(image)) as service:
            connect(service)
            scan(service, image.base)
            service.write(0, b"cmd")
            wait_until(
                lambda: image.u32(block.down[0].wr_off_address) == 3, timeout_s=3.0
            )
            assert target_read_down(image, block.down[0]) == b"cmd"
            wait_until(lambda: service.snapshot().tx_bytes == 3, timeout_s=3.0)

    def test_a_partial_down_write_is_reported(self) -> None:
        image, block = build_rtt_image(down=(ChannelSpec("Input", 8),))
        channel = block.down[0]
        # 6 bytes already unread, one byte free (the reserve byte).
        image.set_u32(channel.wr_off_address, 6)
        image.set_u32(channel.rd_off_address, 0)
        with running(FakeSessionFactory(image)) as service:
            listener = Recorder()
            service.subscribe(listener)
            connect(service)
            scan(service, image.base)
            service.write(0, b"12345")
            wait_until(lambda: service.snapshot().tx_bytes == 1, timeout_s=3.0)
            snapshot = service.snapshot()
            assert snapshot.error is not None and "空间不足" in snapshot.error
            assert image.read(channel.data_address + 6, 1) == b"1"
            assert image.u32(channel.wr_off_address) == 7
            wait_until(
                lambda: any(event.level == "warning" for event in listener.logs),
                timeout_s=3.0,
            )

    def test_write_guards(self) -> None:
        image, _block = build_rtt_image(down=(ChannelSpec("Input", 8),))
        with running(FakeSessionFactory(image)) as service:
            with pytest.raises(RttNotConnectedError):
                service.write(0, b"x")
            connect(service)
            with pytest.raises(RttNotScannedError):
                service.write(0, b"x")
            scan(service, image.base)
            with pytest.raises(RttChannelError):
                service.write(9, b"x")
            with pytest.raises(ValueError):
                service.write(0, b"")
            with pytest.raises(ValueError):
                service.write(-1, b"x")
            with pytest.raises(TypeError):
                service.write(0, "text")  # type: ignore[arg-type]
            assert service.snapshot().tx_bytes == 0

    def test_start_streaming_guards(self) -> None:
        with running(FakeSessionFactory()) as service:
            with pytest.raises(RttNotConnectedError):
                service.start_streaming()
            connect(service)
            with pytest.raises(RttNotScannedError):
                service.start_streaming()

    def test_stop_streaming_keeps_the_channels(self) -> None:
        image, _block = build_rtt_image(up=(ChannelSpec("Terminal", 16),))
        with running(FakeSessionFactory(image)) as service:
            connect(service)
            scan(service, image.base)
            service.start_streaming()
            wait_until(lambda: service.snapshot().streaming, timeout_s=3.0)
            service.stop_streaming()
            wait_until(lambda: not service.snapshot().streaming, timeout_s=3.0)
            assert service.snapshot().up_channels != ()


class TestFailures:
    def test_a_poll_failure_closes_the_session_and_does_not_reconnect(self) -> None:
        image, _block = build_rtt_image(up=(ChannelSpec("Terminal", 16),))
        factory = FakeSessionFactory(image)
        with running(factory) as service:
            connect(service)
            scan(service, image.base)
            service.start_streaming()
            wait_until(lambda: service.snapshot().streaming, timeout_s=3.0)
            factory.sessions[0].read_error = RttConnectionError("wire cut")
            wait_until(lambda: service.snapshot().state is RttState.ERROR, timeout_s=3.0)
            snapshot = service.snapshot()
            assert snapshot.error is not None and "wire cut" in snapshot.error
            assert snapshot.connected is False and snapshot.streaming is False
            assert factory.sessions[0].closed
            assert len(factory.opened) == 1  # nothing reconnected by itself

    def test_disconnect_closes_the_socket_and_is_idempotent(self) -> None:
        image, _block = build_rtt_image()
        factory = FakeSessionFactory(image)
        with running(factory) as service:
            connect(service)
            service.disconnect()
            snapshot = service.snapshot()
            assert snapshot.state is RttState.DISCONNECTED
            assert snapshot.connected is False
            assert factory.sessions[0].closed
            service.disconnect()  # no session any more: still fine

    def test_shutdown_stops_the_thread_and_closes_the_session(self) -> None:
        image, _block = build_rtt_image(up=(ChannelSpec("Terminal", 16),))
        factory = FakeSessionFactory(image)
        service = RttService(factory, poll_interval_s=0.005, stats_interval_s=0.01)
        thread = service._thread  # noqa: SLF001 - the thread is the thing under test
        try:
            connect(service)
            scan(service, image.base)
            service.start_streaming()
            wait_until(lambda: service.snapshot().streaming, timeout_s=3.0)
        finally:
            service.shutdown()
        assert not thread.is_alive()
        assert factory.sessions[0].closed
        assert service.snapshot().connected is False
        with pytest.raises(RuntimeError):
            service.connect()
        service.shutdown()  # idempotent

    def test_shutdown_from_a_listener_does_not_join_itself(self) -> None:
        image, block = build_rtt_image(up=(ChannelSpec("Terminal", 16),))
        service = RttService(
            FakeSessionFactory(image), poll_interval_s=0.005, stats_interval_s=0.01
        )
        thread = service._thread  # noqa: SLF001 - the thread is the thing under test

        class Stopper(Recorder):
            def on_data(self, event) -> None:  # noqa: ANN001
                super().on_data(event)
                service.shutdown()

        listener = Stopper()
        service.subscribe(listener)
        try:
            connect(service)
            scan(service, image.base)
            service.start_streaming()
            wait_until(lambda: service.snapshot().streaming, timeout_s=3.0)
            target_write_up(image, block.up[0], b"stop")
            wait_until(lambda: not thread.is_alive(), timeout_s=3.0)
        finally:
            service.shutdown()
        assert service.snapshot().connected is False
        assert service.snapshot().state is RttState.DISCONNECTED

    def test_subscribing_after_shutdown_registers_nothing(self) -> None:
        service = RttService(FakeSessionFactory())
        service.shutdown()
        listener = Recorder()
        unsubscribe = service.subscribe(listener)
        unsubscribe()
        assert service.snapshot().state is RttState.DISCONNECTED

    def test_snapshot_keeps_answering_after_shutdown(self) -> None:
        service = RttService(FakeSessionFactory())
        service.shutdown()
        assert service.snapshot().host == "127.0.0.1"
        assert service.snapshot().port == 2331
