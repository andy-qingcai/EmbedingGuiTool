"""SerialSession aggregate tests: transition table, failure bookkeeping, stats."""

from __future__ import annotations

import pytest

from egt.tools.serial.domain.config import SerialConfig
from egt.tools.serial.domain.errors import InvalidTransitionError
from egt.tools.serial.domain.session import (
    SerialSession,
    SessionFailure,
    SessionState,
    SessionStats,
)


def make_session() -> SerialSession:
    return SerialSession("s01", SerialConfig("/dev/ttyA", label="A"))


def drive_to_open(session: SerialSession) -> None:
    session.mark_opening()
    session.mark_opened(1000)


class TestLifecycle:
    def test_new_session_starts_closed(self) -> None:
        session = make_session()
        assert session.state is SessionState.CLOSED
        assert session.failure is None
        assert session.stats.errors == 0

    def test_happy_path_closed_to_open_to_closed(self) -> None:
        session = make_session()
        session.mark_opening()
        assert session.state is SessionState.OPENING
        session.mark_opened(1000)
        assert session.state is SessionState.OPEN
        assert session.stats.opened_at_ns == 1000
        session.mark_closing()
        assert session.state is SessionState.CLOSING
        session.mark_closed()
        assert session.state is SessionState.CLOSED

    def test_failure_from_opening(self) -> None:
        session = make_session()
        session.mark_opening()
        session.mark_failure("open_failed", "打开失败", 5)
        assert session.state is SessionState.ERROR
        assert session.failure == SessionFailure(kind="open_failed", message="打开失败", at_ns=5)
        assert session.stats.errors == 1

    def test_failure_from_open(self) -> None:
        session = make_session()
        drive_to_open(session)
        session.mark_failure("device_lost", "设备已断开", 9)
        assert session.state is SessionState.ERROR
        assert session.stats.errors == 1

    def test_error_session_can_still_close(self) -> None:
        session = make_session()
        drive_to_open(session)
        session.mark_failure("read_failed", "读取失败", 1)
        session.mark_closing()
        session.mark_closed()
        assert session.state is SessionState.CLOSED

    def test_state_flags(self) -> None:
        session = make_session()
        assert not session.state.is_active
        assert not session.state.can_send
        drive_to_open(session)
        assert session.state.is_active and session.state.can_send
        session.mark_failure("read_failed", "x", 1)
        assert session.state.is_active and not session.state.can_send

    def test_failure_message_is_kept_verbatim(self) -> None:
        session = make_session()
        drive_to_open(session)
        session.mark_failure("write_failed", "写入失败：超时", 7)
        assert session.failure is not None
        assert session.failure.message == "写入失败：超时"


class TestIllegalTransitions:
    @pytest.mark.parametrize(
        ("action", "setup"),
        [
            ("mark_opening", "opened"),  # OPEN -> OPENING
            ("mark_opened", "closed"),  # CLOSED -> OPEN
            ("mark_opened", "opened"),  # double open
            ("mark_closing", "closed"),
            ("mark_closed", "closed"),  # CLOSED -> CLOSED
            ("mark_closed", "opened"),  # OPEN -> CLOSED without CLOSING
            ("mark_failure", "closed"),
            ("mark_failure", "closing"),
            ("mark_failure", "error"),  # double failure
        ],
    )
    def test_illegal_transitions_raise(self, action: str, setup: str) -> None:
        session = make_session()
        if setup == "opened":
            drive_to_open(session)
        elif setup == "closing":
            drive_to_open(session)
            session.mark_closing()
        elif setup == "error":
            drive_to_open(session)
            session.mark_failure("read_failed", "x", 1)
        method = getattr(session, action)
        with pytest.raises(InvalidTransitionError):
            if action == "mark_opened":
                method(1)
            elif action == "mark_failure":
                method(action, "msg", 1)
            else:
                method()

    def test_error_message_names_both_states(self) -> None:
        session = make_session()
        with pytest.raises(InvalidTransitionError, match="closed"):
            session.mark_opened(1)


class TestCounters:
    def test_record_rx_updates_bytes_records_and_time(self) -> None:
        stats = SessionStats()
        stats.record_rx(10, 2, 55)
        stats.record_rx(5, 1, 60)
        snapshot = stats.snapshot()
        assert snapshot.rx_bytes == 15
        assert snapshot.rx_records == 3
        assert snapshot.last_rx_ns == 60
        assert snapshot.last_tx_ns is None

    def test_record_tx_updates_bytes_records_and_time(self) -> None:
        stats = SessionStats()
        stats.record_tx(7, 1, 42)
        snapshot = stats.snapshot()
        assert snapshot.tx_bytes == 7
        assert snapshot.tx_records == 1
        assert snapshot.last_tx_ns == 42

    def test_chunk_counters(self) -> None:
        stats = SessionStats()
        stats.record_rx_chunk()
        stats.record_rx_chunk()
        stats.record_tx_chunk()
        snapshot = stats.snapshot()
        assert snapshot.rx_chunks == 2
        assert snapshot.tx_chunks == 1

    def test_snapshot_carries_rates(self) -> None:
        stats = SessionStats()
        stats.record_rx(100, 1, 1)
        snapshot = stats.snapshot(rx_rate_bps=12.5, tx_rate_bps=0.0)
        assert snapshot.rx_rate_bps == 12.5
        assert snapshot.tx_rate_bps == 0.0
        assert snapshot.rx_bytes == 100

    def test_opened_at_defaults_to_none_until_marked(self) -> None:
        assert SessionStats().snapshot().opened_at_ns is None
        stats = SessionStats()
        stats.opened_at_ns = 123
        assert stats.snapshot().opened_at_ns == 123

    def test_aggregate_counters_reach_the_stats_object(self) -> None:
        session = make_session()
        session.record_rx(3, 1, 10)
        session.record_rx_chunk()
        session.record_tx(4, 1, 11)
        session.record_tx_chunk()
        assert session.stats.rx_bytes == 3
        assert session.stats.rx_chunks == 1
        assert session.stats.tx_bytes == 4
        assert session.stats.tx_chunks == 1
        assert session.stats.errors == 0
