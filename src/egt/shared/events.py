"""In-process event bus (shared kernel).

The bus is how tools talk to each other without importing each other. It is
deliberately small:

* ``publish`` dispatches synchronously on the publisher's thread.
* Subscription changes may race with publishing.
* A failing handler is logged and isolated: other handlers and the publisher
  are unaffected.

Handlers must return quickly - a slow handler slows down its publisher. That is
why high-volume data streams (serial records) do NOT travel through this bus;
they use dedicated stream ports with their own bounded queues.
"""

from __future__ import annotations

import logging
import threading
from collections.abc import Callable
from typing import Any

Handler = Callable[[Any], None]
Unsubscribe = Callable[[], None]

_LOG = logging.getLogger(__name__)


class EventBus:
    """Topic-based publish/subscribe with string topics (exact match, no wildcards)."""

    def __init__(self) -> None:
        self._lock = threading.RLock()
        self._handlers: dict[str, list[Handler]] = {}

    def subscribe(self, topic: str, handler: Handler) -> Unsubscribe:
        """Register ``handler`` for ``topic``; returns a callable that removes it again."""
        if not topic:
            raise ValueError("topic must be a non-empty string")
        with self._lock:
            self._handlers.setdefault(topic, []).append(handler)

        def _unsubscribe() -> None:
            self.unsubscribe(topic, handler)

        return _unsubscribe

    def unsubscribe(self, topic: str, handler: Handler) -> bool:
        """Remove ``handler``; returns whether it was subscribed."""
        with self._lock:
            handlers = self._handlers.get(topic)
            if not handlers or handler not in handlers:
                return False
            handlers.remove(handler)
            if not handlers:
                del self._handlers[topic]
            return True

    def publish(self, topic: str, event: Any = None) -> int:
        """Call every handler of ``topic`` with ``event``.

        Returns the number of handlers that completed without raising.
        """
        with self._lock:
            handlers = list(self._handlers.get(topic, ()))
        delivered = 0
        for handler in handlers:
            try:
                handler(event)
            except Exception:  # noqa: BLE001 - one bad handler must not break the rest
                _LOG.exception("event handler for topic %r failed", topic)
            else:
                delivered += 1
        return delivered

    def topics(self) -> tuple[str, ...]:
        """Topics that currently have at least one handler."""
        with self._lock:
            return tuple(self._handlers)

    def handler_count(self, topic: str) -> int:
        with self._lock:
            return len(self._handlers.get(topic, ()))

    def clear(self) -> None:
        """Drop every subscription."""
        with self._lock:
            self._handlers.clear()
