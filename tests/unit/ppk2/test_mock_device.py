"""Unit tests of the byte-level mock device: metadata, deterministic stream
generation (injected clock, no background thread), fault injection, command
state, factory wiring."""

from __future__ import annotations

import errno
import time

import pytest

from egt.shared.clock import ManualClock
from egt.tools.ppk2.domain.converter import SampleConverter
from egt.tools.ppk2.domain.model import (
    CalibrationTable,
    MeasurementMode,
    SampleWord,
    SourceVoltage,
    counter_gap,
)
from egt.tools.ppk2.domain.protocol import (
    cmd_set_dut_power,
    cmd_set_mode,
    cmd_set_source_voltage,
    cmd_spike_filtering,
    parse_metadata,
)
from egt.tools.ppk2.infrastructure.mock_device import (
    MAX_PENDING_BYTES,
    MOCK_PORT_A,
    MOCK_PORT_B,
    MockDeviceState,
    MockPortFactory,
    MockSerialPort,
    adc_field_for,
    default_waveform,
    mock_candidate_ports,
)


def _words(data: bytes) -> list[int]:
    return [
        int.from_bytes(data[i : i + 4], "little") for i in range(0, len(data) - 3, 4)
    ]


def _counters(data: bytes) -> list[int]:
    return [(word >> 18) & 0x3F for word in _words(data)]


# ---------------------------------------------------------------- metadata


def test_metadata_reply_is_real_device_style():
    mock = MockSerialPort("M", timeout=0.05)
    mock.write(b"\x19")
    buf = b""
    deadline = time.monotonic() + 1.0
    while b"END" not in buf and time.monotonic() < deadline:
        buf += mock.read(256)
    assert b"END" in buf
    assert b"Calibrated: 0" in buf  # real-device sample style, uncalibrated
    identity, _ = parse_metadata(buf.decode("ascii"))
    assert identity.calibrated is False
    assert identity.vdd_mv == 5000
    assert identity.hw_code == 45299
    mock.close()


def test_metadata_is_injectable():
    mock = MockSerialPort("M", metadata="hello\nEND\n", timeout=0.05)
    mock.write(b"\x19")
    assert mock.read(256) == b"hello\nEND\n"
    mock.close()


# ------------------------------------------------------------------- stream


def test_no_stream_before_start():
    clock = ManualClock()
    mock = MockSerialPort("M", clock=clock, timeout=0.02)
    clock.advance(200_000_000)  # 0.2 s: a running device would owe 20000 samples
    assert mock.in_waiting == 0
    mock.close()


def test_stream_is_deterministic_under_injected_clock():
    clock = ManualClock()
    mock = MockSerialPort("M", clock=clock, timeout=0.05)
    mock.write(b"\x06")
    clock.advance(100_000_000)  # 0.1 s -> exactly 10000 samples due
    data = mock.read(40_000)
    assert len(data) == 40_000
    counters = _counters(data)
    assert len(counters) == 10_000
    missed = sum(counter_gap(counters[i], counters[i + 1]) for i in range(len(counters) - 1))
    assert missed == 0  # continuous mod-64 counter by default
    # time stops at 0.1 s: the next read must not invent samples
    assert mock.read(4096) == b""
    mock.write(b"\x07")
    clock.advance(500_000_000)
    assert mock.read(4096) == b""  # stopped: no more data even as time passes
    assert mock.state.streaming is False
    mock.close()


def test_gap_injection_is_visible_in_the_counter():
    clock = ManualClock()
    mock = MockSerialPort("M", clock=clock, timeout=0.05, gap_every=10)
    mock.write(b"\x06")
    clock.advance(10_000_000)  # 0.01 s -> 1000 samples
    data = mock.read(4_000)
    counters = _counters(data)
    missed = sum(counter_gap(counters[i], counters[i + 1]) for i in range(len(counters) - 1))
    assert missed == 100  # one lost sample every 10
    mock.close()


def test_receive_buffer_is_bounded():
    clock = ManualClock()
    mock = MockSerialPort("M", clock=clock, timeout=0.05, max_pending_bytes=1000)
    mock.write(b"\x06")
    clock.advance(50_000_000)  # 0.05 s -> 5000 samples due (20000 bytes)
    # the mock refuses to buffer more than the cap; reading drains it, then
    # catch-up generation refills - the buffer never exceeds the bound
    total = 0
    for _ in range(25):
        chunk = mock.read(1000)
        if not chunk:
            break  # all due data delivered; further reads hit the timeout
        total += len(chunk)
    assert total == 20_000  # all due data was delivered
    assert mock.in_waiting <= 1000
    mock.close()


def test_default_buffer_cap_constant_is_marked():
    assert MAX_PENDING_BYTES == 4 * 1024 * 1024  # ~4 s of stream, documented


def test_dirty_prefix_is_delivered_first():
    mock = MockSerialPort("M", dirty_prefix=b"\xde\xad", timeout=0.02)
    assert mock.in_waiting == 2
    assert mock.read(1) == b"\xde"
    assert mock.read(1) == b"\xad"
    mock.close()


def test_silent_port_never_answers():
    mock = MockSerialPort("M", silent=True, timeout=0.05)
    mock.write(b"\x19")
    assert mock.read(256) == b""
    assert mock.state.mode is MeasurementMode.AMPERE  # nothing changed it
    mock.write(b"\x06")
    assert mock.state.streaming is False  # even start is swallowed
    mock.close()


# ----------------------------------------------------------------- waveform


def test_default_waveform_hits_physical_targets():
    state = MockDeviceState()
    base_adc, base_rng, base_logic = default_waveform(0, state)
    pulse_adc, pulse_rng, pulse_logic = default_waveform(336, state)
    assert (base_rng, base_logic) == (0, 0)  # 9 uA baseline on range 0
    assert pulse_rng == 1 and pulse_logic == 1  # pulse on range 1, logic toggled
    conv = SampleConverter(CalibrationTable(), 5000)
    base = conv.convert(SampleWord(base_adc * 4, base_rng, 0, base_logic))
    # fresh converter: the spike filter would otherwise average across the
    # range switch (which is exactly what the real conversion must do too)
    pulse_conv = SampleConverter(CalibrationTable(), 5000)
    pulse = pulse_conv.convert(SampleWord(pulse_adc * 4, pulse_rng, 0, pulse_logic))
    assert base == pytest.approx(9.0, abs=1.0)
    assert pulse == pytest.approx(500.0, abs=3.0)
    # slight deterministic jitter keeps consecutive baseline words distinct
    assert len({default_waveform(i, state)[0] for i in range(7)}) > 1


def test_adc_field_inverse_conversion_round_trips():
    for current_a, rng in ((9e-6, 0), (500e-6, 1), (4e-3, 3)):
        field = adc_field_for(current_a, rng)
        assert 0 <= field <= 0x3FFF
        converted = field * 4 * (1.8 / 163840.0) / CalibrationTable().r[rng]
        assert converted == pytest.approx(current_a, rel=0.02)


def test_locked_range_overrides_auto_range():
    state = MockDeviceState()
    state.resistor_range = 3
    adc, rng, _ = default_waveform(336, state)  # 336 % 7 == 0: no jitter term
    assert rng == 3
    assert adc == adc_field_for(500e-6, 3)


def test_pulse_window_shape():
    state = MockDeviceState()
    ranges = [default_waveform(i, state)[1] for i in range(2000)]
    assert ranges[:250] == [0] * 250  # baseline starts the stream
    assert ranges[250:350] == [1] * 100
    assert ranges[350:1250] == [0] * 900
    assert ranges[1250:1350] == [1] * 100  # next period


# ----------------------------------------------------------- command state


def test_command_state_is_tracked():
    mock = MockSerialPort("M", timeout=0.05)
    mock.write(cmd_set_mode(MeasurementMode.SOURCE))
    assert mock.state.mode is MeasurementMode.SOURCE
    mock.write(cmd_set_source_voltage(SourceVoltage(3300)))
    assert mock.state.vdd_mv == 3300
    mock.write(cmd_set_dut_power(True))
    assert mock.state.dut_power is True
    mock.write(cmd_set_dut_power(False))
    assert mock.state.dut_power is False
    mock.write(cmd_set_dut_power(True))
    mock.write(bytes([0x12, 3]))  # RES_USER_SET
    assert mock.state.resistor_range == 3
    mock.write(cmd_spike_filtering(False))
    assert mock.state.spike_filtering is False
    mock.write(cmd_spike_filtering(True))
    assert mock.state.spike_filtering is True
    mock.write(b"\x11\x09")  # unknown mode byte: ignored like the firmware
    assert mock.state.mode is MeasurementMode.SOURCE
    mock.close()


def test_every_write_is_recorded_verbatim():
    mock = MockSerialPort("M", timeout=0.05)
    mock.write(b"\x19")
    mock.write(b"\x06")
    mock.write(b"\x07")
    assert mock.written == [b"\x19", b"\x06", b"\x07"]
    mock.close()


def test_write_on_closed_port_raises():
    mock = MockSerialPort("M")
    mock.close()
    with pytest.raises(OSError):
        mock.write(b"\x19")


def test_reset_is_ignored_like_the_real_flow_requires():
    mock = MockSerialPort("M", timeout=0.05)
    mock.write(b"\x20")  # the tool must never send this; the mock ignores it
    assert mock.in_waiting == 0
    mock.close()


# ------------------------------------------------------------ factory wiring


def test_factory_maps_names_and_reopens():
    factory = MockPortFactory.default_pair()
    assert mock_candidate_ports() == [MOCK_PORT_A, MOCK_PORT_B]
    port_a = factory(MOCK_PORT_A, 0.3)
    assert port_a.timeout == 0.3
    port_a.write(b"\x19")
    assert port_a.in_waiting > 0  # A answers
    port_b = factory(MOCK_PORT_B, 0.3)
    port_b.write(b"\x19")
    assert port_b.in_waiting == 0  # B is silent
    port_a.close()
    again = factory(MOCK_PORT_A, 0.2)  # reopening a closed mock must work
    assert again.closed is False
    assert again.in_waiting == 0


def test_factory_unknown_port_raises_enoent():
    factory = MockPortFactory.default_pair()
    with pytest.raises(FileNotFoundError) as info:
        factory("MOCK-PPK2-Z", 0.1)
    assert info.value.errno == errno.ENOENT
