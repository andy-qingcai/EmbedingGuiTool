"""SerialSessionService tests: lifecycle, sending, failures, capture, concurrency.

Threading: the runner is a real thread, but the fake transport + manual clock
make every observation deterministic - no fixed sleeps, only bounded polling
(``wait_until``) on real time.
"""

from __future__ import annotations

import threading
import time
from dataclasses import dataclass

import pytest

from egt.shared.clock import ManualClock
from egt.tools.serial.application.dtos import PortInfo, SessionErrorKind
from egt.tools.serial.application.ports import (
    CaptureError,
    PortScanError,
    TransportError,
    TransportErrorKind,
)
from egt.tools.serial.application.session_service import MAX_SEND_BYTES, SerialSessionService
from egt.tools.serial.domain.config import SerialConfig
from egt.tools.serial.domain.errors import (
    ConfigError,
    PortInUseError,
    SessionNotFoundError,
    SessionNotOpenError,
)
from egt.tools.serial.domain.session import SessionState
from egt.tools.serial.domain.stream import Direction, FramingMode, RecordKind
from tests.support.fake_transport import (
    FailingListener,
    FakeCaptureStore,
    RecordingListener,
    ScriptedTransportFactory,
)


def wait_until(predicate, timeout_s: float = 2.0, interval_s: float = 0.005) -> None:
    """Poll ``predicate`` on real time until it holds (bounded; no fixed sleeps)."""
    deadline = time.monotonic() + timeout_s
    while time.monotonic() < deadline:
        if predicate():
            return
        time.sleep(interval_s)
    raise AssertionError(f"condition not met within {timeout_s}s")


def _outcome_of(callback, *args):
    """``callback(*args)`` run on another thread: its result, or the exception it raised."""
    try:
        return callback(*args)
    except Exception as exc:  # noqa: BLE001 - the exception is the observation
        return exc


#: Services created by the current test; the autouse fixture joins their workers.
_ACTIVE_SERVICES: list[SerialSessionService] = []


@pytest.fixture(autouse=True)
def _join_workers_after_each_test() -> None:
    """Shut every service down after each test: no runner thread may leak.

    A leaked runner is a daemon thread that idles forever; with the fake
    transport it would also busy-poll and starve the tests that follow.
    """
    yield
    while _ACTIVE_SERVICES:
        service = _ACTIVE_SERVICES.pop()
        service.shutdown(2.0)


@dataclass
class Harness:
    service: SerialSessionService
    factory: ScriptedTransportFactory
    listener: RecordingListener
    clock: ManualClock
    store: FakeCaptureStore | None

    def transport(self, endpoint: str):
        return self.factory.transport_for(endpoint)


def make_service(
    *,
    capture_store: FakeCaptureStore | None = None,
    port_scanner=None,
    stats_interval_s: float = 0.5,
    idle_flush_s: float = 0.1,
) -> Harness:
    clock = ManualClock()
    factory = ScriptedTransportFactory(clock=clock)
    listener = RecordingListener()
    service = SerialSessionService(
        factory,
        capture_store,
        clock,
        port_scanner=port_scanner,
        stats_interval_s=stats_interval_s,
        idle_flush_s=idle_flush_s,
    )
    service.subscribe(listener)
    _ACTIVE_SERVICES.append(service)
    return Harness(service, factory, listener, clock, capture_store)


def open_ok(
    harness: Harness,
    endpoint: str = "loop://a",
    *,
    capture: bool = False,
    **config_kw,
) -> str:
    sid = harness.service.open_session(SerialConfig(endpoint, **config_kw), capture=capture)
    wait_until(
        lambda: (s := harness.service.session(sid)) is not None
        and s.state is SessionState.OPEN
    )
    return sid


class FakePortScanner:
    """PortScanner double returning a fixed list (or raising)."""

    def __init__(self, ports: list[PortInfo] | None = None, error: Exception | None = None) -> None:
        self._ports = ports if ports is not None else [PortInfo(device="/dev/fake0")]
        self._error = error
        self.calls = 0

    def list_ports(self) -> list[PortInfo]:
        self.calls += 1
        if self._error is not None:
            raise self._error
        return list(self._ports)


class TestOpenLifecycle:
    def test_open_success_publishes_opening_then_open(self) -> None:
        harness = make_service()
        sid = harness.service.open_session(SerialConfig("loop://a"))
        assert len(sid) == 8
        int(sid, 16)  # it is hex
        assert harness.listener.states()[0] == "opening"
        wait_until(lambda: harness.service.session(sid) is not None
                   and harness.service.session(sid).state is SessionState.OPEN)
        assert harness.listener.states()[:2] == ["opening", "open"]
        records = harness.listener.all_records()
        assert records[0].kind is RecordKind.NOTICE
        assert "已连接" in records[0].text and "loop://a" in records[0].text
        assert harness.transport("loop://a").open_calls == 1
        assert len(harness.service.sessions()) == 1
        assert harness.service.session(sid).framing is FramingMode.LINE  # default

    def test_open_failure_arrives_as_error_snapshot(self) -> None:
        harness = make_service()
        harness.factory.prepare(
            "loop://bad", open_error=TransportError(TransportErrorKind.OPEN_FAILED, "没这个口")
        )
        sid = harness.service.open_session(SerialConfig("loop://bad"))
        wait_until(
            lambda: (s := harness.service.session(sid)) is not None
            and s.state is SessionState.ERROR
        )
        snapshot = harness.service.session(sid)
        assert snapshot.error is not None
        assert snapshot.error.kind is SessionErrorKind.OPEN_FAILED
        assert snapshot.error.message == "打开失败：loop://bad（没这个口）"
        notices = [r for r in harness.listener.all_records() if r.kind is RecordKind.NOTICE]
        assert any("打开失败" in r.text for r in notices)
        # An errored session stays listed so the user can read what happened.
        assert harness.service.session(sid) is not None
        assert harness.transport("loop://bad").close_calls >= 1

    def test_close_flow_removes_the_session(self) -> None:
        harness = make_service()
        sid = open_ok(harness, "loop://c")
        harness.service.close_session(sid)
        wait_until(lambda: harness.service.session(sid) is None)
        assert harness.service.sessions() == []
        assert harness.listener.states()[-2:] == ["closing", "closed"]
        notices = [r.text for r in harness.listener.all_records() if r.kind is RecordKind.NOTICE]
        assert any("已关闭" in text for text in notices)
        assert harness.transport("loop://c").close_calls >= 1

    def test_close_unknown_session_raises(self) -> None:
        harness = make_service()
        with pytest.raises(SessionNotFoundError):
            harness.service.close_session("does-not-exist")

    def test_snapshot_revisions_never_decrease(self) -> None:
        harness = make_service()
        sid = open_ok(harness, "loop://rev")
        harness.service.close_session(sid)
        wait_until(lambda: harness.service.session(sid) is None)
        revisions = [s.revision for s in harness.listener.snapshots()
                     if s.session_id == sid]
        assert revisions == sorted(revisions)
        assert len(set(revisions)) == len(revisions)


class TestEndpointOccupancy:
    def test_device_endpoint_is_exclusive(self) -> None:
        harness = make_service()
        sid = open_ok(harness, "/dev/ttyUSB0")
        assert harness.service.is_endpoint_busy("/dev/ttyUSB0")
        with pytest.raises(PortInUseError):
            harness.service.open_session(SerialConfig("/dev/ttyUSB0"))
        harness.service.close_session(sid)
        wait_until(lambda: not harness.service.is_endpoint_busy("/dev/ttyUSB0"))

    def test_virtual_endpoint_allows_parallel_sessions(self) -> None:
        harness = make_service()
        sid_a = open_ok(harness, "loop://v")
        sid_b = open_ok(harness, "loop://v")
        assert sid_a != sid_b
        assert not harness.service.is_endpoint_busy("loop://v")
        assert len(harness.service.sessions()) == 2


class TestSending:
    def test_send_queues_payload_and_produces_tx_record(self) -> None:
        harness = make_service()
        sid = open_ok(harness, "loop://tx")
        assert harness.service.send(sid, b"ping") == 4
        wait_until(
            lambda: any(
                r.direction is Direction.TX and r.data == b"ping"
                for r in harness.listener.all_records()
            )
        )
        assert harness.transport("loop://tx").written == [b"ping"]
        wait_until(lambda: (s := harness.service.session(sid)) is not None
                   and s.stats.tx_bytes == 4)

    def test_send_before_open_raises(self) -> None:
        harness = make_service()
        gate = threading.Event()
        harness.factory.prepare("loop://gated", open_gate=gate)
        sid = harness.service.open_session(SerialConfig("loop://gated"))
        # Deterministically still OPENING: the worker is blocked inside open().
        wait_until(lambda: harness.service.session(sid) is not None)
        assert harness.service.session(sid).state is SessionState.OPENING
        with pytest.raises(SessionNotOpenError):
            harness.service.send(sid, b"x")
        gate.set()
        wait_until(lambda: (s := harness.service.session(sid)) is not None
                   and s.state is SessionState.OPEN)
        assert harness.service.send(sid, b"x") == 1

    def test_send_to_unknown_session_raises(self) -> None:
        harness = make_service()
        with pytest.raises(SessionNotFoundError):
            harness.service.send("nope", b"x")

    def test_oversized_payload_is_rejected(self) -> None:
        harness = make_service()
        with pytest.raises(ConfigError):
            harness.service.send("nope", b"x" * (MAX_SEND_BYTES + 1))

    def test_send_after_read_failure_raises_not_open(self) -> None:
        harness = make_service()
        sid = open_ok(harness, "loop://fail-send")
        transport = harness.transport("loop://fail-send")
        transport.fail_reads_after(0, TransportError(TransportErrorKind.READ_FAILED, "x"))
        wait_until(lambda: (s := harness.service.session(sid)) is not None
                   and s.state is SessionState.ERROR)
        with pytest.raises(SessionNotOpenError):
            harness.service.send(sid, b"x")

    def test_a_send_that_lost_the_race_is_announced_never_swallowed(self) -> None:
        """``send`` returns "accepted"; if the session dies before the worker
        writes, those bytes never reach the wire. The caller was already told
        they were taken - so the drop has to be said out loud."""
        harness = make_service()
        sid = open_ok(harness, "loop://racy")
        transport = harness.transport("loop://racy")
        gate = threading.Event()
        transport.read_gate = gate  # the worker is parked inside one read
        wait_until(lambda: transport.read_gates_taken == 1)
        # The device dies under that read - but only once the read is released.
        transport.fail_reads_after(0, TransportError(TransportErrorKind.READ_FAILED, "被拔了"))
        assert harness.service.send(sid, b"ping") == 4  # still OPEN for the caller: accepted
        gate.set()
        wait_until(lambda: (s := harness.service.session(sid)) is not None
                   and s.state is SessionState.ERROR)
        wait_until(
            lambda: any(
                r.kind is RecordKind.NOTICE and "发送已取消" in r.text
                for r in harness.listener.all_records()
            )
        )
        notices = [r.text for r in harness.listener.all_records() if r.kind is RecordKind.NOTICE]
        assert any("4 字节" in t and "发送已取消" in t for t in notices)
        assert transport.written == []  # and the truth is visible: nothing was written
        wait_until(lambda: not harness.service.session(sid).stats.tx_bytes)
        assert harness.service.session(sid).stats.tx_bytes == 0


class TestTransportFailures:
    def test_read_failure_enters_error(self) -> None:
        harness = make_service()
        sid = open_ok(harness, "loop://readfail")
        harness.transport("loop://readfail").queue_read(b"ok\n")
        harness.transport("loop://readfail").fail_reads_after(
            1, TransportError(TransportErrorKind.READ_FAILED, "驱动抽风")
        )
        wait_until(lambda: (s := harness.service.session(sid)) is not None
                   and s.state is SessionState.ERROR)
        snapshot = harness.service.session(sid)
        assert snapshot.error.kind is SessionErrorKind.READ_FAILED
        notices = [r.text for r in harness.listener.all_records() if r.kind is RecordKind.NOTICE]
        assert any("读取失败" in t and "驱动抽风" in t for t in notices)

    def test_device_lost_maps_to_device_lost_kind(self) -> None:
        harness = make_service()
        sid = open_ok(harness, "loop://lost")
        harness.transport("loop://lost").fail_reads_after(
            0, TransportError(TransportErrorKind.DEVICE_LOST, "被拔了")
        )
        wait_until(lambda: (s := harness.service.session(sid)) is not None
                   and s.state is SessionState.ERROR)
        assert harness.service.session(sid).error.kind is SessionErrorKind.DEVICE_LOST
        notices = [r.text for r in harness.listener.all_records() if r.kind is RecordKind.NOTICE]
        assert any("设备已断开" in t for t in notices)

    def test_write_failure_enters_error_and_stays_listed(self) -> None:
        harness = make_service()
        sid = open_ok(harness, "loop://writefail")
        harness.transport("loop://writefail").fail_writes_after(
            0, TransportError(TransportErrorKind.WRITE_FAILED, "堵死")
        )
        harness.service.send(sid, b"hello")
        wait_until(lambda: (s := harness.service.session(sid)) is not None
                   and s.state is SessionState.ERROR)
        snapshot = harness.service.session(sid)
        assert snapshot.error.kind is SessionErrorKind.WRITE_FAILED
        assert harness.transport("loop://writefail").is_open is False
        # The session can still be closed from ERROR.
        harness.service.close_session(sid)
        wait_until(lambda: harness.service.session(sid) is None)

    def test_errored_session_survives_until_closed(self) -> None:
        harness = make_service()
        sid = open_ok(harness, "loop://stuck")
        harness.transport("loop://stuck").fail_reads_after(
            0, TransportError(TransportErrorKind.READ_FAILED, "x")
        )
        wait_until(lambda: (s := harness.service.session(sid)) is not None
                   and s.state is SessionState.ERROR)
        time.sleep(0.01)  # no busy spin: it just waits for commands
        assert harness.service.session(sid) is not None


class TestProcessingOptions:
    def test_set_framing_drains_residual_and_publishes_notice(self) -> None:
        harness = make_service(idle_flush_s=0.1)
        sid = open_ok(harness, "loop://frame")
        harness.transport("loop://frame").queue_read(b"partial")
        wait_until(lambda: any(r.text == "partial" for r in harness.listener.all_records()))
        harness.service.set_framing(sid, FramingMode.CHUNK)
        wait_until(
            lambda: (s := harness.service.session(sid)) is not None
            and s.framing is FramingMode.CHUNK
        )
        notices = [r.text for r in harness.listener.all_records() if r.kind is RecordKind.NOTICE]
        assert any("分帧模式已切换为 chunk" in t for t in notices)
        # Records now bypass line splitting entirely.
        harness.transport("loop://frame").queue_read(b"still\nwhole")
        wait_until(lambda: any(r.data == b"still\nwhole" for r in harness.listener.all_records()))

    def test_set_encoding_changes_decoding(self) -> None:
        harness = make_service()
        sid = open_ok(harness, "loop://enc")
        harness.service.set_encoding(sid, "gbk")
        wait_until(lambda: (s := harness.service.session(sid)) is not None
                   and s.encoding == "gbk")
        harness.transport("loop://enc").queue_read("温度".encode("gbk") + b"\n")
        wait_until(lambda: any(r.text == "温度\n" for r in harness.listener.all_records()))

    def test_set_encoding_unknown_codec_raises_synchronously(self) -> None:
        harness = make_service()
        sid = open_ok(harness, "loop://enc2")
        with pytest.raises(ConfigError, match="no-such"):
            harness.service.set_encoding(sid, "no-such-codec")
        assert harness.service.session(sid).encoding == "utf-8"

    def test_set_framing_unknown_mode_raises_synchronously(self) -> None:
        harness = make_service()
        sid = open_ok(harness, "loop://frame2")
        with pytest.raises(ValueError):
            harness.service.set_framing(sid, "nope")  # type: ignore[arg-value]

    def test_set_framing_unknown_session_raises(self) -> None:
        harness = make_service()
        with pytest.raises(SessionNotFoundError):
            harness.service.set_framing("ghost", FramingMode.LINE)


class TestStats:
    def test_stats_are_throttled_while_data_flows(self) -> None:
        harness = make_service(stats_interval_s=0.1)
        open_ok(harness, "loop://stats")
        harness.transport("loop://stats").queue_read(b"1234")
        wait_until(lambda: len(harness.listener.stats_events()) >= 1)
        stats = harness.listener.stats_events()[-1].stats
        assert stats.rx_bytes == 4
        assert stats.rx_rate_bps > 0  # the sample is inside the 1 s rate window

    def test_no_stats_without_data_flow(self) -> None:
        harness = make_service(stats_interval_s=0.1)
        open_ok(harness, "loop://quiet")
        time.sleep(0.02)  # idle: several worker polls, no data, no stats
        assert harness.listener.stats_events() == []


class TestCapture:
    def test_capture_without_store_is_rejected(self) -> None:
        harness = make_service()  # no capture store wired
        with pytest.raises(CaptureError):
            harness.service.open_session(SerialConfig("loop://cap"), capture=True)
        assert harness.service.sessions() == []
        sid = open_ok(harness, "loop://cap2")
        with pytest.raises(CaptureError):
            harness.service.set_capture(sid, True)

    def test_capture_store_create_failure_leaves_no_session(self) -> None:
        harness = make_service(capture_store=FakeCaptureStore(fail_on_create=True))
        with pytest.raises(CaptureError):
            harness.service.open_session(SerialConfig("loop://cap"), capture=True)
        assert harness.service.sessions() == []
        assert harness.service.session("anything") is None

    def test_turning_capture_on_creates_the_files_outside_the_service_lock(self) -> None:
        """Creating capture files is disk I/O; the service lock guards tables.
        While the files are being made, every other session's snapshots must
        keep flowing - a slow disk must not stall the whole tool."""
        harness = make_service(capture_store=FakeCaptureStore())
        sid = open_ok(harness, "loop://caplock")
        store = harness.store
        assert store is not None
        gate = threading.Event()
        entered = threading.Event()
        real_create = store.create

        def slow_create(session_id: str, label: str):
            entered.set()
            gate.wait(5.0)  # a slow disk, held until the test lets go
            return real_create(session_id, label)

        store.create = slow_create  # type: ignore[method-assign]
        switching = threading.Thread(
            target=harness.service.set_capture, args=(sid, True), daemon=True
        )
        switching.start()
        assert entered.wait(2.0)
        try:
            answered = threading.Event()

            def query() -> None:
                harness.service.sessions()
                answered.set()

            threading.Thread(target=query, daemon=True).start()
            # The files are still being created, yet the lock is free: the query answers.
            assert answered.wait(1.0), "the service lock was held while capture files were made"
        finally:
            gate.set()
        switching.join(2.0)
        wait_until(
            lambda: (s := harness.service.session(sid)) is not None and s.capture is not None
        )

    def test_capture_files_made_for_a_session_that_closed_meanwhile_are_closed(self) -> None:
        """The files are made outside the lock. If the session closes in between
        they belong to nobody: closed again, and the caller is told the session
        is gone rather than handed a capture that will never run."""
        harness = make_service(capture_store=FakeCaptureStore())
        sid = open_ok(harness, "loop://capgone")
        store = harness.store
        assert store is not None
        gate = threading.Event()
        entered = threading.Event()
        real_create = store.create

        def slow_create(session_id: str, label: str):
            entered.set()
            gate.wait(5.0)
            return real_create(session_id, label)

        store.create = slow_create  # type: ignore[method-assign]
        results: list[object] = []
        switching = threading.Thread(
            target=lambda: results.append(_outcome_of(harness.service.set_capture, sid, True)),
            daemon=True,
        )
        switching.start()
        assert entered.wait(2.0)
        harness.service.close_session(sid)
        wait_until(lambda: harness.service.session(sid) is None)
        gate.set()
        switching.join(2.0)
        assert isinstance(results[0], SessionNotFoundError)
        assert store.sinks[sid].close_calls == 1

    def test_capture_streams_chunks_and_records(self) -> None:
        store = FakeCaptureStore()
        harness = make_service(capture_store=store)
        sid = open_ok(harness, "loop://cap3", capture=True)
        sink = store.sinks[sid]
        harness.transport("loop://cap3").queue_read(b"hello\n")
        harness.service.send(sid, b"echo")
        wait_until(lambda: any(r.direction is Direction.TX for r in harness.listener.all_records()))
        wait_until(lambda: b"hello\n" in sink.chunks and b"echo" in sink.chunks)
        kinds = [r.kind for r in sink.records]
        assert RecordKind.NOTICE in kinds  # notices are captured too
        assert any(r.text == "hello\n" for r in sink.records)
        wait_until(
            lambda: (s := harness.service.session(sid)) is not None
            and s.capture is not None
        )
        assert sink.info.bytes_written > 0  # the sink itself holds the byte counter
        assert any("落盘已开始" in r.text for r in harness.listener.all_records()
                   if r.kind is RecordKind.NOTICE)

    def test_set_capture_off_stops_streaming(self) -> None:
        store = FakeCaptureStore()
        harness = make_service(capture_store=store)
        sid = open_ok(harness, "loop://cap4", capture=True)
        assert harness.service.set_capture(sid, False) is None
        wait_until(
            lambda: (s := harness.service.session(sid)) is not None
            and s.capture is None
        )
        assert store.sinks[sid].close_calls == 1
        assert any("落盘已停止" in r.text for r in harness.listener.all_records()
                   if r.kind is RecordKind.NOTICE)
        # Data keeps flowing after capture stopped, uncaptured.
        before = len(store.sinks[sid].chunks)
        harness.transport("loop://cap4").queue_read(b"late\n")
        wait_until(lambda: any(r.text == "late\n" for r in harness.listener.all_records()))
        assert len(store.sinks[sid].chunks) == before

    def test_capture_write_failure_does_not_touch_the_session(self) -> None:
        store = FakeCaptureStore(fail_on="chunk")
        harness = make_service(capture_store=store)
        sid = open_ok(harness, "loop://cap5", capture=True)
        harness.transport("loop://cap5").queue_read(b"abc\n")
        wait_until(
            lambda: (s := harness.service.session(sid)) is not None
            and s.error is not None and s.error.kind is SessionErrorKind.CAPTURE_FAILED
        )
        snapshot = harness.service.session(sid)
        assert snapshot.state is SessionState.OPEN  # NOT an error state
        assert snapshot.capture is None  # capture stopped itself
        assert any("落盘失败" in r.text for r in harness.listener.all_records()
                   if r.kind is RecordKind.NOTICE)
        # The session keeps processing data afterwards.
        harness.transport("loop://cap5").queue_read(b"def\n")
        wait_until(lambda: any(r.text == "def\n" for r in harness.listener.all_records()))
        assert harness.service.session(sid).state is SessionState.OPEN

    def test_capture_store_create_failure_on_runtime_set_capture(self) -> None:
        store = FakeCaptureStore()  # fine at first, then broken
        harness = make_service(capture_store=store)
        sid = open_ok(harness, "loop://cap6")
        store.fail_on_create = True
        with pytest.raises(CaptureError):
            harness.service.set_capture(sid, True)
        assert harness.service.session(sid).capture is None


class TestListeners:
    def test_callbacks_run_on_worker_threads(self) -> None:
        harness = make_service()
        open_ok(harness, "loop://thr")
        harness.transport("loop://thr").queue_read(b"x\n")
        wait_until(lambda: harness.listener.all_records())
        main_ident = threading.get_ident()
        # OPENING is dispatched on the caller thread by design; everything the
        # runner produces (records, state changes) must arrive on the worker.
        record_events = [e for e in harness.listener.events if e.kind == "records"]
        assert record_events and record_events[0].thread_ident != main_ident
        changed_after_open = [
            e for e in harness.listener.events
            if e.kind == "changed" and e.payload.state is SessionState.OPEN
        ]
        assert changed_after_open and changed_after_open[0].thread_ident != main_ident

    def test_failing_listener_is_isolated(self) -> None:
        harness = make_service()
        bad = FailingListener()
        harness.service.subscribe(bad)
        sid = open_ok(harness, "loop://iso")  # listeners already ran and raised
        assert bad.calls >= 1
        harness.transport("loop://iso").queue_read(b"still\n")
        wait_until(lambda: any(r.text == "still\n" for r in harness.listener.all_records()))
        assert harness.service.session(sid).state is SessionState.OPEN

    def test_unsubscribe_stops_delivery(self) -> None:
        harness = make_service()
        listener = RecordingListener()
        unsubscribe = harness.service.subscribe(listener)
        unsubscribe()
        unsubscribe()  # idempotent
        open_ok(harness, "loop://unsub")
        harness.transport("loop://unsub").queue_read(b"x\n")
        wait_until(lambda: harness.listener.all_records())
        assert listener.events == []


class TestConcurrency:
    def test_five_sessions_do_not_cross_talk(self) -> None:
        harness = make_service()
        endpoints = [f"loop://multi{i}" for i in range(5)]
        sids = [open_ok(harness, ep) for ep in endpoints]
        assert len(harness.service.sessions()) == 5
        for endpoint, sid in zip(endpoints, sids, strict=True):
            marker = endpoint[-1].encode()  # b"0" .. b"4"
            harness.transport(endpoint).queue_read(b"line-%s\n" % marker)
            harness.service.send(sid, b"out-%s" % marker)
        expected_total = 5 * 3  # open notice + one RX line + one TX record per session
        wait_until(lambda: len(harness.listener.all_records()) >= expected_total)
        records = harness.listener.all_records()
        for endpoint, sid in zip(endpoints, sids, strict=True):
            marker = endpoint[-1].encode()
            mine = [r for r in records if r.session_id == sid]
            rx = [r for r in mine if r.direction is Direction.RX]
            tx = [r for r in mine if r.direction is Direction.TX]
            assert len(rx) == 1 and rx[0].data == b"line-%s\n" % marker  # wire bytes
            assert rx[0].text == f"line-{marker.decode()}\n"
            assert len(tx) == 1 and tx[0].data == b"out-%s" % marker
            # Sequences are per-session, gap-free and include the open notice.
            seqs = sorted(r.seq for r in mine)
            assert seqs == list(range(1, len(mine) + 1))

    def test_close_all_closes_every_session(self) -> None:
        harness = make_service()
        for i in range(3):
            open_ok(harness, f"loop://all{i}")
        harness.service.close_all()
        wait_until(lambda: harness.service.sessions() == [])


class TestShutdown:
    def test_shutdown_joins_workers_and_disables_open(self) -> None:
        harness = make_service()
        open_ok(harness, "loop://down1")
        open_ok(harness, "loop://down2")
        harness.service.shutdown(3.0)
        assert harness.service.sessions() == []
        workers = [t for t in threading.enumerate() if t.name.startswith("serial-")]
        assert workers == [] or all(not t.is_alive() for t in workers)
        with pytest.raises(RuntimeError):
            harness.service.open_session(SerialConfig("loop://down3"))
        harness.service.shutdown(3.0)  # idempotent

    def test_shutdown_is_safe_when_nothing_is_open(self) -> None:
        harness = make_service()
        harness.service.shutdown(1.0)
        with pytest.raises(RuntimeError):
            harness.service.open_session(SerialConfig("loop://x"))


class TestPortScanning:
    def test_list_ports_delegates_to_the_scanner(self) -> None:
        scanner = FakePortScanner([PortInfo(device="/dev/fake0", description="Demo")])
        harness = make_service(port_scanner=scanner)
        ports = harness.service.list_ports()
        assert scanner.calls == 1
        assert [p.device for p in ports] == ["/dev/fake0"]

    def test_list_ports_without_scanner_is_empty(self) -> None:
        harness = make_service()
        assert harness.service.list_ports() == []

    def test_scanner_failures_become_port_scan_errors(self) -> None:
        harness = make_service(port_scanner=FakePortScanner(error=OSError("usb gone")))
        with pytest.raises(PortScanError):
            harness.service.list_ports()
        harness2 = make_service(port_scanner=FakePortScanner(error=PortScanError("直接抛")))
        with pytest.raises(PortScanError):
            harness2.service.list_ports()


class TestInvalidConstruction:
    def test_non_positive_intervals_are_rejected(self) -> None:
        factory = ScriptedTransportFactory()
        with pytest.raises(ValueError, match="stats_interval_s"):
            SerialSessionService(factory, None, stats_interval_s=0)
        with pytest.raises(ValueError, match="idle_flush_s"):
            SerialSessionService(factory, None, idle_flush_s=-1)
