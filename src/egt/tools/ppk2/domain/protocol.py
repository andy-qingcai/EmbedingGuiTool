"""Protocol knowledge of the PPK2 (pure functions, no I/O).

Command frames, the metadata reply parser and the measurement-stream parser.
Ported from the verified ``ppk2_mcp`` implementation; opcodes match Nordic's
pc-nrfconnect-ppk ``src/constants.ts`` (see docs/NOTES.md for the evidence).
The byte transport itself lives in the infrastructure layer.
"""

from __future__ import annotations

from enum import IntEnum

from egt.tools.ppk2.domain.model import (
    CalibrationTable,
    DeviceIdentity,
    MeasurementMode,
    SampleWord,
    SourceVoltage,
)


class Cmd(IntEnum):
    """Official PPKCommands (pc-nrfconnect-ppk src/constants.ts)."""

    GET_METADATA = 0x19
    AVERAGE_START = 0x06
    AVERAGE_STOP = 0x07
    SET_POWER_MODE = 0x11
    DEVICE_RUNNING_SET = 0x0C
    REGULATOR_SET = 0x0D
    RES_USER_SET = 0x12
    SPIKE_FILTERING_ON = 0x15
    SPIKE_FILTERING_OFF = 0x16
    RESET = 0x20  # triggers a USB re-enumeration; never sent by the tool's normal flow


def cmd_get_metadata() -> bytes:
    return bytes([Cmd.GET_METADATA])


def cmd_start() -> bytes:
    return bytes([Cmd.AVERAGE_START])


def cmd_stop() -> bytes:
    return bytes([Cmd.AVERAGE_STOP])


def cmd_set_mode(mode: MeasurementMode) -> bytes:
    return bytes([Cmd.SET_POWER_MODE, mode.opcode_param])


def cmd_set_source_voltage(voltage: SourceVoltage) -> bytes:
    b1, b2 = voltage.encoded()
    return bytes([Cmd.REGULATOR_SET, b1, b2])


def cmd_set_dut_power(on: bool) -> bytes:
    return bytes([Cmd.DEVICE_RUNNING_SET, 1 if on else 0])


def cmd_set_resistor_range(rng: int) -> bytes:
    """0x12 with a range 0-4; an out-of-range value is a programming error."""
    if not 0 <= rng <= 4:
        raise ValueError(f"resistor range must be 0-4, got {rng!r}")
    return bytes([Cmd.RES_USER_SET, rng])


def cmd_spike_filtering(on: bool) -> bytes:
    return bytes([Cmd.SPIKE_FILTERING_ON if on else Cmd.SPIKE_FILTERING_OFF])


def parse_metadata(text: str) -> tuple[DeviceIdentity, CalibrationTable]:
    """Parse the ASCII metadata reply (``Key: value`` lines ending with ``END``).

    Tolerant: unknown keys are ignored; missing or malformed numbers fall back to
    the official defaults (an uncalibrated device converts with them too; its
    ``Calibrated`` flag is reported separately).
    """
    values: dict[str, str] = {}
    for line in text.splitlines():
        line = line.strip()
        if not line or ":" not in line or line.upper().startswith("END"):
            continue
        key, _, val = line.partition(":")
        values[key.strip().lower()] = val.strip()

    def num(key: str, default: float) -> float:
        try:
            return float(values.get(key, ""))
        except (TypeError, ValueError):
            return default

    calibration = CalibrationTable()
    for name in CalibrationTable._FIELDS:  # noqa: SLF001 - same-package protocol parser
        for index in range(5):
            raw = values.get(f"{name}{index}")
            if raw is None:
                continue
            try:
                calibration = calibration.overridden(name, index, float(raw))
            except ValueError:
                continue

    hw = int(num("hw", 0))
    identity = DeviceIdentity(
        hw_code=hw or None,
        ia=num("ia", float("nan")),
        calibrated=bool(int(num("calibrated", 0))),
        vdd_mv=int(num("vdd", 5000)),
        firmware_mode=int(num("mode", 0)) or None,
        raw=text,
    )
    return identity, calibration


class SampleStreamParser:
    """Stream bytes -> sample words (accumulates a remainder shorter than one word)."""

    def __init__(self) -> None:
        self._remainder = b""

    def feed(self, data: bytes) -> list[SampleWord]:
        buf = self._remainder + data
        usable = len(buf) - len(buf) % 4
        words = [
            SampleWord.from_uint32(int.from_bytes(buf[i : i + 4], "little"))
            for i in range(0, usable, 4)
        ]
        self._remainder = buf[usable:]
        return words

    @property
    def pending_bytes(self) -> int:
        return len(self._remainder)
