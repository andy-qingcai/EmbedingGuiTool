"""``FakeRttApi`` against the real service: the same request, the same answer.

The pane is tested against the fake. A fake looser than the service lets view
code pass along a path the service refuses; a stricter one hides a path it
allows. So every request of ``RttApi`` goes to both - the fake, and
``RttService`` over an in-memory target (``FakeSessionFactory``) - in the states
a pane can find the service in, and the synchronous answers are compared: the
exception class, or the shape of the return value. Asynchronous outcomes are
compared once the worker has settled them.

Nothing here opens a socket; the loopback path has its own test.
"""

from __future__ import annotations

import inspect
import threading

import pytest

from egt.tools.rtt.application.dtos import RttState
from egt.tools.rtt.application.facade import RttApi
from egt.tools.rtt.application.service import RttService
from tests.gui.rtt.fake_api import FakeRttApi
from tests.unit.rtt.fakes import (
    ChannelSpec,
    FakeSessionFactory,
    build_rtt_image,
    wait_until,
)

pytestmark = pytest.mark.gui

UP = (("Terminal", 32),)
DOWN = (("Input", 16),)


def _real() -> RttService:
    image, _block = build_rtt_image(
        up=(ChannelSpec("Terminal", 32),), down=(ChannelSpec("Input", 16),)
    )
    return RttService(
        FakeSessionFactory(image),
        poll_interval_s=0.005,
        stats_interval_s=0.01,
    )


def _fake() -> FakeRttApi:
    return FakeRttApi(up=UP, down=DOWN)


def _state_shape(snapshot) -> str:  # noqa: ANN001 - test helper
    return (
        f"connected={snapshot.connected} state={snapshot.state.value}"
        f" streaming={snapshot.streaming}"
        f" up={[(c.index, c.name, c.size) for c in snapshot.up_channels]}"
        f" down={[(c.index, c.name, c.size) for c in snapshot.down_channels]}"
        f" scanned={snapshot.control_block is not None}"
        f" failed={snapshot.error is not None}"
    )


def _answer(api, request) -> str:  # noqa: ANN001 - test helper
    try:
        value = request(api)
    except Exception as exc:  # noqa: BLE001 - the class is the answer
        return f"raise {type(exc).__name__}"
    return "none" if value is None else type(value).__name__


def _compare(real, fake, requests) -> None:  # noqa: ANN001 - test helper
    mismatches = []
    for name, request in requests:
        service = _answer(real, request)
        stand_in = _answer(fake, request)
        if service != stand_in:
            mismatches.append(f"{name}: service={service!r} fake={stand_in!r}")
    assert not mismatches, "\n".join(mismatches)


def _settle_real(service: RttService, predicate, timeout_s: float = 3.0) -> None:  # noqa: ANN001
    wait_until(lambda: predicate(service.snapshot()), timeout_s=timeout_s)


READ_ONLY = (
    ("snapshot", lambda api: api.snapshot()),
    ("subscribe", lambda api: api.subscribe(_Ear())),
)


class _Ear:
    def on_data(self, event) -> None:  # noqa: ANN001
        pass

    def on_snapshot(self, snapshot) -> None:  # noqa: ANN001
        pass

    def on_stats(self, snapshot) -> None:  # noqa: ANN001
        pass

    def on_log(self, event) -> None:  # noqa: ANN001
        pass


def test_the_fake_offers_every_request_of_the_protocol_with_the_same_parameters() -> None:
    requests = [
        name
        for name, member in inspect.getmembers(RttApi, inspect.isfunction)
        if not name.startswith("_")
    ]
    assert {
        "connect",
        "disconnect",
        "scan",
        "start_streaming",
        "stop_streaming",
        "write",
        "snapshot",
        "subscribe",
        "shutdown",
    } == set(requests)
    for name in requests:
        protocol = inspect.signature(getattr(RttApi, name))
        for implementation in (RttService, FakeRttApi):
            signature = inspect.signature(getattr(implementation, name))
            assert list(signature.parameters) == list(protocol.parameters), (
                f"{implementation.__name__}.{name}: {signature} vs {protocol}"
            )
            assert [p.default for p in signature.parameters.values()] == [
                p.default for p in protocol.parameters.values()
            ], f"{implementation.__name__}.{name}: defaults differ"
    assert isinstance(FakeRttApi(), RttApi)


def test_disconnected_requests_are_refused_the_same_way() -> None:
    real, fake = _real(), _fake()
    try:
        _compare(
            real,
            fake,
            READ_ONLY
            + (
                ("scan", lambda api: api.scan(0x20000000, 0x400)),
                ("start_streaming", lambda api: api.start_streaming()),
                ("write", lambda api: api.write(0, b"x")),
                ("write_empty", lambda api: api.write(0, b"")),
                ("write_text", lambda api: api.write(0, "x")),
                ("write_negative", lambda api: api.write(-1, b"x")),
                ("connect_blank", lambda api: api.connect("  ", 2331)),
                ("connect_port_zero", lambda api: api.connect("127.0.0.1", 0)),
                ("connect_port_high", lambda api: api.connect("127.0.0.1", 70000)),
                ("scan_negative", lambda api: api.scan(-1, 16)),
                ("scan_zero_size", lambda api: api.scan(0, 0)),
                ("disconnect", lambda api: api.disconnect()),
            ),
        )
        assert _state_shape(real.snapshot()) == _state_shape(fake.snapshot())
    finally:
        real.shutdown()


def test_connected_and_scanned_state_answers_the_same_way() -> None:
    real, fake = _real(), _fake()
    try:
        real.connect("127.0.0.1", 2331)
        fake.connect("127.0.0.1", 2331)
        _settle_real(real, lambda snapshot: snapshot.connected)
        assert _state_shape(real.snapshot()) == _state_shape(fake.snapshot())
        _compare(
            real,
            fake,
            (
                ("scan_zero_size", lambda api: api.scan(0, 0)),
                ("start_before_scan", lambda api: api.start_streaming()),
                ("write_before_scan", lambda api: api.write(0, b"x")),
            ),
        )

        real.scan(0x20000000, 0x400)
        fake.scan(0x20000000, 0x400)
        _settle_real(real, lambda snapshot: bool(snapshot.up_channels))
        assert _state_shape(real.snapshot()) == _state_shape(fake.snapshot())

        _compare(
            real,
            fake,
            (
                ("write_unknown_channel", lambda api: api.write(9, b"x")),
                ("write_negative", lambda api: api.write(-1, b"x")),
                ("write_empty", lambda api: api.write(0, b"")),
            ),
        )

        real.start_streaming()
        fake.start_streaming()
        _settle_real(real, lambda snapshot: snapshot.streaming)
        assert _state_shape(real.snapshot()) == _state_shape(fake.snapshot())

        real.write(0, b"hi")
        fake.write(0, b"hi")
        _settle_real(real, lambda snapshot: snapshot.tx_bytes == 2)
        assert real.snapshot().tx_bytes == fake.snapshot().tx_bytes == 2

        real.stop_streaming()
        fake.stop_streaming()
        _settle_real(real, lambda snapshot: not snapshot.streaming)
        assert _state_shape(real.snapshot()) == _state_shape(fake.snapshot())

        real.disconnect()
        fake.disconnect()
        assert _state_shape(real.snapshot()) == _state_shape(fake.snapshot())
    finally:
        real.shutdown()


def test_a_connect_failure_is_not_a_synchronous_raise_in_either() -> None:
    real = RttService(
        FakeSessionFactory(open_error=OSError("refused")), poll_interval_s=0.005
    )
    fake = _fake()
    fake.connect_error = OSError("refused")
    try:
        _compare(
            real,
            fake,
            (
                ("connect", lambda api: api.connect("127.0.0.1", 2331)),
            ),
        )
        _settle_real(real, lambda snapshot: snapshot.state is RttState.ERROR)
        assert _state_shape(real.snapshot()) == _state_shape(fake.snapshot())
    finally:
        real.shutdown()


def test_every_request_after_shutdown_is_refused_the_same_way() -> None:
    real, fake = _real(), _fake()
    real.shutdown()
    fake.shutdown()
    _compare(
        real,
        fake,
        (
            ("connect", lambda api: api.connect("127.0.0.1", 2331)),
            ("scan", lambda api: api.scan(0x20000000, 0x400)),
            ("start_streaming", lambda api: api.start_streaming()),
            ("stop_streaming", lambda api: api.stop_streaming()),
            ("write", lambda api: api.write(0, b"x")),
            ("disconnect", lambda api: api.disconnect()),
            ("snapshot", lambda api: api.snapshot()),
        ),
    )
    assert _state_shape(real.snapshot()) == _state_shape(fake.snapshot())
    assert isinstance(real.subscribe(_Ear()), type(fake.subscribe(_Ear())))


def test_a_snapshot_is_immutable_and_shared_by_both() -> None:
    real, fake = _real(), _fake()
    try:
        first = real.snapshot()
        assert first is real.snapshot()  # the cached value, not a fresh copy
        fake_first = fake.snapshot()
        assert fake_first is not fake.snapshot()  # the fake builds one on demand
        assert first.state is RttState.DISCONNECTED
    finally:
        real.shutdown()


def test_the_service_thread_does_not_outlive_the_comparison() -> None:
    real = _real()
    thread = real._thread  # noqa: SLF001 - the thread is the thing under test
    real.shutdown()
    assert not thread.is_alive()
    assert threading.current_thread() is not thread
