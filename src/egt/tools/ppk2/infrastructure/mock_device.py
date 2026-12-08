"""Byte-level PPK2 mock device: the no-hardware backend (and the test double).

The real :class:`~egt.tools.ppk2.infrastructure.gateway.Ppk2Gateway` runs
unchanged on top of it, so the whole protocol stack is exercised offline and
on CI. Behaviour mirrors the verified ``ppk2_mcp`` mock and ``docs/NOTES.md``:

* ``0x19`` -> ASCII metadata ending with ``END`` (real-device sample style);
* ``0x06`` / ``0x07`` -> start/stop a synthetic sample stream of 4-byte
  little-endian words (ADC14 / range / mod-64 counter / 8 logic inputs);
* injectable faults: counter gaps (lost samples), dirty leading bytes, a
  silent port (the second usbmodem port that never answers).

Unlike the MCP mock there is **no background thread**: ``read()`` lazily
generates the samples that are *due* at "elapsed time since ``0x06`` x
100 kSa/s". With an injected :class:`~egt.shared.clock.ManualClock` tests
advance time deterministically; with the system clock the stream flows in
real time. The receive buffer is bounded by ``max_pending_bytes`` (explicit,
documented cap) - when full, generation pauses and catches up after reads,
no data is silently dropped.
"""

from __future__ import annotations

import errno
import threading
import time
from collections.abc import Callable, Mapping
from typing import Protocol

from egt.shared.clock import Clock, SystemClock
from egt.tools.ppk2.domain.converter import ADC_MULTIPLIER
from egt.tools.ppk2.domain.model import (
    SAMPLE_RATE_HZ,
    CalibrationTable,
    MeasurementMode,
)

#: Integral copy of the official 100 kSa/s sample rate for exact integer math.
RATE_HZ = int(SAMPLE_RATE_HZ)

#: One stream sample word occupies 4 bytes.
WORD_SIZE = 4

#: Default receive-buffer cap (bytes of unread stream data); keeps long
#: sessions without reads from growing without bound. ~4 s of stream.
MAX_PENDING_BYTES = 4 * 1024 * 1024

MOCK_PORT_A = "MOCK-PPK2-A"  # answers 0x19 (the command port)
MOCK_PORT_B = "MOCK-PPK2-B"  # silent: models the second usbmodem port

#: Real-device sample style metadata (``docs/NOTES.md`` §3), uncalibrated.
DEFAULT_METADATA = """Calibrated: 0
R0: 1031.64
R1: 101.65
R2: 10.15
R3: 0.94
R4: 0.043
GS0: 1
GS1: 1
GS2: 1
GS3: 1
GS4: 1
GI0: 1
GI1: 1
GI2: 1
GI3: 1
GI4: 1
O0: 0
O1: 0
O2: 0
O3: 0
O4: 0
VDD: 5000
HW: 45299
mode: 1
S0: 0
S1: 0
S2: 0
S3: 0
S4: 0
I0: 0
I1: 0
I2: 0
I3: 0
I4: 0
UG0: 1
UG1: 1
UG2: 1
UG3: 1
UG4: 1
IA: 60
END
"""


class MockDeviceState:
    """Command state of the simulated device (what the mock "remembers")."""

    def __init__(self) -> None:
        self.mode: MeasurementMode = MeasurementMode.AMPERE
        self.vdd_mv: int = 5000
        self.dut_power: bool = False
        self.resistor_range: int | None = None
        self.spike_filtering: bool = True
        self.streaming: bool = False


#: ``(adc_field, range, logic)`` for sample ``index``; ``adc_field`` is the raw
#: 14-bit value stored in the word (the application multiplies it by 4).
WaveformFn = Callable[[int, MockDeviceState], tuple[int, int, int]]

#: Default calibration R values, used to synthesise ADC fields for target currents.
_DEFAULT_R = CalibrationTable().r


def adc_field_for(current_a: float, rng: int) -> int:
    """Raw 14-bit ADC field that converts (default calibration) to ``current_a``.

    Inverse of the official unity-gain conversion
    ``current = field * 4 * ADC_MULTIPLIER / R[range]``, clamped to 14 bits.
    """
    field = int(round(current_a * _DEFAULT_R[rng] / (4.0 * ADC_MULTIPLIER)))
    return max(0, min(field, 0x3FFF))


def default_waveform(index: int, state: MockDeviceState) -> tuple[int, int, int]:
    """Synthetic load: 9 uA baseline with a 500 uA pulse burst every 1000 samples.

    Indices ``250..349`` of every 1000-sample period carry a 500 uA x 100
    sample pulse (baseline starts the stream); logic input 0 toggles with a
    32-sample period; the range follows the current (pulse -> 1, baseline ->
    0) unless a user range is locked.
    """
    in_pulse = 250 <= index % 1000 < 350
    current_a = 500e-6 if in_pulse else 9e-6
    rng = state.resistor_range if state.resistor_range is not None else (1 if in_pulse else 0)
    adc = adc_field_for(current_a, rng) + (index % 7)  # slight deterministic jitter
    logic = (index // 16) & 1  # logic input 0: square wave, 32-sample period
    return adc, rng, logic


class _HasTimeout(Protocol):
    """The slice of the byte-port contract the factory touches per call."""

    timeout: float


class MockSerialPort:
    """In-memory :class:`SerialBytePort` implementing one simulated PPK2 port."""

    def __init__(
        self,
        name: str,
        *,
        silent: bool = False,
        waveform: WaveformFn | None = None,
        gap_every: int = 0,
        dirty_prefix: bytes = b"",
        metadata: str | None = None,
        clock: Clock | None = None,
        timeout: float = 0.2,
        max_pending_bytes: int = MAX_PENDING_BYTES,
    ) -> None:
        self.name = name
        self.timeout = timeout
        self._metadata = DEFAULT_METADATA if metadata is None else metadata
        self._waveform: WaveformFn = waveform or default_waveform
        self._gap_every = max(0, int(gap_every))
        self._silent = silent  # models the second usbmodem port: nothing ever answers
        self._clock: Clock = clock if clock is not None else SystemClock()
        self._max_pending_bytes = max(WORD_SIZE, int(max_pending_bytes))
        self.state = MockDeviceState()
        self._rx = bytearray(dirty_prefix)
        #: Every ``write()`` is recorded here verbatim (tests assert e.g. that
        #: the 0x20 RESET frame is never sent by the tool).
        self.written: list[bytes] = []
        self._lock = threading.Lock()
        self._start_mono_ns = 0  # monotonic stamp of the last 0x06
        self._generated = 0  # samples already pushed into the rx buffer
        self._counter = 0  # mod-64 sample counter as the device would run it
        self.closed = False

    # ------------------------------------------------------- port protocol

    def write(self, data: bytes) -> int:
        """Accept one command frame; non-silent ports react immediately."""
        if self.closed:
            raise OSError(f"串口 {self.name} 已关闭")
        self.written.append(bytes(data))
        if self._silent or not data:
            return len(data)
        cmd = data[0]
        with self._lock:
            if cmd == 0x19:  # GET_METADATA -> ASCII reply ending with END
                self._rx += self._metadata.encode("ascii")
            elif cmd == 0x06:  # AVERAGE_START
                self._start_stream_locked()
            elif cmd == 0x07:  # AVERAGE_STOP
                self.state.streaming = False
            elif cmd == 0x11 and len(data) > 1:  # SET_POWER_MODE
                try:
                    self.state.mode = MeasurementMode(data[1])
                except ValueError:
                    pass  # unknown mode byte: ignore like the real firmware
            elif cmd == 0x0D and len(data) >= 3:  # REGULATOR_SET
                diff = (data[1] - 3) * 256 + data[2]
                self.state.vdd_mv = max(800, min(5000, diff + 800 - 32))
            elif cmd == 0x0C and len(data) > 1:  # DEVICE_RUNNING_SET
                self.state.dut_power = bool(data[1])
            elif cmd == 0x12 and len(data) > 1:  # RES_USER_SET
                self.state.resistor_range = int(data[1])
            elif cmd == 0x15:  # SPIKE_FILTERING_ON
                self.state.spike_filtering = True
            elif cmd == 0x16:  # SPIKE_FILTERING_OFF
                self.state.spike_filtering = False
            # 0x20 RESET and unknown opcodes are deliberately ignored: the
            # tool's normal flow never sends them (USB re-enumeration risk).
        return len(data)

    def read(self, size: int = 1) -> bytes:
        """Bounded read: return up to ``size`` bytes, waiting at most ``timeout``.

        While streaming, the samples that are due at the current clock reading
        are generated first (lazy, on the caller's thread - no background
        thread). With a real clock this makes the stream flow at 100 kSa/s;
        with an injected manual clock the caller advances time, then reads.
        """
        size = max(1, int(size))
        deadline = time.monotonic() + self.timeout
        while True:
            with self._lock:
                if len(self._rx) >= size:
                    out = bytes(self._rx[:size])
                    del self._rx[:size]
                    return out
                if self.state.streaming:
                    self._generate_due_locked()
                    if len(self._rx) >= size:
                        out = bytes(self._rx[:size])
                        del self._rx[:size]
                        return out
                if self.closed:
                    out = bytes(self._rx[:size])
                    del self._rx[:size]
                    return out
            if time.monotonic() >= deadline:
                with self._lock:
                    out = bytes(self._rx[:size])
                    del self._rx[:size]
                    return out
            time.sleep(0.001)  # bounded poll: never spin, never block forever

    @property
    def in_waiting(self) -> int:
        with self._lock:
            if self.state.streaming:
                self._generate_due_locked()
            return len(self._rx)

    def reset_input_buffer(self) -> None:
        with self._lock:
            self._rx.clear()
            if self.state.streaming:
                # The device kept sampling while the buffer was discarded:
                # fast-forward so old samples are never "re-sent".
                self._generated = self._due_locked()

    def close(self) -> None:
        with self._lock:
            self.state.streaming = False
            self.closed = True

    def reopen(self) -> None:
        """Make the port usable again after ``close`` (the factory calls this
        on every open, mirroring pyserial where constructing = opening)."""
        with self._lock:
            self.state.streaming = False
            self.closed = False
            self._rx.clear()

    # ------------------------------------------------------------ internals

    def _due_locked(self) -> int:
        """Samples that should exist by now: elapsed time x rate, integer math."""
        elapsed_ns = self._clock.monotonic_ns() - self._start_mono_ns
        if elapsed_ns <= 0:
            return 0
        return elapsed_ns * RATE_HZ // 1_000_000_000

    def _start_stream_locked(self) -> None:
        self.state.streaming = True
        self._start_mono_ns = self._clock.monotonic_ns()
        self._generated = 0
        self._counter = 0

    def _generate_due_locked(self) -> None:
        """Push every sample that is due and fits in the bounded rx buffer."""
        due = self._due_locked()
        budget = self._max_pending_bytes - len(self._rx)
        target = min(due, self._generated + budget // WORD_SIZE)
        while self._generated < target:
            adc, rng, logic = self._waveform(self._generated, self.state)
            if self._gap_every and (self._generated + 1) % self._gap_every == 0:
                # Lost-sample injection: the counter skips one extra step, so
                # consumers see a mod-64 jump (the official missing-sample mark).
                self._counter = (self._counter + 1) & 0x3F
            word = (
                (adc & 0x3FFF)
                | ((rng & 0x7) << 14)
                | (self._counter & 0x3F) << 18
                | (logic & 0xFF) << 24
            )
            self._rx += int(word).to_bytes(WORD_SIZE, "little")
            self._counter = (self._counter + 1) & 0x3F
            self._generated += 1


class MockPortFactory:
    """``SerialPortFactory`` over a fixed name -> mock-port mapping.

    Calling it with ``(port, timeout)`` returns that port's mock and applies
    the timeout (pyserial applies the per-call timeout the same way). An
    unknown port raises ``FileNotFoundError`` (errno ENOENT) so the gateway
    classifies it as ``OPEN_FAILED`` exactly like a missing real port.
    """

    def __init__(self, ports: Mapping[str, MockSerialPort] | None = None) -> None:
        self._ports: dict[str, MockSerialPort] = dict(ports) if ports else {}

    def __call__(self, port: str, timeout: float) -> MockSerialPort:
        mock = self._ports.get(port)
        if mock is None:
            raise FileNotFoundError(errno.ENOENT, "no such serial port", port)
        mock.reopen()  # constructing a pyserial port = opening it
        mock.timeout = timeout
        return mock

    @property
    def ports(self) -> Mapping[str, MockSerialPort]:
        """Read-only view for tests and the probe script (device state access)."""
        return dict(self._ports)

    @classmethod
    def default_pair(cls) -> MockPortFactory:
        """The standard mock setup: port A answers, port B is silent."""
        return cls(
            {
                MOCK_PORT_A: MockSerialPort(MOCK_PORT_A),
                MOCK_PORT_B: MockSerialPort(MOCK_PORT_B, silent=True),
            }
        )


def mock_candidate_ports() -> list[str]:
    """Candidate list matching :meth:`MockPortFactory.default_pair`."""
    return [MOCK_PORT_A, MOCK_PORT_B]
