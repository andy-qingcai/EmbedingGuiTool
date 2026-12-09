"""SocketBridge tests: thread switching, ordering, overflow policy, stop."""

from __future__ import annotations

import threading

import pytest
from PyQt6.QtCore import QThread
from PyQt6.QtWidgets import QApplication

from egt.tools.socket.application.dtos import Direction, NetMessage, NetSnapshot
from egt.tools.socket.presentation.bridge import SocketBridge

pytestmark = pytest.mark.gui


def on_gui_thread() -> bool:
    return QThread.currentThread() is QApplication.instance().thread()


def message(payload: bytes = b"x") -> NetMessage:
    return NetMessage(Direction.RX, 1_700_000_000_000_000_000, payload)


def snapshot(revision: int = 1) -> NetSnapshot:
    return NetSnapshot(revision=revision)


class TestThreadSwitching:
    def test_messages_from_the_worker_arrive_on_the_gui_thread(self, qtbot) -> None:
        bridge = SocketBridge(flush_interval_ms=10)
        received: list[tuple[bytes, bool]] = []
        bridge.message_ready.connect(
            lambda item: received.append((item.data, on_gui_thread()))
        )
        bridge.start()
        try:
            worker = threading.Thread(target=lambda: bridge.on_message(message(b"abc")))
            worker.start()
            worker.join(2)
            assert not worker.is_alive()
            qtbot.waitUntil(lambda: len(received) == 1, timeout=5000)
            assert received[0] == (b"abc", True)
        finally:
            bridge.stop()

    def test_snapshots_from_the_worker_arrive_on_the_gui_thread(self, qtbot) -> None:
        bridge = SocketBridge(flush_interval_ms=10)
        received: list[bool] = []
        bridge.snapshot_changed.connect(lambda _snap: received.append(on_gui_thread()))
        bridge.start()
        try:
            worker = threading.Thread(target=lambda: bridge.on_snapshot(snapshot()))
            worker.start()
            worker.join(2)
            qtbot.waitUntil(lambda: received == [True], timeout=5000)
        finally:
            bridge.stop()

    def test_events_keep_their_order_across_the_thread_switch(self, qtbot) -> None:
        bridge = SocketBridge(flush_interval_ms=10)
        kinds: list[str] = []
        bridge.message_ready.connect(lambda _item: kinds.append("message"))
        bridge.snapshot_changed.connect(lambda _snap: kinds.append("snapshot"))
        bridge.start()

        def work() -> None:
            bridge.on_message(message(b"a"))
            bridge.on_snapshot(snapshot())
            bridge.on_message(message(b"b"))

        try:
            worker = threading.Thread(target=work)
            worker.start()
            worker.join(2)
            qtbot.waitUntil(lambda: len(kinds) == 3, timeout=5000)
            assert kinds == ["message", "snapshot", "message"]
        finally:
            bridge.stop()

    def test_callbacks_from_the_gui_thread_itself_are_safe(self, qtbot) -> None:
        bridge = SocketBridge(flush_interval_ms=10)
        received: list[int] = []
        bridge.message_ready.connect(lambda item: received.append(item.size))
        bridge.start()
        try:
            bridge.on_message(message(b"abcdef"))
            qtbot.waitUntil(lambda: received == [6], timeout=5000)
        finally:
            bridge.stop()


class TestQueueing:
    def test_pending_and_dropped_before_a_flush(self) -> None:
        bridge = SocketBridge(queue_size=2, flush_interval_ms=10**6)
        bridge.on_message(message(b"a"))
        bridge.on_snapshot(snapshot())
        bridge.on_message(message(b"b"))  # evicts the oldest message
        assert bridge.pending == 2
        assert bridge.dropped == 1

    def test_the_oldest_message_is_sacrificed_first(self) -> None:
        bridge = SocketBridge(queue_size=2, flush_interval_ms=10**6)
        bridge.on_snapshot(snapshot())
        bridge.on_message(message(b"old"))
        bridge.on_message(message(b"new"))
        assert bridge.pending == 2
        assert bridge.dropped == 1
        kinds: list[str] = []
        payloads: list[bytes] = []
        bridge.snapshot_changed.connect(lambda _snap: kinds.append("snapshot"))
        bridge.message_ready.connect(
            lambda item: (kinds.append("message"), payloads.append(item.data))
        )
        bridge._flush()  # noqa: SLF001 - the timer's body, driven deterministically
        assert kinds == ["snapshot", "message"]
        assert payloads == [b"new"]

    def test_a_snapshot_goes_only_when_no_message_is_left(self) -> None:
        bridge = SocketBridge(queue_size=1, flush_interval_ms=10**6)
        bridge.on_snapshot(snapshot(1))
        bridge.on_snapshot(snapshot(2))  # no message to evict: the oldest state goes
        assert bridge.pending == 1
        assert bridge.dropped == 1

    def test_stop_silences_signals_but_keeps_events_queued(self, qtbot) -> None:
        bridge = SocketBridge(flush_interval_ms=10)
        received: list[int] = []
        bridge.message_ready.connect(lambda item: received.append(item.size))
        bridge.start()
        bridge.stop()
        bridge.stop()  # idempotent
        worker = threading.Thread(target=lambda: bridge.on_message(message(b"x")))
        worker.start()
        worker.join(2)
        assert received == []  # stopped: the queued event was never flushed
        assert bridge.pending == 1
