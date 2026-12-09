"""HeatmapBridge tests: thread switching, ordering, overflow notice, stop."""

from __future__ import annotations

import threading

import pytest
from PyQt6.QtCore import QThread
from PyQt6.QtWidgets import QApplication

from egt.tools.heatmap.application.dtos import FrameNotice, HeatmapSnapshot
from egt.tools.heatmap.presentation.bridge import HeatmapBridge

pytestmark = pytest.mark.gui


def on_gui_thread() -> bool:
    return QThread.currentThread() is QApplication.instance().thread()


def notice(latest: int = 3, first: int = 0) -> FrameNotice:
    return FrameNotice(first_index=first, latest=latest, total=latest + 1)


def snapshot(error: str | None = None, total: int = 0) -> HeatmapSnapshot:
    return HeatmapSnapshot(revision=1, total=total, error=error)


class TestThreadSwitching:
    def test_frame_notices_from_the_worker_arrive_on_the_gui_thread(self, qtbot) -> None:
        bridge = HeatmapBridge(flush_interval_ms=10)
        received: list[tuple[object, bool]] = []
        bridge.frames_arrived.connect(lambda item: received.append((item, on_gui_thread())))
        bridge.start()
        try:
            worker = threading.Thread(target=lambda: bridge.on_frames(notice(41)))
            worker.start()
            worker.join(2)
            assert not worker.is_alive()
            qtbot.waitUntil(lambda: len(received) == 1, timeout=5000)
            item, was_gui = received[0]
            assert (item.latest, item.total) == (41, 42)  # indices only, never values
            assert was_gui is True
        finally:
            bridge.stop()

    def test_snapshot_and_stats_events_arrive_on_the_gui_thread(self, qtbot) -> None:
        bridge = HeatmapBridge(flush_interval_ms=10)
        snapshots: list[bool] = []
        stats: list[bool] = []
        bridge.snapshot_changed.connect(lambda _snap: snapshots.append(on_gui_thread()))
        bridge.stats_updated.connect(lambda _snap: stats.append(on_gui_thread()))
        bridge.start()
        try:
            worker = threading.Thread(
                target=lambda: (bridge.on_snapshot(snapshot()), bridge.on_stats(snapshot()))
            )
            worker.start()
            worker.join(2)
            qtbot.waitUntil(lambda: len(snapshots) == 1 and len(stats) == 1, timeout=5000)
            assert snapshots == [True]
            assert stats == [True]
        finally:
            bridge.stop()

    def test_events_keep_their_order_across_the_thread_switch(self, qtbot) -> None:
        """A restart's snapshot must be applied before the frames that follow it."""
        bridge = HeatmapBridge(flush_interval_ms=10)
        kinds: list[str] = []
        bridge.frames_arrived.connect(lambda _item: kinds.append("frames"))
        bridge.snapshot_changed.connect(lambda _snap: kinds.append("snapshot"))
        bridge.start()
        try:

            def work() -> None:
                bridge.on_frames(notice(2))
                bridge.on_snapshot(snapshot(total=0))
                bridge.on_frames(notice(0))

            worker = threading.Thread(target=work)
            worker.start()
            worker.join(2)
            qtbot.waitUntil(lambda: len(kinds) == 3, timeout=5000)
            assert kinds == ["frames", "snapshot", "frames"]
        finally:
            bridge.stop()

    def test_callbacks_from_the_gui_thread_itself_are_safe(self, qtbot) -> None:
        bridge = HeatmapBridge(flush_interval_ms=10)
        received: list[int] = []
        bridge.frames_arrived.connect(lambda item: received.append(item.latest))
        bridge.start()
        try:
            bridge.on_frames(notice(7))  # same thread as the timer
            qtbot.waitUntil(lambda: received == [7], timeout=5000)
        finally:
            bridge.stop()


class TestQueueing:
    def test_pending_reflects_queued_events_before_flush(self) -> None:
        bridge = HeatmapBridge(flush_interval_ms=10**6)  # effectively never fires
        bridge.on_frames(notice())
        bridge.on_snapshot(snapshot())
        assert bridge.pending == 2
        assert bridge.dropped == 0

    def test_stop_silences_signals_but_keeps_events_queued(self, qtbot) -> None:
        bridge = HeatmapBridge(flush_interval_ms=10)
        received: list[int] = []
        bridge.frames_arrived.connect(lambda item: received.append(item.latest))
        bridge.start()
        bridge.stop()
        bridge.stop()  # idempotent
        worker = threading.Thread(target=lambda: bridge.on_frames(notice(1)))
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
        bridge = HeatmapBridge(flush_interval_ms=10)
        received: list[object] = []
        bridge.frames_arrived.connect(received.append)
        bridge.start()
        try:
            qtbot.wait(60)
            assert received == []
        finally:
            bridge.stop()

    def test_the_defaults_are_the_documented_ones(self) -> None:
        bridge = HeatmapBridge()
        assert bridge._events.maxlen == 256  # noqa: SLF001
        assert bridge._timer.interval() == 40  # noqa: SLF001

    @pytest.mark.parametrize("keywords", [{"queue_size": 0}, {"flush_interval_ms": 0}])
    def test_invalid_construction_arguments_raise(self, keywords: dict[str, int]) -> None:
        with pytest.raises(ValueError):
            HeatmapBridge(**keywords)


class TestOverflow:
    def test_overflow_drops_oldest_and_notices_after_the_drain(self) -> None:
        # A huge flush interval keeps the timer out of the race; the flush is
        # triggered manually once all events are queued (same code path).
        bridge = HeatmapBridge(queue_size=3, flush_interval_ms=10**6)
        emissions: list[str] = []
        bridge.frames_arrived.connect(lambda _item: emissions.append("frames"))
        bridge.snapshot_changed.connect(lambda _snap: emissions.append("snapshot"))
        bridge.stats_updated.connect(lambda _snap: emissions.append("stats"))
        bridge.overflow_notice.connect(lambda count: emissions.append(f"overflow:{count}"))
        worker = threading.Thread(target=lambda: [bridge.on_frames(notice(n)) for n in range(10)])
        worker.start()
        worker.join(2)
        assert not worker.is_alive()
        assert bridge.dropped == 7  # 10 events into a 3-slot queue
        bridge._flush()
        assert emissions == ["frames", "frames", "frames", "overflow:7"]
        assert bridge.dropped == 0  # reset once reported

    def test_overflow_sacrifices_frame_notices_before_state(self) -> None:
        """A dropped snapshot would leave the controls stale; a notice is only indices."""
        bridge = HeatmapBridge(queue_size=3, flush_interval_ms=10**6)
        got: list[str] = []
        bridge.frames_arrived.connect(lambda _item: got.append("frames"))
        bridge.snapshot_changed.connect(lambda snap: got.append(f"snapshot:{snap.error}"))
        bridge.stats_updated.connect(lambda _snap: got.append("stats"))
        bridge.overflow_notice.connect(lambda count: got.append(f"overflow:{count}"))
        bridge.on_snapshot(snapshot(error="opening"))
        bridge.on_frames(notice(0))
        bridge.on_frames(notice(1))
        bridge.on_snapshot(snapshot(error="failed"))  # queue full by now
        bridge.on_stats(snapshot(error="failed"))
        assert bridge.dropped == 2
        bridge._flush()
        assert got == [
            "snapshot:opening",  # the older state survived
            "snapshot:failed",  # and so did the one that matters most
            "stats",
            "overflow:2",
        ]

    def test_state_is_evicted_only_when_the_queue_holds_nothing_else(self) -> None:
        bridge = HeatmapBridge(queue_size=2, flush_interval_ms=10**6)
        states: list[str] = []
        bridge.snapshot_changed.connect(lambda snap: states.append(snap.error or "none"))
        bridge.on_snapshot(snapshot(error="first"))
        bridge.on_snapshot(snapshot(error="second"))
        bridge.on_snapshot(snapshot(error="third"))
        assert bridge.dropped == 1
        bridge._flush()
        assert states == ["second", "third"]  # the oldest state went, newest kept

    def test_dropped_events_settle_after_the_flush_cycle(self, qtbot) -> None:
        bridge = HeatmapBridge(queue_size=2, flush_interval_ms=10)
        bridge.start()
        try:
            worker = threading.Thread(
                target=lambda: [bridge.on_frames(notice(n)) for n in range(20)]
            )
            worker.start()
            worker.join(2)
            qtbot.waitUntil(lambda: bridge.pending == 0 and bridge.dropped == 0, timeout=5000)
        finally:
            bridge.stop()

    def test_an_empty_drain_emits_nothing(self) -> None:
        bridge = HeatmapBridge(queue_size=2, flush_interval_ms=10**6)
        emissions: list[str] = []
        bridge.frames_arrived.connect(lambda _item: emissions.append("frames"))
        bridge.snapshot_changed.connect(lambda _snap: emissions.append("snapshot"))
        bridge.stats_updated.connect(lambda _snap: emissions.append("stats"))
        bridge.overflow_notice.connect(lambda count: emissions.append(f"overflow:{count}"))
        bridge._flush()
        assert emissions == []
