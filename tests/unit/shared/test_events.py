"""EventBus tests: isolation, thread safety and subscription bookkeeping."""

from __future__ import annotations

import logging
import threading
from collections.abc import Callable

import pytest

from egt.shared.events import EventBus


class TestSubscribe:
    def test_delivers_event_to_every_handler_in_subscription_order(self) -> None:
        bus = EventBus()
        seen: list[tuple[str, object]] = []
        bus.subscribe("t", lambda e: seen.append(("a", e)))
        bus.subscribe("t", lambda e: seen.append(("b", e)))
        assert bus.publish("t", 42) == 2
        assert seen == [("a", 42), ("b", 42)]

    def test_topics_are_isolated_and_matched_exactly(self) -> None:
        bus = EventBus()
        hits: list[str] = []
        bus.subscribe("serial/records", lambda e: hits.append("exact"))
        assert bus.publish("serial/records/extra", None) == 0
        assert bus.publish("serial", None) == 0
        assert hits == []

    def test_publish_without_handlers_is_a_noop(self) -> None:
        assert EventBus().publish("nobody") == 0

    def test_empty_topic_is_rejected(self) -> None:
        with pytest.raises(ValueError, match="non-empty"):
            EventBus().subscribe("", lambda e: None)

    def test_unsubscribe_stops_delivery_and_reports_membership(self) -> None:
        bus = EventBus()
        calls: list[int] = []
        off = bus.subscribe("t", lambda e: calls.append(e))
        off()
        off()  # second call is harmless
        bus.publish("t", 1)
        assert calls == []
        assert bus.unsubscribe("t", lambda e: None) is False
        assert bus.topics() == ()


class TestIsolation:
    def test_a_failing_handler_does_not_break_the_others(
        self, caplog: pytest.LogCaptureFixture
    ) -> None:
        bus = EventBus()
        seen: list[str] = []

        def boom(_event: object) -> None:
            raise RuntimeError("plugin bug")

        bus.subscribe("t", boom)
        bus.subscribe("t", lambda e: seen.append("after"))
        with caplog.at_level(logging.ERROR):
            assert bus.publish("t", None) == 1
        assert seen == ["after"]
        assert "plugin bug" in caplog.text

    def test_a_failing_handler_does_not_propagate_to_the_publisher(self) -> None:
        bus = EventBus()
        bus.subscribe("t", lambda e: 1 / 0)
        assert bus.publish("t") == 0


class TestThreadSafety:
    def test_every_handler_receives_every_event_under_concurrent_publishers(self) -> None:
        bus = EventBus()
        received: dict[int, list[int]] = {handler_id: [] for handler_id in range(8)}
        lock = threading.Lock()

        def make_handler(handler_id: int) -> Callable[[int], None]:
            def handler(event: int) -> None:
                with lock:
                    received[handler_id].append(event)

            return handler

        for handler_id in received:
            bus.subscribe("t", make_handler(handler_id))

        def publish_all() -> None:
            for i in range(500):
                bus.publish("t", i)

        publishers = [threading.Thread(target=publish_all) for _ in range(4)]
        for t in publishers:
            t.start()
        for t in publishers:
            t.join()
        assert {handler_id: len(events) for handler_id, events in received.items()} == {
            handler_id: 2000 for handler_id in range(8)
        }

    def test_subscription_churn_during_publishing_stays_consistent(self) -> None:
        """Handlers come and go while events flow: no crash, no lost handler afterwards."""
        bus = EventBus()
        stop = threading.Event()
        hits: list[int] = []

        def handler(event: int) -> None:
            hits.append(event)

        def churn() -> None:
            while not stop.is_set():
                off = bus.subscribe("t", handler)
                off()

        churners = [threading.Thread(target=churn) for _ in range(3)]
        for t in churners:
            t.start()
        try:
            for i in range(2000):
                bus.publish("t", i)
        finally:
            stop.set()
            for t in churners:
                t.join()
        assert bus.handler_count("t") == 0
        # up to one live subscription per churner, so at most 3 deliveries per publish
        assert len(hits) <= 3 * 2000
