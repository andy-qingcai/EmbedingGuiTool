"""PPK2 domain tests: value objects, protocol knowledge and the converter's golden values.

The converter cases are ported together with the implementation from the
verified ``ppk2_mcp`` project, so a porting mistake cannot hide.
"""

from __future__ import annotations

import pytest

from egt.tools.ppk2.domain.converter import ADC_MULTIPLIER, SampleConverter, SpikeFilterParams
from egt.tools.ppk2.domain.model import (
    COUNTER_MOD,
    RANGE_COUNT,
    SAMPLE_RATE_HZ,
    CalibrationTable,
    MeasurementMode,
    PowerStats,
    SampleWord,
    SourceVoltage,
    counter_gap,
)
from egt.tools.ppk2.domain.protocol import (
    Cmd,
    SampleStreamParser,
    cmd_set_dut_power,
    cmd_set_mode,
    cmd_set_resistor_range,
    cmd_set_source_voltage,
    cmd_spike_filtering,
    cmd_start,
    cmd_stop,
    parse_metadata,
)

DEFAULTS = CalibrationTable()

# Real-device metadata sample (docs/NOTES.md §3), recorded on the reference hardware.
REAL_METADATA = """Calibrated: 0
R0: 1003.40820312500000000000
R1: 101.79050445556640000000
R2: 10.28179359436035200000
R3: 0.96499705314636230000
R4: 0.05720885843038559000
GS0: 1.0
GI0: 1.0
O0: 0.5
S0: 0.1
I0: 0.2
UG0: 1.0
VDD: 5000
HW: 45299
mode: 2
IA: 60
END
"""


class TestValueObjects:
    def test_source_voltage_clamps_to_domain(self) -> None:
        assert SourceVoltage(300).millivolts == 800
        assert SourceVoltage(9999).millivolts == 5000
        assert SourceVoltage(3000).millivolts == 3000

    def test_source_voltage_encoding_matches_real_device_probe(self) -> None:
        # encoding verified on real hardware (NOTES.md §5)
        assert SourceVoltage(3000).encoded() == (11, 184)
        assert SourceVoltage(2000).encoded() == (7, 208)
        assert SourceVoltage(800).encoded() == (3, 32)

    def test_sample_word_bit_fields(self) -> None:
        word = 25 | (2 << 14) | (5 << 18) | (0xAB << 24)
        sw = SampleWord.from_uint32(word)
        assert sw.adc14 == 100  # (word & 0x3FFF) * 4
        assert (sw.range, sw.counter, sw.logic) == (2, 5, 0xAB)

    def test_counter_gap(self) -> None:
        assert counter_gap(None, 7) == 0
        assert counter_gap(3, 4) == 0  # continuous
        assert counter_gap(3, 10) == 6  # six missing
        assert counter_gap(63, 0) == 0  # continuous across the wrap-around
        assert counter_gap(60, 2) == 5  # wrap-around with a gap

    def test_calibration_table_default_and_override(self) -> None:
        cal = CalibrationTable()
        assert len(cal.r) == RANGE_COUNT == 5
        # official behaviour: R = 0 counts as bad calibration and is not applied
        assert cal.overridden("r", 0, 0.0).r[0] == cal.r[0]
        assert cal.overridden("r", 0, 999.0).r[0] == 999.0
        assert cal.r[0] == 1031.64  # the original is immutable
        with pytest.raises(ValueError, match="5 entries"):
            CalibrationTable(r=(1.0, 2.0))
        with pytest.raises(ValueError, match="unknown calibration field"):
            cal.overridden("nope", 0, 1.0)

    def test_constants_match_the_official_device(self) -> None:
        assert SAMPLE_RATE_HZ == 100_000.0
        assert COUNTER_MOD == 64
        assert MeasurementMode.AMPERE.opcode_param == 1
        assert MeasurementMode.SOURCE.opcode_param == 2

    def test_power_stats_missed_ratio(self) -> None:
        assert PowerStats().missed_ratio == 0.0
        # n_samples is the whole sample axis, the lost ones' NaN placeholders included.
        assert PowerStats(n_samples=100, missed_samples=10).missed_ratio == pytest.approx(0.1)
        assert PowerStats(n_samples=10, missed_samples=10).missed_ratio == pytest.approx(1.0)


class TestProtocol:
    def test_command_frames_match_the_official_constants(self) -> None:
        assert cmd_start() == b"\x06"
        assert cmd_stop() == b"\x07"
        assert cmd_set_mode(MeasurementMode.AMPERE) == b"\x11\x01"
        assert cmd_set_mode(MeasurementMode.SOURCE) == b"\x11\x02"
        assert cmd_set_source_voltage(SourceVoltage(3000)) == b"\x0d\x0b\xb8"
        assert cmd_set_dut_power(True) == b"\x0c\x01"
        assert cmd_set_dut_power(False) == b"\x0c\x00"
        assert cmd_set_resistor_range(4) == b"\x12\x04"
        assert cmd_spike_filtering(True) == b"\x15"
        assert cmd_spike_filtering(False) == b"\x16"
        assert bytes([Cmd.GET_METADATA]) == b"\x19"

    def test_resistor_range_is_bounded(self) -> None:
        with pytest.raises(ValueError, match="0-4"):
            cmd_set_resistor_range(5)

    def test_regulator_encoding_boundaries(self) -> None:
        # diff = mV - 800 + 32; b1 = 3 + diff // 256; b2 = diff % 256
        assert cmd_set_source_voltage(SourceVoltage(800)).hex() == "0d0320"  # diff 32
        assert cmd_set_source_voltage(SourceVoltage(5000)).hex() == "0d1388"  # diff 4232

    def test_parse_real_device_metadata(self) -> None:
        identity, calibration = parse_metadata(REAL_METADATA)
        assert identity.hw_code == 45299
        assert identity.calibrated is False
        assert identity.vdd_mv == 5000
        assert identity.firmware_mode == 2
        assert identity.ia == pytest.approx(60.0)
        assert calibration.r[0] == pytest.approx(1003.408203125)
        assert calibration.r[4] == pytest.approx(0.05720885843038559)
        assert (calibration.o[0], calibration.s[0], calibration.i[0]) == (0.5, 0.1, 0.2)
        assert calibration.gs[1] == 1.0 and calibration.ug[0] == 1.0

    def test_parse_metadata_tolerates_garbage_and_falls_back(self) -> None:
        identity, calibration = parse_metadata("no colons here\nHW: abc\nR0: x\nEND\n")
        assert identity.hw_code is None
        assert calibration == CalibrationTable()

    def test_stream_parser_keeps_a_partial_word(self) -> None:
        parser = SampleStreamParser()
        word = (25 | (2 << 14) | (5 << 18) | (0xAB << 24)).to_bytes(4, "little")
        assert parser.feed(word[:3]) == []
        assert parser.pending_bytes == 3
        words = parser.feed(word[3:] + word)
        assert len(words) == 2
        assert (words[0].adc14, words[0].range, words[0].counter, words[0].logic) == (
            100,
            2,
            5,
            0xAB,
        )
        assert parser.pending_bytes == 0


class TestConverter:
    def test_zero_adc_is_zero_ua(self) -> None:
        conv = SampleConverter(DEFAULTS, vdd_mv=5000)
        assert conv.convert(SampleWord(0, 0, 0, 0)) == pytest.approx(0.0, abs=1e-9)

    def test_golden_value_default_calibration(self) -> None:
        # rWog = 65532 * (1.8/163840) / 1031.64 = 6.97956e-4 A
        # amps = rWog * (1*rWog + 1) = 6.98434e-4 A -> 698.434 uA
        assert ADC_MULTIPLIER == pytest.approx(1.8 / 163840.0)
        conv = SampleConverter(DEFAULTS, vdd_mv=5000)
        full_scale = SampleWord(adc14=16383 * 4, range=0, counter=1, logic=0)
        assert conv.convert(full_scale) == pytest.approx(698.434, rel=1e-3)

    def test_constant_input_is_stable(self) -> None:
        conv = SampleConverter(DEFAULTS, vdd_mv=5000)
        outs = [conv.convert(SampleWord(4000, 1, counter, 0)) for counter in range(10)]
        assert outs[-1] == pytest.approx(outs[-2], rel=1e-6)
        assert all(o > 0 for o in outs)

    def test_range4_first_samples_carry_previous_rolling(self) -> None:
        conv = SampleConverter(DEFAULTS, vdd_mv=5000)
        last = 0.0
        for counter in range(10):
            last = conv.convert(SampleWord(4000, 1, counter % 64, 0))
        first_on_r4 = conv.convert(SampleWord(60000, 4, 10, 0))
        assert first_on_r4 == pytest.approx(last, rel=1e-9)
        second = conv.convert(SampleWord(60000, 4, 11, 0))
        assert second == pytest.approx(last, rel=1e-9)
        third = conv.convert(SampleWord(60000, 4, 12, 0))
        assert third > last * 2

    def test_vdd_enters_through_the_correction_terms(self) -> None:
        cal = CalibrationTable().overridden("s", 0, 1.0)
        low = SampleConverter(cal, vdd_mv=1000).convert(SampleWord(0, 0, 0, 0))
        high = SampleConverter(cal, vdd_mv=5000).convert(SampleWord(0, 0, 0, 0))
        # amps = ug * (s * VDD + I) = 1.0 * 1.0 V = 1 A = 1e6 uA
        assert low == pytest.approx(1.0e6)
        assert high == pytest.approx(5.0e6)

    def test_spike_filter_params_default_to_the_official_values(self) -> None:
        params = SpikeFilterParams()
        assert (params.alpha, params.alpha5, params.samples) == (0.18, 0.06, 3)
