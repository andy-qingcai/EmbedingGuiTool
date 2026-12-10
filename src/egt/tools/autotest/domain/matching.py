"""Match a step's expectation against the bytes received since it started.

The buffer is per step and bounded: a device that keeps talking after the
answer must not grow the tool's memory without limit. Matching is deliberately
dumb (substring for HEX, regex over decoded text) - a plan should not need a
protocol parser to check ``OK``.
"""

from __future__ import annotations

from egt.shared.codecs import safe_decode
from egt.tools.autotest.domain.plan import StepSpec

MAX_RESPONSE_BYTES = 1 << 20


class ResponseBuffer:
    """RX bytes accumulated for the current step attempt."""

    def __init__(self, step: StepSpec, encoding: str) -> None:
        self._step = step
        self._encoding = encoding
        self._data = bytearray()
        self.overflowed = False

    @property
    def data(self) -> bytes:
        return bytes(self._data)

    def reset(self) -> None:
        self._data.clear()
        self.overflowed = False

    def feed(self, chunk: bytes) -> bool:
        """Append ``chunk`` and report whether the expectation is now satisfied."""
        if not chunk:
            return self.matches()
        self._data.extend(chunk)
        if len(self._data) > MAX_RESPONSE_BYTES:
            del self._data[: len(self._data) - MAX_RESPONSE_BYTES]
            self.overflowed = True
        return self.matches()

    def matches(self) -> bool:
        step = self._step
        if step.expect_hex is not None:
            return step.expect_hex in self._data
        if step.expect_text is not None:
            text = safe_decode(self._data, self._encoding)
            return step.expect_text.search(text) is not None
        return False
