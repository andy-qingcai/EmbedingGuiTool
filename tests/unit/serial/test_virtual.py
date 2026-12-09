"""Unit tests for the virtual backends: pair://, sim:// and the composite factory.

Timing is driven by an injected ``ManualClock``; the only real waits are the
bounded read timeouts themselves (tens of milliseconds), never sleeps.
"""

from __future__ import annotations

import logging

import pytest

from egt.shared.clock import ManualClock
from egt.tools.serial.application.ports import TransportError, TransportErrorKind
from egt.tools.serial.domain.config import SerialConfig
from egt.tools.serial.infrastructure.virtual import (
    BUFFER_LIMIT,
    SIM_PORTS,
    CompositeTransportFactory,
    PairRegistry,
    PairTransportFactory,
    SimPortScanner,
    SimTransportFactory,
    parse_pair_endpoint,
    parse_sim_endpoint,
)

VIRTUAL_LOGGER = "egt.tools.serial.infrastructure.virtual"


def make_pair() -> tuple:
    factory = PairTransportFactory()
    ta = factory.create(SerialConfig("pair://t#a"))
    tb = factory.create(SerialConfig("pair://t#b"))
    ta.open()
    tb.open()
    return factory, ta, tb


# ---------------------------------------------------------------------------
# pair:// transports
# ---------------------------------------------------------------------------


def test_pair_transports_bidirectional_with_no_echo() -> None:
    _factory, ta, tb = make_pair()
    assert ta.write(b"a-to-b") == 6
    assert tb.read(0.5, 64) == b"a-to-b"
    assert tb.write(b"b-to-a") == 6
    assert ta.read(0.5, 64) == b"b-to-a"
    # no echo: A must NOT see its own bytes
    assert ta.read(0.05, 64) == b""
    assert tb.read(0.05, 64) == b""


def test_pair_read_timeout_returns_empty() -> None:
    _factory, ta, _tb = make_pair()
    assert ta.read(0.02, 64) == b""


def test_pair_read_max_bytes_keeps_remainder() -> None:
    _factory, ta, tb = make_pair()
    ta.write(b"0123456789")
    assert tb.read(0.5, 4) == b"0123"
    assert tb.read(0.5, 64) == b"456789"


def test_pair_reopen_same_side_is_open_failed() -> None:
    factory = PairTransportFactory()
    ta = factory.create(SerialConfig("pair://dup#a"))
    ta.open()
    second_a = factory.create(SerialConfig("pair://dup#a"))
    with pytest.raises(TransportError) as exc_info:
        second_a.open()
    assert exc_info.value.kind is TransportErrorKind.OPEN_FAILED
    # the OTHER side stays openable while A is open
    tb = factory.create(SerialConfig("pair://dup#b"))
    tb.open()
    assert tb.is_open is True


def test_pair_operations_before_open_fail_explicitly() -> None:
    factory = PairTransportFactory()
    ta = factory.create(SerialConfig("pair://fresh#a"))
    with pytest.raises(TransportError) as read_err:
        ta.read(0.01, 64)
    assert read_err.value.kind is TransportErrorKind.READ_FAILED
    with pytest.raises(TransportError) as write_err:
        ta.write(b"x")
    assert write_err.value.kind is TransportErrorKind.WRITE_FAILED


def test_pair_close_is_idempotent_and_read_after_close_fails() -> None:
    _factory, ta, tb = make_pair()
    ta.write(b"pending")  # data queued before the writer disappears
    ta.close()
    ta.close()  # idempotent
    assert tb.read(0.5, 64) == b"pending"  # pending bytes are drained first
    assert tb.read(0.05, 64) == b""  # peer gone is a timeout, not an error
    tb.close()
    with pytest.raises(TransportError) as exc_info:
        tb.read(0.01, 64)  # reading after closing ITSELF fails loudly
    assert exc_info.value.kind is TransportErrorKind.READ_FAILED


def test_pair_registry_cleans_up_when_both_sides_closed() -> None:
    factory, ta, tb = make_pair()
    assert factory.registry.link_count() == 1
    ta.close()
    assert factory.registry.link_count() == 1  # B still attached
    tb.close()
    assert factory.registry.link_count() == 0
    # a fresh link with the same name can be opened afterwards
    ta2 = factory.create(SerialConfig("pair://t#a"))
    tb2 = factory.create(SerialConfig("pair://t#b"))
    ta2.open()
    tb2.open()
    ta2.write(b"round2")
    assert tb2.read(0.5, 64) == b"round2"


def test_pair_overflow_drops_oldest_counts_and_warns_once(
    caplog: pytest.LogCaptureFixture,
) -> None:
    _factory, ta, tb = make_pair()
    payload = bytes(range(256)) * (BUFFER_LIMIT // 256)  # exactly BUFFER_LIMIT
    ta.write(payload)
    with caplog.at_level(logging.WARNING, logger=VIRTUAL_LOGGER):
        ta.write(b"XY")  # pushes 2 bytes over the cap
        ta.write(b"ZW")  # more overflow: the warning must NOT repeat
    assert tb.overflow_bytes == 4
    assert len(caplog.records) == 1
    assert "溢出" in caplog.records[0].message
    # each overflow dropped the 2 oldest bytes, so the surviving stream is
    # the payload shifted by 4 with the appended bytes at the end
    assert tb.read(0.5, BUFFER_LIMIT) == payload[4:] + b"XYZW"


def test_pair_single_write_larger_than_cap_keeps_newest_bytes() -> None:
    _factory, ta, tb = make_pair()
    payload = bytes(i & 0xFF for i in range(BUFFER_LIMIT + 5))
    ta.write(payload)
    assert tb.overflow_bytes == 5
    assert tb.read(0.5, BUFFER_LIMIT) == payload[5:]


# ---------------------------------------------------------------------------
# pair endpoint parsing
# ---------------------------------------------------------------------------


@pytest.mark.parametrize(
    ("endpoint", "expected"),
    [
        ("pair://lab#a", ("lab", "a")),
        ("pair://lab#b", ("lab", "b")),
        ("pair://Lab#A", ("lab", "a")),  # name and side matched case-insensitively
        ("pair://lab-a_1#b", ("lab-a_1", "b")),
    ],
)
def test_parse_pair_endpoint_valid(endpoint: str, expected: tuple) -> None:
    parsed = parse_pair_endpoint(endpoint)
    assert parsed is not None
    assert (parsed.name, parsed.side) == expected


@pytest.mark.parametrize(
    "endpoint",
    ["pair://lab", "pair://lab#", "pair://lab#c", "pair://#a", "loop://x#a", "lab", ""],
)
def test_parse_pair_endpoint_invalid(endpoint: str) -> None:
    assert parse_pair_endpoint(endpoint) is None


def test_pair_factory_create_malformed_is_unsupported() -> None:
    factory = PairTransportFactory()
    with pytest.raises(TransportError) as exc_info:
        factory.create(SerialConfig("pair://broken"))
    assert exc_info.value.kind is TransportErrorKind.UNSUPPORTED


def test_pair_registry_independent_across_factories() -> None:
    f1, f2 = PairTransportFactory(), PairTransportFactory(PairRegistry())
    a1 = f1.create(SerialConfig("pair://same#a"))
    b2 = f2.create(SerialConfig("pair://same#b"))
    a1.open()
    b2.open()  # different registries: no clash
    a1.write(b"lost")  # B is in another registry: nobody drains A1's peer buffer
    assert b2.read(0.05, 64) == b""


# ---------------------------------------------------------------------------
# sim:// devices (ManualClock: fully deterministic)
# ---------------------------------------------------------------------------


def make_sim(kind: str) -> tuple[ManualClock, object]:
    clock = ManualClock()
    factory = SimTransportFactory(clock)
    transport = factory.create(SerialConfig(f"sim://{kind}"))
    transport.open()
    return clock, transport


def test_sensor_first_line_after_200ms_and_batches_missed_ticks() -> None:
    clock, sensor = make_sim("sensor")
    assert sensor.read(0.01, 256) == b""  # nothing due at t0
    clock.advance(200_000_000)
    assert sensor.read(0.05, 256) == b"T=25.3,H=61.2,N=1\n"
    clock.advance(400_000_000)  # two ticks missed while nobody read
    assert sensor.read(0.05, 256) == b"T=25.3,H=61.2,N=2\nT=25.3,H=61.2,N=3\n"
    sensor.close()


def test_sensor_acknowledges_complete_lines_only() -> None:
    _clock, sensor = make_sim("sensor")
    sensor.write(b"PING\n")
    assert sensor.read(0.05, 256) == b"ACK PING\n"
    sensor.write(b"AB")  # incomplete line: buffered, no answer yet
    assert sensor.read(0.01, 256) == b""
    sensor.write(b"C\n")  # completes "ABC"
    assert sensor.read(0.05, 256) == b"ACK ABC\n"
    sensor.write(b"ONE\nTWO\n")  # several lines in one write
    assert sensor.read(0.05, 256) == b"ACK ONE\nACK TWO\n"
    sensor.close()


def test_echo_banner_then_exact_echo() -> None:
    _clock, echo = make_sim("echo")
    assert echo.read(0.05, 256) == b"EGT simulated echo device ready\r\n"
    echo.write(b"hello")
    assert echo.read(0.05, 256) == b"hello"
    echo.write(b"\x00\xff\x80")  # binary-safe echo
    assert echo.read(0.05, 256) == b"\x00\xff\x80"
    echo.close()


def test_echo_read_with_small_max_bytes_preserves_remainder() -> None:
    _clock, echo = make_sim("echo")
    assert echo.read(0.05, 5) == b"EGT s"
    rest = echo.read(0.05, 256)
    assert rest == b"imulated echo device ready\r\n"
    echo.close()


def test_binary_frames_structure_timing_and_xor() -> None:
    clock, binary = make_sim("binary")
    assert binary.read(0.01, 256) == b""  # first frame due 300 ms after open
    clock.advance(300_000_000)
    frame0 = binary.read(0.05, 256)
    assert len(frame0) == 13
    assert frame0[:2] == b"\xaa\x55"
    assert frame0[2] == 8  # payload length
    assert frame0[3] == 0  # seq starts at 0
    assert frame0[4:12] == bytes(range(8))  # payload: seq+i
    xor = 0
    for byte in frame0[2:-1]:
        xor ^= byte
    assert frame0[12] == xor
    clock.advance(600_000_000)  # two more frames due
    frames = binary.read(0.05, 256)
    assert len(frames) == 26
    assert frames[3] == 1 and frames[16] == 2
    assert frames[4:12] == bytes(range(1, 9))
    binary.write(b"ignored")  # binary device ignores input
    assert binary.read(0.01, 256) == b""
    binary.close()


#: ``sim://matrix``: AA 55 | seq | 24 x 32 cells | xor.
MATRIX_FRAME = 772


def test_matrix_frames_structure_timing_xor_and_picture() -> None:
    clock, matrix = make_sim("matrix")
    assert matrix.read(0.01, 1024) == b""  # first frame due 100 ms after open
    clock.advance(100_000_000)
    frame0 = matrix.read(0.05, 1024)
    assert len(frame0) == MATRIX_FRAME and frame0[:2] == b"\xaa\x55" and frame0[2] == 0
    xor = 0
    for byte in frame0[2:-1]:
        xor ^= byte
    assert frame0[-1] == xor
    cells0 = frame0[3:-1]
    assert len(cells0) == 24 * 32  # rows by columns, uint8 each
    assert all(18 <= value <= 255 for value in cells0)  # 18: the cold background
    clock.advance(2_100_000_000)  # 21 more frames due, drained in two pieces
    frames = matrix.read(0.05, 1024) + matrix.read(0.05, 65536)
    assert len(frames) == 21 * MATRIX_FRAME
    assert [frames[index * MATRIX_FRAME + 2] for index in range(21)] == list(range(1, 22))
    cells21 = frames[20 * MATRIX_FRAME + 3 : 21 * MATRIX_FRAME - 1]
    assert cells21 != cells0  # the picture moves on from frame to frame
    matrix.write(b"ignored")  # the matrix device ignores input
    assert matrix.read(0.01, 1024) == b""
    matrix.close()


def test_matrix_frames_are_the_same_on_every_run() -> None:
    def first_frame() -> bytes:
        clock, matrix = make_sim("matrix")
        clock.advance(100_000_000)
        frame = matrix.read(0.05, 1024)
        matrix.close()
        return frame

    assert first_frame() == first_frame()  # no randomness: a test may know its cells


def test_sim_overflow_caps_outbox_counts_and_warns_once(caplog: pytest.LogCaptureFixture) -> None:
    _clock, echo = make_sim("echo")
    banner_len = len(b"EGT simulated echo device ready\r\n")
    with caplog.at_level(logging.WARNING, logger=VIRTUAL_LOGGER):
        echo.write(bytes(BUFFER_LIMIT))  # banner + LIMIT = LIMIT + banner_len bytes
        echo.write(b"!")
    assert echo.overflow_bytes == banner_len + 1
    assert len(caplog.records) == 1
    data = echo.read(0.05, BUFFER_LIMIT)
    assert len(data) == BUFFER_LIMIT  # capped exactly
    echo.close()


def test_sim_lifecycle_errors() -> None:
    clock = ManualClock()
    factory = SimTransportFactory(clock)
    transport = factory.create(SerialConfig("sim://echo"))
    with pytest.raises(TransportError) as read_err:
        transport.read(0.01, 64)
    assert read_err.value.kind is TransportErrorKind.READ_FAILED
    with pytest.raises(TransportError) as write_err:
        transport.write(b"x")
    assert write_err.value.kind is TransportErrorKind.WRITE_FAILED
    transport.open()
    transport.close()
    transport.close()  # idempotent
    with pytest.raises(TransportError) as closed_err:
        transport.read(0.01, 64)
    assert closed_err.value.kind is TransportErrorKind.READ_FAILED


# ---------------------------------------------------------------------------
# sim endpoint parsing / scanner / factories
# ---------------------------------------------------------------------------


@pytest.mark.parametrize(
    "endpoint",
    ["sim://sensor", "sim://echo", "sim://binary", "sim://matrix", "SIM://ECHO"],
)
def test_parse_sim_endpoint_valid(endpoint: str) -> None:
    assert parse_sim_endpoint(endpoint) in {"sensor", "echo", "binary", "matrix"}


@pytest.mark.parametrize(
    "endpoint",
    ["sim://nope", "sim://", "sensor", "pair://echo#a", "sim:///sensor/extra"],
)
def test_parse_sim_endpoint_invalid(endpoint: str) -> None:
    assert parse_sim_endpoint(endpoint) is None


def test_sim_ports_constants() -> None:
    from egt.tools.serial.application.dtos import PortKind

    assert [port.device for port in SIM_PORTS] == [
        "sim://sensor",
        "sim://echo",
        "sim://binary",
        "sim://matrix",
    ]
    assert all(port.description.startswith("EGT 模拟设备") for port in SIM_PORTS)
    assert all(port.kind is PortKind.VIRTUAL for port in SIM_PORTS)
    scanner = SimPortScanner()
    assert scanner.list_ports() == list(SIM_PORTS)


def test_sim_factory_create_malformed_is_unsupported() -> None:
    factory = SimTransportFactory(ManualClock())
    with pytest.raises(TransportError) as exc_info:
        factory.create(SerialConfig("sim://teleporter"))
    assert exc_info.value.kind is TransportErrorKind.UNSUPPORTED
    assert "sim://matrix" in str(exc_info.value)  # the message names every device there is


# ---------------------------------------------------------------------------
# CompositeTransportFactory
# ---------------------------------------------------------------------------


def test_composite_routes_in_order() -> None:
    pair_factory = PairTransportFactory()
    sim_factory = SimTransportFactory(ManualClock())
    serial_factory = PySerialLikeFactoryStub()
    composite = CompositeTransportFactory([pair_factory, sim_factory, serial_factory])

    assert composite.supports("pair://x#a") is True
    assert composite.supports("sim://echo") is True
    assert composite.supports("COM3") is True
    assert composite.supports("bogus://x") is False

    pair_transport = composite.create(SerialConfig("pair://x#a"))
    assert type(pair_transport).__name__ == "PairTransport"
    sim_transport = composite.create(SerialConfig("sim://echo"))
    assert type(sim_transport).__name__ == "SimTransport"
    serial_transport = composite.create(SerialConfig("COM3"))
    assert serial_transport == "stub-transport"


def test_composite_unsupported_raises() -> None:
    composite = CompositeTransportFactory([PairTransportFactory()])
    assert composite.supports("sim://sensor") is False
    with pytest.raises(TransportError) as exc_info:
        composite.create(SerialConfig("sim://sensor"))
    assert exc_info.value.kind is TransportErrorKind.UNSUPPORTED


def test_composite_rejects_empty_factory_list() -> None:
    with pytest.raises(ValueError):
        CompositeTransportFactory([])


class PySerialLikeFactoryStub:
    """Stand-in for a third factory, to prove the composite picks the first match.

    Claims only scheme-less device names (like the real pyserial factory would)."""

    def supports(self, endpoint: str) -> bool:
        return "://" not in endpoint

    def create(self, config: SerialConfig) -> str:
        return "stub-transport"
