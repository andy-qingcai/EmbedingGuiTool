"""PlotBridge tests: thread switching, ordering, overflow notice, stop."""

from __future__ import annotations

import threading

import pytest
from PyQt6.QtCore import QThread
from PyQt6.QtWidgets import QApplication

from egt.tools.plot.presentation.bridge import PlotBridge
from tests.gui.plot.fake_api import make_batch, make_snapshot

pytestmark = pytest.mark.gui


def on_gui_thread() -> bool:
    return QThread.currentThread() is QApplication.instance().thread()


class TestThreadSwitching:
    def test_rows_from_the_worker_thread_arrive_on_the_gui_thread(self, qtbot) -> None:
        bridge = PlotBridge(flush_interval_ms=10)
        received: list[tuple[object, bool]] = []
        bridge.rows_ready.connect(lambda batch: received.append((batch, on_gui_thread())))
        bridge.start()
        try:
            worker = threading.Thread(target=lambda: bridge.on_rows(make_batch(0, [1.0, 2.0])))
            worker.start()
            worker.join(2)
            assert not worker.is_alive()
            qtbot.waitUntil(lambda: len(received) == 1, timeout=5000)
            batch, was_gui = received[0]
            assert list(batch.values[0]) == [1.0, 2.0]
            assert was_gui is True
        finally:
            bridge.stop()

    def test_snapshot_and_stats_events_arrive_on_the_gui_thread(self, qtbot) -> None:
        bridge = PlotBridge(flush_interval_ms=10)
        snapshots: list[bool] = []
        stats: list[bool] = []
        bridge.snapshot_changed.connect(lambda snapshot: snapshots.append(on_gui_thread()))
        bridge.stats_updated.connect(lambda snapshot: stats.append(on_gui_thread()))
        bridge.start()
        try:
            snapshot = make_snapshot()
            worker = threading.Thread(
                target=lambda: (bridge.on_snapshot(snapshot), bridge.on_stats(snapshot))
            )
            worker.start()
            worker.join(2)
            qtbot.waitUntil(lambda: len(snapshots) == 1 and len(stats) == 1, timeout=5000)
            assert snapshots == [True]
            assert stats == [True]
        finally:
            bridge.stop()

    def test_events_keep_their_order_across_the_thread_switch(self, qtbot) -> None:
        """A rebuild's snapshot must be applied before the rows that follow it."""
        bridge = PlotBridge(flush_interval_ms=10)
        kinds: list[tuple[str, int]] = []
        bridge.rows_ready.connect(lambda batch: kinds.append(("rows", batch.start_index)))
        bridge.snapshot_changed.connect(lambda snap: kinds.append(("snapshot", snap.rows)))
        bridge.start()
        try:

            def work() -> None:
                bridge.on_rows(make_batch(0, [1.0]))
                bridge.on_snapshot(make_snapshot(rows=0))
                bridge.on_rows(make_batch(0, [5.0]))

            worker = threading.Thread(target=work)
            worker.start()
            worker.join(2)
            qtbot.waitUntil(lambda: len(kinds) == 3, timeout=5000)
            assert kinds == [("rows", 0), ("snapshot", 0), ("rows", 0)]
        finally:
            bridge.stop()

    def test_callbacks_from_the_gui_thread_itself_are_safe(self, qtbot) -> None:
        bridge = PlotBridge(flush_interval_ms=10)
        received: list[int] = []
        bridge.rows_ready.connect(lambda batch: received.append(batch.start_index))
        bridge.start()
        try:
            bridge.on_rows(make_batch(7, [0.0]))  # same thread as the timer
            qtbot.waitUntil(lambda: received == [7], timeout=5000)
        finally:
            bridge.stop()


class TestQueueing:
    def test_pending_reflects_queued_events_before_flush(self) -> None:
        bridge = PlotBridge(flush_interval_ms=10**6)  # effectively never fires
        bridge.on_rows(make_batch(0, [1.0]))
        bridge.on_snapshot(make_snapshot())
        assert bridge.pending == 2
        assert bridge.dropped == 0

    def test_stop_silences_signals_but_keeps_events_queued(self, qtbot) -> None:
        bridge = PlotBridge(flush_interval_ms=10)
        received: list[int] = []
        bridge.rows_ready.connect(lambda batch: received.append(batch.start_index))
        bridge.start()
        bridge.stop()
        bridge.stop()  # idempotent
        worker = threading.Thread(target=lambda: bridge.on_rows(make_batch(1, [1.0])))
        worker.start()
        worker.join(2)
        qtbot.wait(150)
        assert received == []
        assert bridge.pending == 1
        bridge.start()
        bridge.start()  # idempotent
        qtbot.waitUntil(lambda: received == [1], timeout=5000)
        bridge.stop()

    def test_start_before_any_events_emits_nothing(self, qtbot) -> None:
        bridge = PlotBridge(flush_interval_ms=10)
        received: list[object] = []
        bridge.rows_ready.connect(received.append)
        bridge.start()
        try:
            qtbot.wait(60)
            assert received == []
        finally:
            bridge.stop()

    def test_invalid_construction_arguments_raise(self) -> None:
        with pytest.raises(ValueError):
            PlotBridge(queue_size=0)
        with pytest.raises(ValueError):
            PlotBridge(flush_interval_ms=0)


class TestOverflow:
    def test_overflow_drops_oldest_and_notices_after_the_drain(self) -> None:
        # A huge flush interval keeps the timer out of the race; the flush is
        # triggered manually once all events are queued (same code path).
        bridge = PlotBridge(queue_size=3, flush_interval_ms=10**6)
        emissions: list[str] = []
        bridge.rows_ready.connect(lambda _batch: emissions.append("rows"))
        bridge.snapshot_changed.connect(lambda _snapshot: emissions.append("snapshot"))
        bridge.stats_updated.connect(lambda _snapshot: emissions.append("stats"))
        bridge.overflow_notice.connect(lambda count: emissions.append(f"overflow:{count}"))
        worker = threading.Thread(
            target=lambda: [bridge.on_rows(make_batch(n, [1.0])) for n in range(10)]
        )
        worker.start()
        worker.join(2)
        assert not worker.is_alive()
        assert bridge.dropped == 7  # 10 events into a 3-slot queue
        bridge._flush()
        assert emissions == ["rows", "rows", "rows", "overflow:7"]
        assert bridge.dropped == 0  # reset once reported

    def test_overflow_sacrifices_row_batches_before_state(self) -> None:
        """A dropped snapshot would leave the controls stale; pixels are cheaper."""
        bridge = PlotBridge(queue_size=3, flush_interval_ms=10**6)
        got: list[str] = []
        bridge.rows_ready.connect(lambda _batch: got.append("rows"))
        bridge.snapshot_changed.connect(lambda snap: got.append(f"snapshot:{snap.error}"))
        bridge.stats_updated.connect(lambda _snap: got.append("stats"))
        bridge.overflow_notice.connect(lambda count: got.append(f"overflow:{count}"))
        bridge.on_snapshot(make_snapshot(error="opening"))
        bridge.on_rows(make_batch(0, [1.0]))
        bridge.on_rows(make_batch(1, [2.0]))
        bridge.on_snapshot(make_snapshot(error="failed"))  # queue full by now
        bridge.on_stats(make_snapshot(error="failed"))
        assert bridge.dropped == 2
        bridge._flush()
        assert got == [
            "snapshot:opening",  # the older state survived
            "snapshot:failed",  # and so did the one that matters most
            "stats",
            "overflow:2",
        ]

    def test_state_is_evicted_only_when_the_queue_holds_nothing_else(self) -> None:
        bridge = PlotBridge(queue_size=2, flush_interval_ms=10**6)
        states: list[str] = []
        bridge.snapshot_changed.connect(lambda snap: states.append(snap.error or "none"))
        bridge.on_snapshot(make_snapshot(error="first"))
        bridge.on_snapshot(make_snapshot(error="second"))
        bridge.on_snapshot(make_snapshot(error="third"))
        assert bridge.dropped == 1
        bridge._flush()
        assert states == ["second", "third"]  # the oldest state went, newest kept

    def test_dropped_events_settle_after_the_flush_cycle(self, qtbot) -> None:
        bridge = PlotBridge(queue_size=2, flush_interval_ms=10)
        bridge.start()
        try:
            worker = threading.Thread(
                target=lambda: [bridge.on_rows(make_batch(n, [1.0])) for n in range(20)]
            )
            worker.start()
            worker.join(2)
            qtbot.waitUntil(lambda: bridge.pending == 0 and bridge.dropped == 0, timeout=5000)
            # a full flush cycle happened: the queue is empty and the counter reset
        finally:
            bridge.stop()
