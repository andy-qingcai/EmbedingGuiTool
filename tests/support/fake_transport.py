"""Offline test doubles for the serial tool: transport, capture, listener.

``FakeTransport`` is a fake protocol peer, not a function stub: it holds a
scripted read queue, records every write and can be programmed to fail
(open / after N reads / write). When a ``Clock`` is injected, each read timeout
also advances that clock by the waited timeout, so a threaded ``SessionRunner``
can be driven deterministically without sleeps.

``ScriptedTransportFactory`` hands out pre-registered transports so tests can
script them *before* ``open_session`` spawns the worker.
"""

from __future__ import annotations

import threading
import time
from collections import deque
from collections.abc import Sequence
from dataclasses import dataclass
from pathlib import Path

from egt.shared.clock import Clock
from egt.tools.serial.application.dtos import CaptureInfo, SessionSnapshot
from egt.tools.serial.application.ports import CaptureError, TransportError, TransportErrorKind
from egt.tools.serial.domain.config import SerialConfig
from egt.tools.serial.domain.stream import DataChunk, StreamRecord

#: Idle reads sleep this long in real time when no clock is injected (keeps
#: unclocked tests gentle without weakening determinism).
_REAL_IDLE_SLEEP_CAP_S = 0.01
#: When a clock is injected the *logic* runs on fake time, but a tiny real
#: breather keeps an idle runner from hot-spinning the GIL while other tests
#: run. Determinism is untouched: the clock advances by the full timeout.
_CLOCKED_IDLE_BREATHER_S = 0.001


class FakeTransport:
    """A scripted serial peer. All mutating calls are thread-safe."""

    def __init__(
        self,
        endpoint: str = "fake://device",
        *,
        clock: Clock | None = None,
        open_error: TransportError | None = None,
    ) -> None:
        self._endpoint = endpoint
        self._clock = clock
        self._lock = threading.Lock()
        self._rx: deque[bytes] = deque()
        self._is_open = False
        # Programmable failures (set any time before the call happens):
        self.open_error: TransportError | None = open_error
        #: When set, ``open()`` blocks on this event first: lets a test pin the
        #: session in OPENING (or open a blocked device later) deterministically.
        self.open_gate: threading.Event | None = None
        #: One-shot: when set, the *next* ``read()`` blocks on this event before
        #: it looks at its script. Lets a test act while the worker is known to
        #: be busy inside one read (``read_gates_taken`` says it has arrived).
        self.read_gate: threading.Event | None = None
        self.read_gates_taken = 0
        self.read_error: TransportError | None = None
        self.read_error_after: int = 0  # successful reads still allowed before raising
        self.write_error: TransportError | None = None
        self.write_error_after: int = 0
        # Observability for tests:
        self.open_calls = 0
        self.close_calls = 0
        self.read_calls = 0
        self.read_timeouts = 0
        self.write_calls = 0
        self.written: list[bytes] = []

    # -- transport port ------------------------------------------------------

    @property
    def endpoint(self) -> str:
        return self._endpoint

    @property
    def is_open(self) -> bool:
        with self._lock:
            return self._is_open

    def open(self) -> None:
        with self._lock:
            self.open_calls += 1
        if self.open_gate is not None:
            self.open_gate.wait()  # parked "device": the test decides when to open
        with self._lock:
            if self.open_error is not None:
                raise self.open_error
            self._is_open = True

    def read(self, timeout: float, max_bytes: int = 65536) -> bytes:
        gate = self._take_read_gate()
        if gate is not None:
            gate.wait()  # parked "device": the test decides when this read goes on
        with self._lock:
            self.read_calls += 1
            if not self._is_open:
                raise TransportError(TransportErrorKind.READ_FAILED, "transport is not open")
            if self.read_error is not None and self.read_error_after <= 0:
                error = self.read_error
                self.read_error = None
                raise error
            if self._rx:
                head = self._rx[0]
                if len(head) <= max_bytes:
                    self._rx.popleft()
                else:
                    self._rx[0] = head[max_bytes:]
                    head = head[:max_bytes]
                if self.read_error is not None:
                    self.read_error_after -= 1
                return head
        # Timeout: nothing scripted. Advance an injected clock so a runner's
        # idle timers (idle flush, stats throttle) move deterministically.
        with self._lock:
            self.read_timeouts += 1
        if self._clock is not None:
            self._clock.advance(int(timeout * 1_000_000_000))
            time.sleep(_CLOCKED_IDLE_BREATHER_S)
        else:
            time.sleep(min(timeout, _REAL_IDLE_SLEEP_CAP_S))
        return b""

    def write(self, data: bytes) -> int:
        data = bytes(data)
        with self._lock:
            self.write_calls += 1
            if not self._is_open:
                raise TransportError(TransportErrorKind.WRITE_FAILED, "transport is not open")
            if self.write_error is not None and self.write_error_after <= 0:
                error = self.write_error
                self.write_error = None
                raise error
            if self.write_error is not None:
                self.write_error_after -= 1
            self.written.append(data)
        return len(data)

    def close(self) -> None:
        with self._lock:
            self.close_calls += 1
            self._is_open = False

    # -- scripting (test thread) ----------------------------------------------

    def queue_read(self, data: bytes) -> None:
        """Script one future read result (split further only by ``max_bytes``)."""
        with self._lock:
            self._rx.append(bytes(data))

    def fail_reads_after(self, successful_reads: int, error: TransportError) -> None:
        """Raise ``error`` on the read after ``successful_reads`` more successes."""
        with self._lock:
            self.read_error = error
            self.read_error_after = max(successful_reads, 0)

    def fail_writes_after(self, successful_writes: int, error: TransportError) -> None:
        with self._lock:
            self.write_error = error
            self.write_error_after = max(successful_writes, 0)

    def _take_read_gate(self) -> threading.Event | None:
        """Claim the one-shot read gate; counts that the worker has arrived at it."""
        with self._lock:
            gate, self.read_gate = self.read_gate, None
            if gate is not None:
                self.read_gates_taken += 1
            return gate


class ScriptedTransportFactory:
    """``TransportFactory`` double: creates FakeTransports, remembers them.

    ``prepare`` registers scripting for an endpoint *before* the service
    creates its transport, which removes the race between ``open_session``
    returning and the worker opening the transport.
    """

    def __init__(self, *, clock: Clock | None = None) -> None:
        self._clock = clock
        self._prepared: dict[str, tuple[TransportError | None, threading.Event | None]] = {}
        self.created: list[FakeTransport] = []
        self._by_endpoint: dict[str, FakeTransport] = {}

    def supports(self, endpoint: str) -> bool:
        return True

    def create(self, config: SerialConfig) -> FakeTransport:
        open_error, open_gate = self._prepared.pop(config.endpoint, (None, None))
        transport = FakeTransport(config.endpoint, clock=self._clock, open_error=open_error)
        transport.open_gate = open_gate
        self.created.append(transport)
        self._by_endpoint.setdefault(config.endpoint, transport)
        return transport

    def prepare(
        self,
        endpoint: str,
        *,
        open_error: TransportError | None = None,
        open_gate: threading.Event | None = None,
    ) -> None:
        """Pre-register open behaviour for the next transport of ``endpoint``.

        Needed because the transport is created *inside* ``open_session`` while
        the worker may start opening it immediately afterwards.
        """
        self._prepared[endpoint] = (open_error, open_gate)

    def transport_for(self, endpoint: str) -> FakeTransport:
        return self._by_endpoint[endpoint]

    @property
    def last(self) -> FakeTransport:
        return self.created[-1]


# -- capture doubles ------------------------------------------------------------


class FakeCaptureSink:
    """CaptureSink double: records chunks/records, optionally fails on demand."""

    def __init__(
        self,
        session_id: str,
        *,
        fail_on: str | None = None,  # None | "chunk" | "record" | "close"
        started_at_ns: int = 0,
    ) -> None:
        self.session_id = session_id
        self._fail_on = fail_on
        self.chunks: list[bytes] = []
        self.records: list[StreamRecord] = []
        self.flush_calls = 0
        self.close_calls = 0
        self._bytes_written = 0
        self._started_at_ns = started_at_ns

    @property
    def info(self) -> CaptureInfo:
        return CaptureInfo(
            raw_path=Path(f"fake-capture/{self.session_id}/raw.bin"),
            text_path=Path(f"fake-capture/{self.session_id}/text.log"),
            started_at_ns=self._started_at_ns,
            bytes_written=self._bytes_written,
        )

    def write_chunk(self, chunk: DataChunk) -> None:
        if self._fail_on == "chunk":
            raise CaptureError("注入的落盘写块失败")
        self.chunks.append(bytes(chunk.data))
        self._bytes_written += len(chunk.data)

    def write_record(self, record: StreamRecord) -> None:
        if self._fail_on == "record":
            raise CaptureError("注入的落盘写记录失败")
        self.records.append(record)
        self._bytes_written += len(record.data)

    def flush(self) -> None:
        self.flush_calls += 1

    def close(self) -> None:
        if self._fail_on == "close":
            raise CaptureError("注入的落盘关闭失败")
        self.close_calls += 1


class FakeCaptureStore:
    """CaptureStore double: hands out FakeCaptureSinks and keeps them by id."""

    def __init__(
        self,
        *,
        fail_on_create: bool = False,
        fail_on: str | None = None,
        started_at_ns: int = 0,
    ) -> None:
        self.sinks: dict[str, FakeCaptureSink] = {}
        self.create_calls = 0
        self.fail_on_create = fail_on_create  # public: tests flip it mid-run
        self.fail_on = fail_on
        self.started_at_ns = started_at_ns

    def create(self, session_id: str, label: str) -> FakeCaptureSink:
        self.create_calls += 1
        if self.fail_on_create:
            raise CaptureError("注入的落盘创建失败")
        sink = FakeCaptureSink(session_id, fail_on=self.fail_on, started_at_ns=self.started_at_ns)
        self.sinks[session_id] = sink
        return sink


# -- listener double --------------------------------------------------------------


@dataclass
class RecordedEvent:
    """One callback arrival, tagged with the thread that delivered it."""

    kind: str  # "records" | "changed" | "stats"
    payload: object
    thread_ident: int


class RecordingListener:
    """SessionListener double: thread-safely records every callback in order."""

    def __init__(self) -> None:
        self._lock = threading.Lock()
        self.events: list[RecordedEvent] = []

    def on_records(self, session_id: str, records: Sequence[StreamRecord]) -> None:
        with self._lock:
            self.events.append(RecordedEvent("records", list(records), threading.get_ident()))

    def on_session_changed(self, snapshot: SessionSnapshot) -> None:
        with self._lock:
            self.events.append(RecordedEvent("changed", snapshot, threading.get_ident()))

    def on_stats(self, snapshot: SessionSnapshot) -> None:
        with self._lock:
            self.events.append(RecordedEvent("stats", snapshot, threading.get_ident()))

    # -- convenient views (thread-safe snapshots of the recorded history) ------

    def all_records(self) -> list[StreamRecord]:
        with self._lock:
            return [r for event in self.events if event.kind == "records" for r in event.payload]

    def snapshots(self) -> list[SessionSnapshot]:
        with self._lock:
            return [e.payload for e in self.events if e.kind == "changed"]

    def states(self) -> list[str]:
        return [s.state.value for s in self.snapshots()]

    def stats_events(self) -> list[SessionSnapshot]:
        with self._lock:
            return [e.payload for e in self.events if e.kind == "stats"]

    def latest_snapshot(self) -> SessionSnapshot | None:
        with self._lock:
            for event in reversed(self.events):
                if event.kind == "changed":
                    return event.payload
        return None


class FailingListener:
    """A listener whose every callback raises (isolation test fodder)."""

    def __init__(self, message: str = "注入的监听器异常") -> None:
        self._message = message
        self.calls = 0

    def on_records(self, session_id: str, records: Sequence[StreamRecord]) -> None:
        self.calls += 1
        raise RuntimeError(self._message)

    def on_session_changed(self, snapshot: SessionSnapshot) -> None:
        self.calls += 1
        raise RuntimeError(self._message)

    def on_stats(self, snapshot: SessionSnapshot) -> None:
        self.calls += 1
        raise RuntimeError(self._message)


__all__ = [
    "FakeCaptureSink",
    "FakeCaptureStore",
    "FakeTransport",
    "FailingListener",
    "RecordingListener",
    "ScriptedTransportFactory",
    "TransportError",
    "TransportErrorKind",
]
