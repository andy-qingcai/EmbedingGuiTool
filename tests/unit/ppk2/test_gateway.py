"""Unit tests of ``Ppk2Gateway`` over a scripted fake byte port.

The gateway must behave identically no matter what sits behind the
``SerialBytePort``: these tests script answers and failures directly, so
every error classification and every command frame is covered without any
serial hardware (and without the mock device).
"""

from __future__ import annotations

import errno
import time

import pytest

from egt.tools.ppk2.application.ports import GatewayError, GatewayErrorKind
from egt.tools.ppk2.domain.model import (
    InvalidSessionState,
    MeasurementMode,
    SourceVoltage,
)
from egt.tools.ppk2.infrastructure.gateway import Ppk2Gateway

_TEST_METADATA = (
    "Calibrated: 1\n"
    "VDD: 3300\n"
    "HW: 4242\n"
    "mode: 1\n"
    "IA: 60\n"
    "END\n"
)


class FakeBytePort:
    """Minimal scripted ``SerialBytePort``.

    ``replies`` maps a written command frame to the bytes appended to the
    receive buffer (like a device answering); ``rx`` preloads static bytes;
    the error fields make the next read/write fail with that exception.
    """

    def __init__(
        self,
        rx: bytes = b"",
        *,
        replies: dict[bytes, bytes] | None = None,
        read_error: OSError | None = None,
        write_error: OSError | None = None,
        poll_s: float = 0.005,
    ) -> None:
        self._rx = bytearray(rx)
        self.replies = dict(replies) if replies else {}
        self.written = bytearray()
        self.read_error = read_error
        self.write_error = write_error
        self.poll_s = poll_s
        self.timeout = 0.2  # the factory sets this per call, like pyserial
        self.reset_calls = 0
        self.closed = False

    def write(self, data: bytes) -> int:
        if self.write_error is not None:
            raise self.write_error
        data = bytes(data)
        self.written += data
        reply = self.replies.get(data)
        if reply is not None:
            self._rx += reply
        return len(data)

    def read(self, size: int = 1) -> bytes:
        if self.read_error is not None:
            raise self.read_error
        if not self._rx:
            time.sleep(self.poll_s)  # bounded poll, never a busy spin
            return b""
        out = bytes(self._rx[:size])
        del self._rx[:size]
        return out

    @property
    def in_waiting(self) -> int:
        return len(self._rx)

    def reset_input_buffer(self) -> None:
        self.reset_calls += 1
        self._rx.clear()

    def close(self) -> None:
        self.closed = True


def _make_gateway(
    ports: dict[str, FakeBytePort],
    missing: set[str] | None = None,
) -> tuple[Ppk2Gateway, dict[str, FakeBytePort]]:
    missing = missing or set()

    def factory(port: str, timeout: float) -> FakeBytePort:
        if port in missing:
            raise FileNotFoundError(errno.ENOENT, "no such port", port)
        fake = ports[port]
        fake.timeout = timeout
        return fake

    gateway = Ppk2Gateway(
        factory,
        port_timeout=0.05,
        metadata_timeout=0.2,
        probe_budget=0.15,
    )
    return gateway, ports


def _connected_gateway() -> tuple[Ppk2Gateway, FakeBytePort]:
    fake = FakeBytePort(replies={b"\x19": _TEST_METADATA.encode("ascii")})
    gateway, _ = _make_gateway({"P1": fake})
    gateway.open("P1")
    return gateway, fake


# ------------------------------------------------------------ open / metadata


def test_open_reads_metadata_and_exposes_identity_calibration():
    gateway, fake = _connected_gateway()
    assert gateway.is_connected
    assert fake.written == bytearray(b"\x19")
    identity = gateway.identity
    assert identity is not None
    assert identity.calibrated is True
    assert identity.vdd_mv == 3300
    assert identity.hw_code == 4242
    assert identity.firmware_mode == 1
    assert gateway.calibration.r[0] == pytest.approx(1031.64)  # official default
    gateway.close()


def test_open_missing_port_is_open_failed():
    gateway, _ = _make_gateway({}, missing={"P1"})
    with pytest.raises(GatewayError) as info:
        gateway.open("P1")
    assert info.value.kind is GatewayErrorKind.OPEN_FAILED
    assert gateway.identity is None


def test_open_invalid_value_is_open_failed():
    def factory(port: str, timeout: float) -> FakeBytePort:
        raise ValueError("invalid port value")

    gateway = Ppk2Gateway(factory)
    with pytest.raises(GatewayError) as info:
        gateway.open("P1")
    assert info.value.kind is GatewayErrorKind.OPEN_FAILED


def test_open_factory_gateway_error_propagates_unchanged():
    expected = GatewayError(GatewayErrorKind.DEVICE_LOST, "设备已断开")

    def factory(port: str, timeout: float) -> FakeBytePort:
        raise expected

    gateway = Ppk2Gateway(factory)
    with pytest.raises(GatewayError) as info:
        gateway.open("P1")
    assert info.value is expected


def test_open_truncated_metadata_times_out_and_closes_port():
    fake = FakeBytePort(replies={b"\x19": b"Calibrated: 1\n"})  # END never comes
    gateway, _ = _make_gateway({"P1": fake})
    with pytest.raises(GatewayError) as info:
        gateway.open("P1")
    assert info.value.kind is GatewayErrorKind.TIMEOUT
    assert fake.closed  # the half-open port must not leak
    assert not gateway.is_connected


def test_open_twice_replaces_the_session():
    gateway, fake = _connected_gateway()
    gateway.open("P1")  # same fake: previous session is closed first
    assert gateway.is_connected
    assert b"\x19" in bytes(fake.written)
    gateway.close()


# ------------------------------------------------------------------ discover


def test_discover_finds_answering_and_skips_silent_and_unopenable():
    answering = FakeBytePort(replies={b"\x19": _TEST_METADATA.encode("ascii")})
    silent = FakeBytePort()
    gateway, _ = _make_gateway(
        {"ANSWER": answering, "SILENT": silent}, missing={"GONE"}
    )
    gateway._candidates = lambda: ["ANSWER", "SILENT", "GONE"]  # noqa: SLF001 - test seam
    assert gateway.discover() == ["ANSWER"]
    assert b"\x19" in bytes(answering.written)
    assert answering.closed and silent.closed  # probe ports never leak


def test_discover_all_silent_returns_empty():
    gateway, _ = _make_gateway(
        {"S1": FakeBytePort(), "S2": FakeBytePort()}
    )
    gateway._candidates = lambda: ["S1", "S2"]  # noqa: SLF001 - test seam
    assert gateway.discover() == []


def test_discover_candidates_failure_is_io():
    gateway, _ = _make_gateway({})

    def broken() -> list[str]:
        raise RuntimeError("enumeration exploded")

    gateway._candidates = broken  # noqa: SLF001 - test seam
    with pytest.raises(GatewayError) as info:
        gateway.discover()
    assert info.value.kind is GatewayErrorKind.IO


# ------------------------------------------------------------------ commands


def test_commands_write_expected_frames():
    gateway, fake = _connected_gateway()
    gateway.set_mode(MeasurementMode.AMPERE)
    gateway.set_mode(MeasurementMode.SOURCE)
    gateway.set_source_voltage(SourceVoltage(3000))
    gateway.set_dut_power(True)
    gateway.set_dut_power(False)
    gateway.set_resistor_range(2)
    gateway.set_spike_filtering(True)
    gateway.set_spike_filtering(False)
    assert bytes(fake.written) == (
        b"\x19"  # metadata request of open()
        + b"\x11\x01"
        + b"\x11\x02"
        + b"\x0d\x0b\xb8"  # 3000 mV official encoding
        + b"\x0c\x01"
        + b"\x0c\x00"
        + b"\x12\x02"
        + b"\x15"
        + b"\x16"
    )
    gateway.close()


def test_commands_require_connection():
    gateway, _ = _make_gateway({})
    with pytest.raises(InvalidSessionState):
        gateway.set_mode(MeasurementMode.AMPERE)
    with pytest.raises(InvalidSessionState):
        gateway.set_source_voltage(SourceVoltage(3000))
    with pytest.raises(InvalidSessionState):
        gateway.set_dut_power(True)
    with pytest.raises(InvalidSessionState):
        gateway.set_resistor_range(1)
    with pytest.raises(InvalidSessionState):
        gateway.set_spike_filtering(True)
    with pytest.raises(InvalidSessionState):
        gateway.start_stream()
    with pytest.raises(InvalidSessionState):
        gateway.stop_stream()
    with pytest.raises(InvalidSessionState):
        gateway.read_stream(16, 0.1)


def test_set_mode_during_streaming_rejected():
    gateway, fake = _connected_gateway()
    gateway.start_stream()
    with pytest.raises(InvalidSessionState):
        gateway.set_mode(MeasurementMode.SOURCE)
    gateway.stop_stream()
    gateway.set_mode(MeasurementMode.SOURCE)  # allowed again after stop
    gateway.close()


def test_resistor_auto_range_reissues_current_mode():
    gateway, fake = _connected_gateway()
    with pytest.raises(InvalidSessionState):
        gateway.set_resistor_range(None)  # mode still unknown
    gateway.set_mode(MeasurementMode.SOURCE)
    del fake.written[:]
    gateway.set_resistor_range(None)
    assert bytes(fake.written) == b"\x11\x02"
    gateway.close()


def test_write_failure_is_io():
    gateway, fake = _connected_gateway()
    fake.write_error = OSError("boom")
    with pytest.raises(GatewayError) as info:
        gateway.set_dut_power(True)
    assert info.value.kind is GatewayErrorKind.IO
    assert isinstance(info.value.cause, OSError)
    gateway.close()


# -------------------------------------------------------------------- stream


def test_start_stop_stream_frames_and_input_reset():
    gateway, fake = _connected_gateway()
    gateway.start_stream()
    assert bytes(fake.written[-1:]) == b"\x06"
    assert fake.reset_calls >= 1  # the input buffer was cleared before 0x06
    gateway.stop_stream()
    assert bytes(fake.written[-1:]) == b"\x07"
    gateway.close()


def test_read_stream_accumulates_and_stops_at_max():
    gateway, fake = _connected_gateway()
    fake._rx = bytearray(bytes(range(256)))  # noqa: SLF001 - test seam
    assert len(gateway.read_stream(64, 1.0)) == 64
    assert len(gateway.read_stream(1000, 0.05)) == 192  # only what is buffered


def test_read_stream_timeout_returns_empty():
    gateway, _ = _connected_gateway()
    started = time.monotonic()
    assert gateway.read_stream(100, 0.1) == b""
    assert time.monotonic() - started >= 0.09  # waited, did not invent data
    gateway.close()


def test_read_stream_device_lost_is_classified():
    gateway, fake = _connected_gateway()
    fake.read_error = OSError(errno.ENODEV, "no such device")
    fake._rx = bytearray(b"\x01\x02\x03\x04")  # noqa: SLF001 - in_waiting > 0
    with pytest.raises(GatewayError) as info:
        gateway.read_stream(16, 0.5)
    assert info.value.kind is GatewayErrorKind.DEVICE_LOST
    gateway.close()


# --------------------------------------------------------------------- close


def test_close_is_idempotent_and_never_sends_reset():
    gateway, fake = _connected_gateway()
    gateway.set_mode(MeasurementMode.AMPERE)
    gateway.start_stream()
    gateway.close()
    gateway.close()  # idempotent
    assert not gateway.is_connected
    assert gateway.identity is None
    assert b"\x20" not in bytes(fake.written)  # RESET is never sent
    with pytest.raises(InvalidSessionState):
        gateway.set_dut_power(True)
