"""Contract-type tests: stream data model, session state and application DTOs."""

from __future__ import annotations

from dataclasses import replace

import pytest

from egt.tools.serial.application.dtos import (
    CaptureInfo,
    PortInfo,
    PortKind,
    SessionErrorInfo,
    SessionErrorKind,
    SessionSnapshot,
)
from egt.tools.serial.domain.config import SerialConfig
from egt.tools.serial.domain.session import SessionState, SessionStatsSnapshot
from egt.tools.serial.domain.stream import (
    DataChunk,
    Direction,
    FramingMode,
    RecordKind,
    StreamRecord,
)


def _snapshot(**overrides: object) -> SessionSnapshot:
    base = SessionSnapshot(
        session_id="abcd1234",
        revision=1,
        config=SerialConfig(endpoint="COM3"),
        state=SessionState.OPEN,
        framing=FramingMode.CHUNK,
        encoding="utf-8",
        stats=SessionStatsSnapshot(),
    )
    return replace(base, **overrides)  # type: ignore[arg-type]


class TestStreamModel:
    def test_chunk_and_record_expose_their_length(self) -> None:
        chunk = DataChunk("s", Direction.RX, 10, b"\x01\x02")
        record = StreamRecord(1, "s", Direction.TX, 11, RecordKind.DATA, b"abc", "abc")
        assert (chunk.length, record.length) == (2, 3)

    def test_model_is_immutable(self) -> None:
        record = StreamRecord(1, "s", Direction.RX, 10, RecordKind.LINE, b"x", "x")
        with pytest.raises(AttributeError):
            record.text = "y"  # type: ignore[misc]


class TestSessionState:
    def test_flags(self) -> None:
        assert SessionState.CLOSED.is_active is False
        assert SessionState.OPEN.is_active is True
        assert SessionState.ERROR.is_active is True
        assert [state for state in SessionState if state.can_send] == [SessionState.OPEN]


class TestStatsSnapshot:
    def test_with_rates_returns_a_copy(self) -> None:
        stats = SessionStatsSnapshot(rx_bytes=10)
        rated = stats.with_rates(rx_rate_bps=5.0, tx_rate_bps=0.0)
        assert (rated.rx_bytes, rated.rx_rate_bps) == (10, 5.0)
        assert stats.rx_rate_bps == 0.0


class TestPortInfo:
    def test_display_name_appends_description(self) -> None:
        info = PortInfo("COM7", "USB Serial Device")
        assert info.display_name == "COM7 - USB Serial Device"

    @pytest.mark.parametrize("description", ["", "  ", "n/a", "N/A", "none", "unknown"])
    def test_placeholder_descriptions_are_dropped(self, description: str) -> None:
        expected = "/dev/cu.debug-console"
        assert PortInfo(expected, description).display_name == expected

    def test_virtual_kind_is_explicit(self) -> None:
        assert PortInfo("sim://sensor", kind=PortKind.VIRTUAL).kind is PortKind.VIRTUAL


class TestSessionSnapshot:
    def test_display_name_and_liveness(self) -> None:
        snap = _snapshot(config=SerialConfig(endpoint="COM3", label="板子"))
        assert snap.display_name == "板子"
        assert snap.is_active is True
        assert _snapshot(state=SessionState.CLOSED).is_active is False

    def test_error_and_capture_are_optional(self) -> None:
        snap = _snapshot()
        assert (snap.error, snap.capture) == (None, None)
        failed = _snapshot(
            state=SessionState.ERROR,
            error=SessionErrorInfo(SessionErrorKind.OPEN_FAILED, "打开失败", 5),
            capture=CaptureInfo(raw_path="/a.bin", text_path="/a.log", started_at_ns=0),
        )
        assert failed.error is not None and failed.error.kind is SessionErrorKind.OPEN_FAILED
        assert failed.capture is not None and failed.capture.bytes_written == 0
