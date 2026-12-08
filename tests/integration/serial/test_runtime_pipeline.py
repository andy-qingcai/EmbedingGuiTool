"""End-to-end: scripted FakeTransport -> service/runner -> listener record stream.

Drives the whole ingest -> process chain of one session, including TX, a
framing switch with residual drain and the close flow, and asserts the exact
user-visible record sequence plus the capture content.
"""

from __future__ import annotations

import time
from dataclasses import dataclass

import pytest

from egt.shared.clock import ManualClock
from egt.tools.serial.application.session_service import SerialSessionService
from egt.tools.serial.domain.config import SerialConfig
from egt.tools.serial.domain.session import SessionState
from egt.tools.serial.domain.stream import Direction, FramingMode, RecordKind
from tests.support.fake_transport import (
    FakeCaptureStore,
    RecordingListener,
    ScriptedTransportFactory,
    TransportError,
    TransportErrorKind,
)

ENDPOINT = "loop://e2e"


def wait_until(predicate, timeout_s: float = 2.0, interval_s: float = 0.005) -> None:
    """Poll ``predicate`` on real time until it holds (bounded; no fixed sleeps)."""
    deadline = time.monotonic() + timeout_s
    while time.monotonic() < deadline:
        if predicate():
            return
        time.sleep(interval_s)
    raise AssertionError(f"condition not met within {timeout_s}s")


@dataclass
class Env:
    service: SerialSessionService
    factory: ScriptedTransportFactory
    listener: RecordingListener
    store: FakeCaptureStore


_ACTIVE_SERVICES: list[SerialSessionService] = []


@pytest.fixture(autouse=True)
def _join_workers_after_each_test() -> None:
    """No runner thread may leak out of a test (daemon threads idling forever)."""
    yield
    while _ACTIVE_SERVICES:
        _ACTIVE_SERVICES.pop().shutdown(2.0)


def make_env(*, capture: bool) -> Env:
    clock = ManualClock()
    factory = ScriptedTransportFactory(clock=clock)
    store = FakeCaptureStore() if capture else None
    service = SerialSessionService(factory, store, clock, stats_interval_s=0.1, idle_flush_s=0.1)
    listener = RecordingListener()
    service.subscribe(listener)
    _ACTIVE_SERVICES.append(service)
    return Env(service, factory, listener, store)


def test_full_record_stream_ingest_to_process_including_tx() -> None:
    env = make_env(capture=False)
    sid = env.service.open_session(SerialConfig(ENDPOINT))
    wait_until(lambda: (s := env.service.session(sid)) is not None
               and s.state is SessionState.OPEN)
    transport = env.factory.transport_for(ENDPOINT)

    # RX in two chunks: the second completes a half line.
    transport.queue_read(b"line1\nlin")
    transport.queue_read(b"e2\n")
    wait_until(lambda: any(r.text == "line2\n" for r in env.listener.all_records()))

    # TX travels verbatim.
    env.service.send(sid, b"ping")

    # A partial tail, flushed by the idle timer before we switch framing.
    transport.queue_read(b"resid")
    wait_until(lambda: any(r.text == "resid" and r.kind is RecordKind.DATA
                           for r in env.listener.all_records()))
    env.service.set_framing(sid, FramingMode.CHUNK)

    # In chunk mode, line endings no longer split records.
    transport.queue_read(b"a\nb")
    wait_until(lambda: any(r.data == b"a\nb" for r in env.listener.all_records()))
    env.service.close_session(sid)
    wait_until(lambda: env.service.session(sid) is None)

    # -- the full user-visible record stream, in order -------------------------
    records = env.listener.all_records()
    summaries = [(r.seq, r.direction, r.kind, r.data, r.text) for r in records]
    assert summaries == [
        (1, Direction.SYS, RecordKind.NOTICE, b"", records[0].text),
        (2, Direction.RX, RecordKind.LINE, b"line1\n", "line1\n"),
        (3, Direction.RX, RecordKind.LINE, b"line2\n", "line2\n"),
        (4, Direction.TX, RecordKind.DATA, b"ping", "ping"),
        (5, Direction.RX, RecordKind.DATA, b"resid", "resid"),
        (6, Direction.SYS, RecordKind.NOTICE, b"", records[5].text),
        (7, Direction.RX, RecordKind.DATA, b"a\nb", "a\nb"),
        (8, Direction.SYS, RecordKind.NOTICE, b"", records[7].text),
    ]
    assert records[0].text.startswith("已连接")
    assert records[5].text.startswith("分帧模式已切换为")
    assert records[7].text.startswith("已关闭")
    # Sequences are strictly gap-free 1..n across the whole session.
    assert [r.seq for r in records] == list(range(1, len(records) + 1))

    # State events match the notices 1:1 and in the same order.
    assert env.listener.states() == ["opening", "open", "open", "closing", "closed"]

    # The final CLOSED snapshot carries the final counters.
    final = env.listener.snapshots()[-1]
    assert final.state is SessionState.CLOSED
    assert final.stats.rx_bytes == len(b"line1\nline2\nresida\nb")
    assert final.stats.tx_bytes == 4
    assert final.framing is FramingMode.CHUNK


def test_full_stream_with_capture_written_in_stream_order() -> None:
    env = make_env(capture=True)
    sid = env.service.open_session(SerialConfig(ENDPOINT), capture=True)
    wait_until(lambda: (s := env.service.session(sid)) is not None
               and s.state is SessionState.OPEN)
    transport = env.factory.transport_for(ENDPOINT)
    transport.queue_read(b"hello\n")
    wait_until(lambda: any(r.text == "hello\n" for r in env.listener.all_records()))
    env.service.send(sid, b"hi")
    wait_until(lambda: any(r.direction is Direction.TX for r in env.listener.all_records()))
    env.service.close_session(sid)
    wait_until(lambda: env.service.session(sid) is None)

    sink = env.store.sinks[sid]
    # Every raw chunk, in arrival order: capture-start has no chunk.
    assert sink.chunks == [b"hello\n", b"hi"]
    # The sink mirrors the listener stream from the capture start onward (the
    # leading open notice predates the capture and is legitimately absent).
    first_seq = min(r.seq for r in sink.records)
    tail = [r for r in env.listener.all_records() if r.seq >= first_seq]
    assert [(r.direction, r.kind, r.text) for r in sink.records] == [
        (r.direction, r.kind, r.text) for r in tail
    ]
    assert sink.records[0].kind is RecordKind.NOTICE  # the capture-start notice
    assert sink.records[-1].text.startswith("已关闭")


def test_device_lost_midstream_reports_and_stays_listed() -> None:
    env = make_env(capture=False)
    sid = env.service.open_session(SerialConfig(ENDPOINT))
    wait_until(lambda: (s := env.service.session(sid)) is not None
               and s.state is SessionState.OPEN)
    transport = env.factory.transport_for(ENDPOINT)
    transport.queue_read(b"ok\n")
    transport.fail_reads_after(1, TransportError(TransportErrorKind.DEVICE_LOST, "拔了"))
    wait_until(lambda: (s := env.service.session(sid)) is not None
               and s.state is SessionState.ERROR)

    records = env.listener.all_records()
    assert [(r.kind, r.text[:5]) for r in records] == [
        (RecordKind.NOTICE, records[0].text[:5]),
        (RecordKind.LINE, "ok\n"),
        (RecordKind.NOTICE, records[2].text[:5]),
    ]
    assert records[2].text.startswith("设备已断开")
    snapshot = env.service.session(sid)
    assert snapshot.error is not None
    assert snapshot.error.kind.value == "device_lost"
    assert snapshot.stats.rx_bytes == 3
    # The user closes the dead session like any other.
    env.service.close_session(sid)
    wait_until(lambda: env.service.session(sid) is None)


def test_shown_bytes_equal_the_rx_counter_whatever_the_terminators() -> None:
    """What the hex view can show (sum of record.data) is what the counters report."""
    env = make_env(capture=False)
    sid = env.service.open_session(SerialConfig(ENDPOINT))
    wait_until(lambda: (s := env.service.session(sid)) is not None
               and s.state is SessionState.OPEN)
    transport = env.factory.transport_for(ENDPOINT)
    wire = b"line1\r\nlin" b"e2\n" b"tail without terminator"
    transport.queue_read(b"line1\r\nlin")
    transport.queue_read(b"e2\n")
    transport.queue_read(b"tail without terminator")
    wait_until(lambda: env.service.session(sid).stats.rx_bytes == len(wire))
    env.service.close_session(sid)  # the close flow drains the unterminated tail
    wait_until(lambda: env.service.session(sid) is None)

    rx = [r for r in env.listener.all_records() if r.direction is Direction.RX]
    assert b"".join(r.data for r in rx) == wire
    assert [(r.kind, r.data) for r in rx] == [
        (RecordKind.LINE, b"line1\r\n"),
        (RecordKind.LINE, b"line2\n"),
        (RecordKind.DATA, b"tail without terminator"),
    ]
    final = env.listener.snapshots()[-1]
    assert final.stats.rx_bytes == len(wire) == sum(r.length for r in rx)
