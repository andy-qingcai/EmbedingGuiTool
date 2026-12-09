"""RttBridge: queue order, data-first eviction, overflow count, start/stop."""

from __future__ import annotations

import threading

import pytest

from egt.tools.rtt.application.dtos import RttDataEvent, RttLogEvent, RttSnapshot
from egt.tools.rtt.presentation.bridge import RttBridge

pytestmark = pytest.mark.gui

TS = 1_700_000_000_000_000_000


def test_events_keep_their_order() -> None:
    bridge = RttBridge()
    data_seen: list[bytes] = []
    snapshots: list[RttSnapshot] = []
    logs: list[str] = []
    bridge.data_arrived.connect(lambda event: data_seen.append(event.data))
    bridge.snapshot_changed.connect(snapshots.append)
    bridge.log_arrived.connect(lambda event: logs.append(event.message))
    bridge.on_data(RttDataEvent(0, TS, b"a"))
    bridge.on_snapshot(RttSnapshot(revision=1))
    bridge.on_log(RttLogEvent(TS, "info", "hello"))
    bridge.on_data(RttDataEvent(0, TS, b"b"))
    bridge._flush()  # noqa: SLF001 - the timer's slot, driven explicitly
    assert data_seen == [b"a", b"b"]
    assert [snapshot.revision for snapshot in snapshots] == [1]
    assert logs == ["hello"]


def test_the_queue_is_bounded_and_drops_data_before_state() -> None:
    bridge = RttBridge(queue_size=2)
    dropped: list[int] = []
    data_seen: list[bytes] = []
    snapshots: list[int] = []
    bridge.overflow_notice.connect(dropped.append)
    bridge.data_arrived.connect(lambda event: data_seen.append(event.data))
    bridge.snapshot_changed.connect(lambda snapshot: snapshots.append(snapshot.revision))
    bridge.on_snapshot(RttSnapshot(revision=1))
    bridge.on_data(RttDataEvent(0, TS, b"a"))
    bridge.on_data(RttDataEvent(0, TS, b"b"))  # queue full: the oldest data goes
    assert bridge.pending == 2
    assert bridge.dropped == 1
    bridge._flush()  # noqa: SLF001
    assert snapshots == [1]
    assert data_seen == [b"b"]
    assert dropped == [1]


def test_a_log_line_is_dropped_before_a_snapshot() -> None:
    bridge = RttBridge(queue_size=2)
    bridge.on_snapshot(RttSnapshot(revision=1))
    bridge.on_log(RttLogEvent(TS, "info", "one"))
    bridge.on_log(RttLogEvent(TS, "info", "two"))  # the oldest log goes
    logs: list[str] = []
    bridge.log_arrived.connect(lambda event: logs.append(event.message))
    revisions: list[int] = []
    bridge.snapshot_changed.connect(lambda snapshot: revisions.append(snapshot.revision))
    bridge._flush()  # noqa: SLF001
    assert revisions == [1]
    assert logs == ["two"]
    assert bridge.dropped == 0  # the drop was counted for the previous drain only


def test_a_listener_callback_from_another_thread_only_enqueues() -> None:
    bridge = RttBridge(queue_size=8)
    threads = [
        threading.Thread(target=bridge.on_data, args=(RttDataEvent(0, TS, bytes([n])),))
        for n in range(8)
    ]
    for worker in threads:
        worker.start()
    for worker in threads:
        worker.join(2.0)
    assert bridge.pending == 8


def test_start_and_stop_control_the_timer() -> None:
    bridge = RttBridge()
    assert not bridge._timer.isActive()  # noqa: SLF001
    bridge.start()
    assert bridge._timer.isActive()  # noqa: SLF001
    bridge.start()  # idempotent
    bridge.stop()
    assert not bridge._timer.isActive()  # noqa: SLF001
    bridge.stop()  # idempotent


def test_an_idle_drain_emits_nothing() -> None:
    bridge = RttBridge()
    emitted: list[object] = []
    bridge.data_arrived.connect(emitted.append)
    bridge.snapshot_changed.connect(emitted.append)
    bridge._flush()  # noqa: SLF001
    assert emitted == []
