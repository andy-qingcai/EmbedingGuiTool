"""The PROCESSING stage of the PPK2 pipeline: sample words -> :class:`SampleBatch`.

bytes (LOADING, done by the gateway) -> **SampleBatch (here)** -> curves/text
(DISPLAY). Pure application logic: no threads, no I/O, no numpy, no Qt.

One instance per measurement. It owns a :class:`SampleStreamParser` (bytes ->
sample words, remainder carried across batches) and a fresh
:class:`SampleConverter` (ADC word -> uA, the official spike-filter state
machine). Creating a new converter per measurement reproduces the official
``AVERAGE_START`` reset; never reuse one across measurements.
"""

from __future__ import annotations

from array import array

from egt.tools.ppk2.application.dtos import SampleBatch
from egt.tools.ppk2.domain.converter import SampleConverter
from egt.tools.ppk2.domain.model import CalibrationTable, SampleWord, counter_gap
from egt.tools.ppk2.domain.protocol import SampleStreamParser

#: Upper bound for NaN placeholders inserted for one counter gap. A real gap
#: between consecutive words is at most ``COUNTER_MOD - 1 = 63`` samples, so
#: this only guards against pathological parser states - the same defensive
#: cap as the verified ``ppk2_mcp`` implementation.
MAX_GAP_INSERT = 1 << 16

_NAN = float("nan")
_NAN_FILL = array("f", [_NAN])


class SamplePipeline:
    """Turns raw stream bytes into per-measurement sample batches.

    :param calibration: the device's conversion coefficients (metadata).
    :param vdd_mv: the VDD used by the conversion (user estimate or metadata).
    :param start_index: position of this measurement's first sample in the
        global sample timeline (0 for a normal measurement).
    """

    def __init__(self, calibration: CalibrationTable, vdd_mv: int, start_index: int = 0) -> None:
        self._calibration = calibration
        self._vdd_mv = int(vdd_mv)
        self._base_index = int(start_index)
        self._parser = SampleStreamParser()
        self._converter = SampleConverter(calibration, self._vdd_mv)
        self._next_index = self._base_index
        self._prev_counter: int | None = None

    # -- state ---------------------------------------------------------------

    @property
    def start_index(self) -> int:
        """Index the next batch will begin at (strictly increasing per sample)."""
        return self._next_index

    @property
    def pending_bytes(self) -> int:
        """Stream bytes buffered inside the parser (a partial < 4 byte word)."""
        return self._parser.pending_bytes

    # -- processing ------------------------------------------------------------

    def feed(self, data: bytes, timestamp_ns: int) -> SampleBatch:
        """Process one raw read; returns the samples it completed.

        Lost-sample handling, per the device's mod-64 counter (``counter_gap``):
        the full gap is accounted as ``missed`` and up to
        :data:`MAX_GAP_INSERT` NaN placeholders (current) and zeros (logic) are
        inserted per gap, so charts and statistics keep the time axis aligned.
        """
        words: list[SampleWord] = self._parser.feed(bytes(data))
        currents = array("f")
        logic = bytearray()
        missed = 0
        converter = self._converter
        for word in words:
            gap = counter_gap(self._prev_counter, word.counter)
            self._prev_counter = word.counter
            if gap:
                missed += gap
                fill = gap if gap < MAX_GAP_INSERT else MAX_GAP_INSERT
                currents.extend(_NAN_FILL * fill)
                logic.extend(bytes(fill))
            currents.append(converter.convert(word))
            logic.append(word.logic)
        batch = SampleBatch(
            start_index=self._next_index,
            current_ua=currents,
            logic=bytes(logic),
            missed=missed,
            timestamp_ns=timestamp_ns,
        )
        self._next_index += len(batch)
        return batch

    # -- runtime options -------------------------------------------------------

    def set_vdd_mv(self, vdd_mv: int) -> None:
        """Apply a new conversion VDD mid-measurement (filter state is kept)."""
        self._vdd_mv = int(vdd_mv)
        self._converter.update_vdd(self._vdd_mv)

    def reset(self) -> None:
        """Start over: parser remainder, counter tracking, converter and index."""
        self._parser = SampleStreamParser()
        self._converter = SampleConverter(self._calibration, self._vdd_mv)
        self._next_index = self._base_index
        self._prev_counter = None
