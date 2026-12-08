"""SessionBridge tests: thread switching, batching, overflow notice, stop."""

from __future__ import annotations

import threading

import pytest
from PyQt6.QtCore import QThread
from PyQt6.QtWidgets import QApplication

from egt.tools.serial.domain.session import SessionState
from egt.tools.serial.domain.stream import Direction, RecordKind
from egt.tools.serial.presentation.bridge import SessionBridge
from tests.gui.serial.fake_api import make_record, make_snapshot

pytestmark = pytest.mark.gui


def on_gui_thread() -> bool:
    return QThread.currentThread() is QApplication.instance().thread()


class TestThreadSwitching:
    def test_records_from_worker_thread_arrive_on_the_gui_thread(self, qtbot) -> None:
        bridge = SessionBridge(flush_interval_ms=10)
        received: list[tuple[str, list, bool]] = []
        bridge.records_ready.connect(
            lambda sid, records: received.append((sid, records, on_gui_thread()))
        )
        bridge.start()
        try:
            worker = threading.Thread(
                target=lambda: bridge.on_records("s1", [make_record("s1", seq=1)])
            )
            worker.start()
            worker.join(2)
            assert not worker.is_alive()
            qtbot.waitUntil(lambda: len(received) == 1, timeout=5000)
            session_id, records, was_gui = received[0]
            assert session_id == "s1"
            assert len(records) == 1
            assert was_gui is True
        finally:
            bridge.stop()

    def test_session_and_stats_events_arrive_on_the_gui_thread(self, qtbot) -> None:
        bridge = SessionBridge(flush_interval_ms=10)
        sessions: list[object] = []
        stats: list[object] = []
        bridge.session_changed.connect(lambda snapshot: sessions.append(on_gui_thread()))
        bridge.stats_updated.connect(lambda snapshot: stats.append(on_gui_thread()))
        bridge.start()
        try:
            snapshot = make_snapshot("s1")
            worker = threading.Thread(
                target=lambda: (bridge.on_session_changed(snapshot), bridge.on_stats(snapshot))
            )
            worker.start()
            worker.join(2)
            qtbot.waitUntil(lambda: len(sessions) == 1 and len(stats) == 1, timeout=5000)
            assert sessions == [True]
            assert stats == [True]
        finally:
            bridge.stop()

    def test_callbacks_from_the_gui_thread_itself_are_safe(self, qtbot) -> None:
        bridge = SessionBridge(flush_interval_ms=10)
        received: list[str] = []
        bridge.records_ready.connect(lambda sid, records: received.append(sid))
        bridge.start()
        try:
            bridge.on_records("s1", [make_record("s1")])  # same thread as the timer
            qtbot.waitUntil(lambda: received == ["s1"], timeout=5000)
        finally:
            bridge.stop()


class TestQueueing:
    def test_pending_reflects_queued_events_before_flush(self) -> None:
        bridge = SessionBridge(flush_interval_ms=10**6)  # effectively never fires
        bridge.on_records("s1", [make_record("s1")])
        bridge.on_session_changed(make_snapshot("s1"))
        assert bridge.pending == 2
        assert bridge.dropped == 0

    def test_stop_silences_signals_but_keeps_events_queued(self, qtbot) -> None:
        bridge = SessionBridge(flush_interval_ms=10)
        received: list[str] = []
        bridge.records_ready.connect(lambda sid, records: received.append(sid))
        bridge.start()
        bridge.stop()
        bridge.stop()  # idempotent
        worker = threading.Thread(target=lambda: bridge.on_records("s1", [make_record("s1")]))
        worker.start()
        worker.join(2)
        qtbot.wait(150)
        assert received == []
        assert bridge.pending == 1
        bridge.start()
        bridge.start()  # idempotent
        qtbot.waitUntil(lambda: received == ["s1"], timeout=5000)
        bridge.stop()

    def test_start_before_any_events_emits_nothing(self, qtbot) -> None:
        bridge = SessionBridge(flush_interval_ms=10)
        received: list[str] = []
        bridge.records_ready.connect(lambda sid, records: received.append(sid))
        bridge.start()
        try:
            qtbot.wait(60)
            assert received == []
        finally:
            bridge.stop()


class TestOverflow:
    def test_overflow_drops_oldest_and_appends_a_notice(self, qtbot) -> None:
        # A huge flush interval keeps the timer out of the race; the flush is
        # triggered manually once all events are queued (same code path).
        bridge = SessionBridge(queue_size=3, flush_interval_ms=10**6)
        emissions: list[list] = []
        bridge.records_ready.connect(lambda sid, records: emissions.append(records))
        worker = threading.Thread(
            target=lambda: [
                bridge.on_records("s1", [make_record("s1", seq=n)]) for n in range(1, 11)
            ]
        )
        worker.start()
        worker.join(2)
        assert not worker.is_alive()
        assert bridge.dropped == 7  # 10 events into a 3-slot queue
        bridge.start()
        try:
            bridge._flush()
        finally:
            bridge.stop()
        assert emissions, "flush must emit the surviving records"
        notice = next(
            record for batch in emissions for record in batch if record.kind is RecordKind.NOTICE
        )
        assert notice.direction is Direction.SYS
        assert notice.session_id == "s1"
        assert "丢弃" in notice.text
        digits = "".join(ch for ch in notice.text if ch.isdigit())
        assert int(digits) == 7
        # the notice is the last thing emitted, after the surviving records
        assert emissions[-1][0] is notice

    def test_a_state_change_survives_a_flood_of_records(self) -> None:
        """A snapshot is one small event among thousands of record batches, and
        the ERROR that ends a session is the last one it ever gets: evicted, and
        the pane would show the session open forever. Records are the display's
        to lose (it says so); a state change is not."""
        bridge = SessionBridge(queue_size=3, flush_interval_ms=10**6)
        sessions: list[object] = []
        bridge.session_changed.connect(sessions.append)
        for seq in (1, 2, 3):
            bridge.on_records("s1", [make_record("s1", seq=seq)])
        failed = make_snapshot("s1", state=SessionState.ERROR, revision=9)
        bridge.on_session_changed(failed)  # the queue is full: something gives way
        bridge.on_records("s1", [make_record("s1", seq=4)])
        bridge._flush()
        assert sessions == [failed]
        assert bridge.dropped_state == 0  # nothing but record batches went

    def test_stale_stats_go_before_a_state_change(self) -> None:
        bridge = SessionBridge(queue_size=3, flush_interval_ms=10**6)
        sessions: list[object] = []
        stats: list[object] = []
        bridge.session_changed.connect(sessions.append)
        bridge.stats_updated.connect(stats.append)
        changed = make_snapshot("s1", revision=3)
        bridge.on_session_changed(changed)
        bridge.on_stats(make_snapshot("s1", revision=1))
        bridge.on_stats(make_snapshot("s1", revision=2))
        bridge.on_session_changed(make_snapshot("s1", revision=4))  # full: a stats event goes
        bridge._flush()
        assert [s.revision for s in sessions] == [3, 4]  # first-in-first-out would have lost 3
        assert [s.revision for s in stats] == [2]  # the stale one, not the state change

    def test_state_changes_give_way_only_when_nothing_else_is_queued(self) -> None:
        bridge = SessionBridge(queue_size=2, flush_interval_ms=10**6)
        sessions: list[object] = []
        bridge.session_changed.connect(sessions.append)
        for revision in (1, 2, 3):
            bridge.on_session_changed(make_snapshot("s1", revision=revision))
        assert bridge.dropped == 0
        assert bridge.dropped_state == 1  # and then it is said, and counted as what it is
        bridge._flush()
        assert [s.revision for s in sessions] == [2, 3]

    def test_a_drain_that_dropped_state_events_says_so_and_asks_for_a_resync(self) -> None:
        bridge = SessionBridge(queue_size=2, flush_interval_ms=10**6)
        emissions: list[list] = []
        overflowed: list[bool] = []
        bridge.records_ready.connect(lambda sid, records: emissions.append(records))
        bridge.overflowed.connect(lambda: overflowed.append(True))
        bridge.on_records("s1", [make_record("s1", seq=1)])
        for revision in (1, 2):
            bridge.on_session_changed(make_snapshot("s1", revision=revision))
        bridge.on_session_changed(make_snapshot("s1", revision=3))
        bridge.on_records("s1", [make_record("s1", seq=2)])  # full, only state left: one goes
        bridge._flush()
        notice = next(r for batch in emissions for r in batch if r.kind is RecordKind.NOTICE)
        assert "状态更新" in notice.text and "重新同步" in notice.text
        assert overflowed == [True]
        bridge._flush()  # nothing dropped this time: no second request
        assert overflowed == [True]
        assert bridge.dropped_state == 0

    def test_dropped_counter_resets_after_flush(self, qtbot) -> None:
        bridge = SessionBridge(queue_size=1, flush_interval_ms=10)
        bridge.start()
        try:
            worker = threading.Thread(
                target=lambda: [
                    bridge.on_records("s1", [make_record("s1", seq=n)]) for n in range(1, 6)
                ]
            )
            worker.start()
            worker.join(2)
            qtbot.waitUntil(lambda: bridge.pending == 0 and bridge.dropped == 0, timeout=5000)
            # a full flush cycle happened: the queue is empty and the counter reset
        finally:
            bridge.stop()

    def test_records_are_batched_per_session_in_order(self, qtbot) -> None:
        bridge = SessionBridge(flush_interval_ms=10)
        received: dict[str, list[int]] = {}
        bridge.records_ready.connect(
            lambda sid, records: received.setdefault(sid, []).extend(r.seq for r in records)
        )
        bridge.start()
        try:
            worker = threading.Thread(
                target=lambda: [
                    bridge.on_records("sA", [make_record("sA", seq=n)])
                    or bridge.on_records("sB", [make_record("sB", seq=n)])
                    for n in range(1, 4)
                ]
            )
            worker.start()
            worker.join(2)
            qtbot.waitUntil(lambda: received.get("sA") == [1, 2, 3], timeout=5000)
            assert received["sB"] == [1, 2, 3]
        finally:
            bridge.stop()
