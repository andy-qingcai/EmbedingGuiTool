"""Integration: the real ``Ppk2Gateway`` running end-to-end on the mock device.

Same code path as real hardware (gateway over a ``SerialPortFactory``), only
the byte channel differs. Real-clock streaming, so the timings are honest:
the mock produces 100 kSa/s = 400 kB/s like the real PPK2.
"""

from __future__ import annotations

import time
from pathlib import Path

import pytest

from egt.tools.ppk2.application.dtos import ProbeState
from egt.tools.ppk2.application.ports import GatewayError, GatewayErrorKind
from egt.tools.ppk2.application.service import Ppk2Service
from egt.tools.ppk2.domain.model import (
    MeasurementMode,
    SourceVoltage,
    counter_gap,
)
from egt.tools.ppk2.domain.protocol import SampleStreamParser
from egt.tools.ppk2.infrastructure.gateway import Ppk2Gateway
from egt.tools.ppk2.infrastructure.mock_device import (
    MOCK_PORT_A,
    MOCK_PORT_B,
    MockPortFactory,
    mock_candidate_ports,
)
from egt.tools.ppk2.infrastructure.npz_capture import NpzCaptureRepository, read_capture
from tests.support.fake_probe import wait_until


@pytest.fixture()
def factory() -> MockPortFactory:
    return MockPortFactory.default_pair()


@pytest.fixture()
def gateway(factory: MockPortFactory) -> Ppk2Gateway:
    return Ppk2Gateway(
        factory=factory,
        candidates=mock_candidate_ports,
        metadata_timeout=1.0,
    )


# ---------------------------------------------------------------- discovery


def test_discover_returns_only_the_answering_port(gateway: Ppk2Gateway):
    assert gateway.discover() == [MOCK_PORT_A]  # B stays silent like a 2nd usbmodem


def test_discover_while_connected_leaves_the_connected_port_alone(
    gateway: Ppk2Gateway, factory: MockPortFactory
):
    """Probing means open + flush + 0x19: on the port a session already holds that
    pushes a command into the stream and - on some platforms - drops the session."""
    gateway.open(MOCK_PORT_A)
    mock = factory.ports[MOCK_PORT_A]
    del mock.written[:]
    assert gateway.discover() == [MOCK_PORT_A]  # still reported: it is the probe in hand
    assert mock.written == []  # ...without being probed again: no 0x19 into an open session
    assert not mock.closed
    assert gateway.is_connected
    gateway.set_mode(MeasurementMode.AMPERE)  # the session survived the discovery
    assert b"\x11" in b"".join(mock.written)


def test_open_on_silent_port_times_out(factory: MockPortFactory):
    gateway = Ppk2Gateway(
        factory=factory, candidates=mock_candidate_ports, metadata_timeout=0.3
    )
    with pytest.raises(GatewayError) as info:
        gateway.open(MOCK_PORT_B)
    assert info.value.kind is GatewayErrorKind.TIMEOUT
    assert not gateway.is_connected


# ------------------------------------------------------------ open / metadata


def test_open_reads_identity_and_calibration(gateway: Ppk2Gateway):
    gateway.open(MOCK_PORT_A)
    assert gateway.is_connected
    identity = gateway.identity
    assert identity is not None
    assert identity.calibrated is False
    assert identity.hw_code == 45299
    assert identity.vdd_mv == 5000
    assert identity.firmware_mode == 1
    assert gateway.calibration.r == pytest.approx((1031.64, 101.65, 10.15, 0.94, 0.043))
    gateway.close()
    assert not gateway.is_connected
    assert gateway.identity is None


def test_close_then_reopen_works(gateway: Ppk2Gateway):
    gateway.open(MOCK_PORT_A)
    gateway.close()
    gateway.open(MOCK_PORT_A)  # the factory must reopen the closed mock port
    assert gateway.is_connected
    gateway.close()


# ---------------------------------------------------------------- streaming


def _read_until(gateway: Ppk2Gateway, parser: SampleStreamParser, target_bytes: int):
    deadline = time.monotonic() + 3.0
    total = 0
    words = []
    while total < target_bytes and time.monotonic() < deadline:
        data = gateway.read_stream(16_384, 0.2)
        if data:
            words.extend(parser.feed(data))
            total += len(data)
    return total, words


def test_stream_grows_over_time_and_counter_stays_continuous(gateway: Ppk2Gateway):
    gateway.open(MOCK_PORT_A)
    gateway.set_mode(MeasurementMode.AMPERE)
    gateway.start_stream()
    started = time.monotonic()
    total, words = _read_until(gateway, SampleStreamParser(), 40_000)
    elapsed = time.monotonic() - started
    assert total >= 40_000
    assert len(words) >= 10_000
    assert elapsed > 0.05  # real time passed: the stream flows at 100 kSa/s
    missed = sum(
        counter_gap(a.counter, b.counter) for a, b in zip(words, words[1:], strict=False)
    )
    assert missed == 0  # the mock stream is gap-free by default
    gateway.stop_stream()
    gateway.close()


def test_stop_stops_the_stream(gateway: Ppk2Gateway):
    gateway.open(MOCK_PORT_A)
    gateway.start_stream()
    total, _ = _read_until(gateway, SampleStreamParser(), 8_000)
    assert total >= 8_000
    gateway.stop_stream()
    gateway.read_stream(65_536, 0.3)  # drain bytes already in flight
    assert gateway.read_stream(65_536, 0.3) == b""  # nothing new within 0.3 s
    gateway.close()


# ---------------------------------------------------------------- commands


def test_commands_drive_the_mock_device_state(
    gateway: Ppk2Gateway, factory: MockPortFactory
) -> None:
    mocks = factory.ports
    gateway.open(MOCK_PORT_A)
    gateway.set_mode(MeasurementMode.SOURCE)
    gateway.set_source_voltage(SourceVoltage(3300))
    gateway.set_dut_power(True)
    gateway.set_resistor_range(2)
    gateway.set_spike_filtering(False)
    state = mocks[MOCK_PORT_A].state
    assert state.mode is MeasurementMode.SOURCE
    assert state.vdd_mv == 3300
    assert state.dut_power is True
    assert state.resistor_range == 2
    assert state.spike_filtering is False

    del mocks[MOCK_PORT_A].written[:]
    gateway.set_resistor_range(None)  # auto range = re-issue the current mode
    assert b"".join(mocks[MOCK_PORT_A].written) == b"\x11\x02"

    gateway.close()
    assert b"\x20" not in b"".join(mocks[MOCK_PORT_A].written)  # never RESET


# ---------------------------------------------------------------- quit path


def test_shutdown_while_streaming_still_lands_the_npz(tmp_path: Path) -> None:
    """The application quits through ``shutdown``: a measurement still running
    is stopped and written out through the real gateway and repository, not
    abandoned with the port open and the spool unpromoted."""
    gateway = Ppk2Gateway(factory=MockPortFactory.default_pair(), candidates=mock_candidate_ports)
    service = Ppk2Service(gateway, NpzCaptureRepository(tmp_path / "sessions"))
    try:
        service.connect(MOCK_PORT_A)
        wait_until(lambda: service.snapshot().state is ProbeState.CONNECTED, 3.0)
        service.set_mode(MeasurementMode.AMPERE)
        service.start_measurement()
        wait_until(lambda: service.snapshot().stats.n_samples >= 20_000, 3.0)
        service.shutdown()
    finally:
        service.shutdown(1.0, finalize_timeout_s=5.0)
    final = service.snapshot()
    assert final.state is ProbeState.DISCONNECTED
    assert final.capture_active is False
    assert gateway.is_connected is False
    assert final.capture_path is not None and final.capture_path.exists()
    meta, currents, logic = read_capture(final.capture_path)
    assert len(currents) == len(logic) == meta.n_samples
    assert meta.n_samples >= 20_000
    assert meta.sample_rate > 0
    assert list(tmp_path.glob("sessions/ppk2_*/*.ppk2spool")) == []  # promoted, not left behind
