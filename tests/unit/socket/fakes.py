"""Test doubles for the socket application layer (no Qt, no sockets)."""

from __future__ import annotations

import queue
import threading

from egt.tools.socket.application.dtos import NetSnapshot
from egt.tools.socket.application.ports import NetTransport, TransportError, TransportErrorKind
from egt.tools.socket.domain.endpoint import Endpoint
from egt.tools.socket.domain.message import NetMessage
from egt.tools.socket.domain.mode import NetMode

TIMEOUT_S = 3.0


def wait_until(predicate, timeout_s: float = TIMEOUT_S) -> None:  # noqa: ANN001 - test helper
    """Poll ``predicate`` every 5 ms; fail loudly after ``timeout_s``."""
    import time

    deadline = time.monotonic() + timeout_s
    while time.monotonic() < deadline:
        if predicate():
            return
        time.sleep(0.005)
    raise AssertionError(f"condition not met within {timeout_s}s")


class FakeTransport:
    """A transport whose events the test feeds by hand."""

    def __init__(
        self,
        *,
        open_gate: threading.Event | None = None,
        open_error: Exception | None = None,
        send_error: Exception | None = None,
    ) -> None:
        self.open_gate = open_gate
        self.open_error = open_error
        self.send_error = send_error
        self.opens: list[tuple[NetMode, Endpoint]] = []
        self.sent: list[bytes] = []
        self.close_calls = 0
        self.receive_items: queue.Queue[object] = queue.Queue()
        self.accept_items: queue.Queue[object] = queue.Queue()
        self._peer: str | None = None
        self._mode: NetMode | None = None

    def open(self, mode: NetMode, endpoint: Endpoint) -> None:
        self._mode = mode
        self.opens.append((mode, endpoint))
        self._peer = str(endpoint) if mode is NetMode.TCP_CLIENT else None
        if self.open_gate is not None:
            self.open_gate.wait(TIMEOUT_S)
        if self.open_error is not None:
            raise self.open_error

    def accept(self, timeout_s: float) -> str | None:
        try:
            item = self.accept_items.get(timeout=max(timeout_s, 0.0))
        except queue.Empty:
            return None
        if isinstance(item, Exception):
            raise item
        self._peer = str(item)
        return self._peer

    def receive(self, timeout_s: float) -> tuple[bytes, str | None] | None:
        try:
            item = self.receive_items.get(timeout=max(timeout_s, 0.0))
        except queue.Empty:
            return None
        if isinstance(item, Exception):
            raise item
        data, peer = item  # type: ignore[misc]
        if peer is not None:
            self._peer = str(peer)
        return data, peer

    def send(self, data: bytes) -> int:
        if self.send_error is not None:
            raise self.send_error
        if self._mode is NetMode.UDP and self._peer is None:
            raise TransportError(
                TransportErrorKind.NOT_READY, "还没有收到对端数据，UDP 无法确定发送地址"
            )
        self.sent.append(bytes(data))
        return len(data)

    def close(self) -> None:
        self.close_calls += 1

    @property
    def peer(self) -> str | None:
        return self._peer


class FakeTransportFactory:
    """Hands out :class:`FakeTransport` instances and keeps them for inspection."""

    def __init__(
        self,
        *,
        open_gate: threading.Event | None = None,
        open_error: Exception | None = None,
        send_error: Exception | None = None,
    ) -> None:
        self.instances: list[FakeTransport] = []
        self.open_gate = open_gate
        self.open_error = open_error
        self.send_error = send_error

    def __call__(self) -> NetTransport:
        transport = FakeTransport(
            open_gate=self.open_gate, open_error=self.open_error, send_error=self.send_error
        )
        self.instances.append(transport)
        return transport

    @property
    def latest(self) -> FakeTransport:
        assert self.instances, "no transport was created"
        return self.instances[-1]


class Recorder:
    """A listener that records both event kinds (callbacks run on the worker)."""

    def __init__(self) -> None:
        self._lock = threading.Lock()
        self.messages: list[NetMessage] = []
        self.snapshots: list[NetSnapshot] = []

    def on_message(self, message: NetMessage) -> None:
        with self._lock:
            self.messages.append(message)

    def on_snapshot(self, snapshot: NetSnapshot) -> None:
        with self._lock:
            self.snapshots.append(snapshot)

    def message_list(self) -> list[NetMessage]:
        with self._lock:
            return list(self.messages)

    def snapshot_list(self) -> list[NetSnapshot]:
        with self._lock:
            return list(self.snapshots)

    def payloads(self, direction: str | None = None) -> list[bytes]:
        with self._lock:
            return [
                message.data
                for message in self.messages
                if direction is None or message.direction.value == direction
            ]

    def texts(self) -> list[str]:
        with self._lock:
            return [message.text for message in self.messages]

    def has_text(self, fragment: str) -> bool:
        return any(fragment in text for text in self.texts())
