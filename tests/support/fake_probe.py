"""Offline test doubles for the PPK2 tool: gateway, capture, listeners.

``FakeProbeGateway`` is a fake PPK2 peer, not a function stub: it records every
command, scripts its read stream with real sample words (built with the
domain's word format), and can be programmed to fail discovery / open /
commands / reads. When a ``Clock`` is injected, each ``read_stream`` also
advances that clock - by the stream time of delivered bytes, or by the wait
timeout when idle - so the threaded runner can be driven deterministically
without sleeps. A tiny real breather keeps an idle runner from hot-spinning
the GIL while other tests run.

``FakeCaptureRepository`` / ``FakeCaptureWriter`` record appends, adopt
``update_meta`` payloads and can be programmed to fail at create / append /
finalize. ``RecordingProbeListener`` records every callback in arrival order,
tagged with the delivering thread.
"""

from __future__ import annotations

import threading
import time
from array import array
from collections import deque
from pathlib import Path

from egt.shared.clock import Clock
from egt.tools.ppk2.application.dtos import ProbeSnapshot, ProbeState, SampleBatch
from egt.tools.ppk2.application.ports import CaptureError, GatewayError, GatewayErrorKind
from egt.tools.ppk2.domain.model import (
    SAMPLE_PERIOD_S,
    CalibrationTable,
    CaptureMeta,
    DeviceIdentity,
    MeasurementMode,
    SourceVoltage,
)

#: Idle reads sleep this long in real time when no clock is injected.
_REAL_IDLE_SLEEP_CAP_S = 0.01
#: Tiny real breather on injected-clock reads (fake time does the real work).
_CLOCKED_BREATHER_S = 0.001

DEFAULT_IDENTITY = DeviceIdentity(
    hw_code=45299,
    ia=60.0,
    calibrated=False,
    vdd_mv=5000,
    firmware_mode=2,
    raw="Calibrated: 0\nVDD: 5000\nHW: 45299\nmode: 2\nIA: 60\nEND\n",
)


# -- sample-word helpers (shared with the tests) ---------------------------------


def sample_word_bytes(adc14: int, rng: int, counter: int, logic: int = 0) -> bytes:
    """One 4-byte little-endian sample word in the device's wire format."""
    word = (
        (adc14 & 0x3FFF) | ((rng & 0x7) << 14) | ((counter & 0x3F) << 18) | ((logic & 0xFF) << 24)
    )
    return word.to_bytes(4, "little")


def encode_stream(
    adc14_values,
    *,
    start_counter: int = 0,
    ranges=None,
    logic_values=None,
    counters=None,
) -> bytes:
    """Encode consecutive sample words; ``counters`` overrides auto-increment."""
    parts: list[bytes] = []
    for index, adc in enumerate(adc14_values):
        counter = counters[index] if counters is not None else (start_counter + index) % 64
        rng = ranges[index] if ranges is not None else 0
        logic = logic_values[index] if logic_values is not None else 0
        parts.append(sample_word_bytes(adc, rng, counter, logic))
    return b"".join(parts)


# -- gateway double ---------------------------------------------------------------


class FakeProbeGateway:
    """A scripted PPK2 peer. All mutating calls are thread-safe."""

    def __init__(
        self,
        *,
        clock: Clock | None = None,
        identity: DeviceIdentity | None = None,
        calibration: CalibrationTable | None = None,
    ) -> None:
        self._clock = clock
        self._identity = identity if identity is not None else DEFAULT_IDENTITY
        self._calibration = calibration if calibration is not None else CalibrationTable()
        self._lock = threading.Lock()
        self._rx: deque[bytes] = deque()
        self._is_connected = False
        self._streaming = False
        # Programmable behaviour (set any time before the call happens):
        self.discover_ports: list[str] = ["/dev/cu.fakeA", "/dev/cu.fakeB"]
        self.discover_error: GatewayError | None = None
        self.open_error: GatewayError | None = None
        self.open_gate: threading.Event | None = None
        self.read_error: GatewayError | None = None
        self.read_error_after: int = 0
        self.command_errors: dict[str, GatewayError] = {}  # method name -> raise once
        # Observability for tests:
        self.commands: list[tuple[str, object]] = []
        self.command_threads: list[int] = []
        self.open_calls = 0
        self.close_calls = 0
        self.read_calls = 0
        self.read_timeouts = 0
        self.start_stream_calls = 0
        self.stop_stream_calls = 0

    # -- ProbeGateway port -----------------------------------------------------

    @property
    def is_connected(self) -> bool:
        with self._lock:
            return self._is_connected

    @property
    def identity(self) -> DeviceIdentity | None:
        return self._identity

    @property
    def calibration(self) -> CalibrationTable:
        return self._calibration

    def discover(self) -> list[str]:
        self._record("discover", None)
        with self._lock:
            if self.discover_error is not None:
                raise self.discover_error
            return list(self.discover_ports)

    def open(self, port: str) -> None:
        self._record("open", port)
        if self.open_gate is not None:
            self.open_gate.wait()  # parked "device": the test decides when to open
        with self._lock:
            if self.open_error is not None:
                raise self.open_error
            self._is_connected = True

    def close(self) -> None:
        self._record("close", None)
        with self._lock:
            self.close_calls += 1
            self._is_connected = False
            self._streaming = False

    def set_mode(self, mode: MeasurementMode) -> None:
        self._guarded("set_mode", mode)

    def set_source_voltage(self, voltage: SourceVoltage) -> None:
        self._guarded("set_source_voltage", voltage.millivolts)

    def set_dut_power(self, on: bool) -> None:
        self._guarded("set_dut_power", bool(on))

    def set_resistor_range(self, rng: int | None) -> None:
        self._guarded("set_resistor_range", rng)

    def set_spike_filtering(self, on: bool) -> None:
        self._guarded("set_spike_filtering", bool(on))

    def start_stream(self) -> None:
        self._record("start_stream", None)
        with self._lock:
            if "start_stream" in self.command_errors:
                raise self.command_errors.pop("start_stream")
            self._streaming = True
            self.start_stream_calls += 1

    def stop_stream(self) -> None:
        self._record("stop_stream", None)
        with self._lock:
            if "stop_stream" in self.command_errors:
                raise self.command_errors.pop("stop_stream")
            self._streaming = False
            self.stop_stream_calls += 1

    def read_stream(self, max_bytes: int, timeout: float) -> bytes:
        chunk: bytes | None = None
        breather = 0.0
        with self._lock:
            self.read_calls += 1
            if not self._is_connected:
                raise GatewayError(GatewayErrorKind.DEVICE_LOST, "fake gateway is closed")
            if self.read_error is not None and self.read_error_after <= 0:
                error = self.read_error
                self.read_error = None
                raise error
            if self.read_error is not None:
                self.read_error_after -= 1
            if self._rx:
                head = self._rx[0]
                if len(head) <= max_bytes:
                    self._rx.popleft()
                else:
                    self._rx[0] = head[max_bytes:]
                    head = head[:max_bytes]
                chunk = bytes(head)
                if self._clock is not None:
                    # Delivering N samples takes N sample periods of device time.
                    self._clock.advance((len(chunk) // 4) * int(SAMPLE_PERIOD_S * 1e9))
                    breather = _CLOCKED_BREATHER_S
            else:
                self.read_timeouts += 1
                if self._clock is not None:
                    self._clock.advance(int(timeout * 1e9))
                    breather = _CLOCKED_BREATHER_S
                else:
                    breather = min(timeout, _REAL_IDLE_SLEEP_CAP_S)
        if breather > 0.0:
            time.sleep(breather)
        return chunk if chunk is not None else b""

    # -- scripting (test thread) -------------------------------------------------

    def script_stream(self, data: bytes) -> None:
        """Queue stream bytes (split further only by ``max_bytes``)."""
        with self._lock:
            self._rx.append(bytes(data))

    def fail_reads_after(self, successful_reads: int, error: GatewayError) -> None:
        """Raise ``error`` on the read after ``successful_reads`` more successes."""
        with self._lock:
            self.read_error = error
            self.read_error_after = max(successful_reads, 0)

    def fail_command(self, name: str, error: GatewayError) -> None:
        """Raise ``error`` once on the next call of method ``name``."""
        with self._lock:
            self.command_errors[name] = error

    # -- internals -----------------------------------------------------------------

    def _guarded(self, name: str, value: object) -> None:
        self._record(name, value)
        with self._lock:
            if name in self.command_errors:
                raise self.command_errors.pop(name)

    def _record(self, name: str, value: object) -> None:
        with self._lock:
            self.commands.append((name, value))
            self.command_threads.append(threading.get_ident())

    def command_names(self) -> list[str]:
        with self._lock:
            return [name for name, _ in self.commands]

    def commands_of(self, name: str) -> list[object]:
        with self._lock:
            return [value for cmd, value in self.commands if cmd == name]


# -- capture doubles ---------------------------------------------------------------


class FakeCaptureWriter:
    """CaptureWriter double: records appends, can fail per operation.

    Mirrors the real ``NpzCaptureWriter`` split of ownership: the application
    delivers metadata fields via ``update_meta`` (validated against the
    ``CaptureMeta`` field names); ``n_samples`` / ``duration_s`` are always
    recomputed from the appended batches (the fake's "disk").
    """

    def __init__(self, meta: CaptureMeta, *, fail_on: str | None = None) -> None:
        self._lock = threading.RLock()  # reentrant: finalize() reads self.meta
        self._meta_dict = dict(meta.to_dict())
        self._n_samples = 0
        self.fail_on = fail_on  # None | "append" | "finalize" | "update_meta"
        self.appended: list[SampleBatch] = []
        self.aborted = False
        self.abort_calls = 0
        self.finalize_calls = 0
        self.finalized_meta: CaptureMeta | None = None
        self.finalized_path: Path | None = None
        #: Public: when set, ``finalize`` blocks here (a long npz being written).
        self.finalize_gate: threading.Event | None = None

    @property
    def capture_id(self) -> str:
        with self._lock:
            return str(self._meta_dict["capture_id"])

    @property
    def meta(self) -> CaptureMeta:
        """Metadata known so far: counts derived from the appended batches."""
        with self._lock:
            merged = dict(self._meta_dict)
            merged["n_samples"] = self._n_samples
            merged["duration_s"] = self._n_samples / 100000.0
            return CaptureMeta(**merged)

    def append(self, batch: SampleBatch) -> None:
        with self._lock:
            if self.fail_on == "append":
                raise CaptureError("注入的落盘追加失败")
            self.appended.append(batch)
            self._n_samples += len(batch)

    def update_meta(self, **fields: object) -> None:
        known = frozenset(CaptureMeta.__dataclass_fields__)
        unknown = set(fields) - known
        if unknown:
            raise ValueError(f"update_meta 收到未知字段：{sorted(unknown)}")
        with self._lock:
            if self.fail_on == "update_meta":
                raise CaptureError("注入的落盘元数据更新失败")
            self._meta_dict.update(fields)

    def finalize(self) -> Path:
        with self._lock:
            self.finalize_calls += 1
            gate = self.finalize_gate
        if gate is not None:
            gate.wait()
        with self._lock:
            if self.fail_on == "finalize":
                raise CaptureError("注入的落盘收尾失败")
            self.finalized_meta = self.meta
            self.finalized_path = Path("fake-captures") / f"{self._meta_dict['capture_id']}.npz"
            return self.finalized_path

    def abort(self) -> None:
        with self._lock:
            self.aborted = True
            self.abort_calls += 1


class FakeCaptureRepository:
    """CaptureRepository double: hands out FakeCaptureWriters, keeps them."""

    def __init__(self, *, fail_on_create: bool = False, fail_on: str | None = None) -> None:
        self.fail_on_create = fail_on_create  # public: tests flip it mid-run
        self.fail_on = fail_on
        self.writers: list[FakeCaptureWriter] = []
        self.started_metas: list[CaptureMeta] = []
        self.create_calls = 0

    def start(self, meta: CaptureMeta) -> FakeCaptureWriter:
        self.create_calls += 1
        if self.fail_on_create:
            raise CaptureError("注入的落盘创建失败")
        writer = FakeCaptureWriter(meta, fail_on=self.fail_on)
        self.started_metas.append(meta)
        self.writers.append(writer)
        return writer

    @property
    def last_writer(self) -> FakeCaptureWriter | None:
        return self.writers[-1] if self.writers else None


# -- listener doubles -----------------------------------------------------------------


class RecordedEvent:
    """One callback arrival, tagged with the thread that delivered it."""

    __slots__ = ("kind", "payload", "thread_ident")

    def __init__(self, kind: str, payload: object, thread_ident: int) -> None:
        self.kind = kind  # "samples" | "snapshot" | "stats"
        self.payload = payload
        self.thread_ident = thread_ident

    def __repr__(self) -> str:  # pragma: no cover - test aid
        return f"RecordedEvent({self.kind!r}, {self.payload!r})"


class RecordingProbeListener:
    """ProbeListener double: thread-safely records every callback in order."""

    def __init__(self) -> None:
        self._lock = threading.Lock()
        self.events: list[RecordedEvent] = []

    def on_samples(self, batch: SampleBatch) -> None:
        with self._lock:
            self.events.append(RecordedEvent("samples", batch, threading.get_ident()))

    def on_snapshot(self, snapshot: ProbeSnapshot) -> None:
        with self._lock:
            self.events.append(RecordedEvent("snapshot", snapshot, threading.get_ident()))

    def on_stats(self, snapshot: ProbeSnapshot) -> None:
        with self._lock:
            self.events.append(RecordedEvent("stats", snapshot, threading.get_ident()))

    # -- convenient views (thread-safe snapshots of the recorded history) ------

    def batches(self) -> list[SampleBatch]:
        with self._lock:
            return [e.payload for e in self.events if e.kind == "samples"]

    def all_currents(self) -> array:
        merged = array("f")
        for batch in self.batches():
            merged.extend(batch.current_ua)
        return merged

    def snapshots(self) -> list[ProbeSnapshot]:
        with self._lock:
            return [e.payload for e in self.events if e.kind == "snapshot"]

    def states(self) -> list[str]:
        return [s.state.value for s in self.snapshots()]

    def stats_snapshots(self) -> list[ProbeSnapshot]:
        with self._lock:
            return [e.payload for e in self.events if e.kind == "stats"]

    def latest_snapshot(self) -> ProbeSnapshot | None:
        with self._lock:
            for event in reversed(self.events):
                if event.kind == "snapshot":
                    return event.payload
        return None

    def latest_state(self) -> ProbeState | None:
        snapshot = self.latest_snapshot()
        return snapshot.state if snapshot else None

    def wait_for_state(self, state: ProbeState, timeout_s: float) -> None:
        """Poll until a snapshot with ``state`` arrived (raises otherwise)."""
        wait_until(lambda: self.latest_state() is state, timeout_s)


class FailingProbeListener:
    """A listener whose every callback raises (isolation test fodder)."""

    def __init__(self, message: str = "注入的监听器异常") -> None:
        self._message = message
        self.calls = 0

    def on_samples(self, batch: SampleBatch) -> None:
        self.calls += 1
        raise RuntimeError(self._message)

    def on_snapshot(self, snapshot: ProbeSnapshot) -> None:
        self.calls += 1
        raise RuntimeError(self._message)

    def on_stats(self, snapshot: ProbeSnapshot) -> None:
        self.calls += 1
        raise RuntimeError(self._message)


def wait_until(predicate, timeout_s: float = 3.0, interval_s: float = 0.005) -> None:
    """Poll ``predicate`` on real time until it holds (bounded; no fixed sleeps)."""
    deadline = time.monotonic() + timeout_s
    while time.monotonic() < deadline:
        if predicate():
            return
        time.sleep(interval_s)
    raise AssertionError(f"condition not met within {timeout_s}s")


__all__ = [
    "DEFAULT_IDENTITY",
    "FakeCaptureRepository",
    "FakeCaptureWriter",
    "FakeProbeGateway",
    "FailingProbeListener",
    "RecordingProbeListener",
    "RecordedEvent",
    "encode_stream",
    "sample_word_bytes",
    "wait_until",
]
