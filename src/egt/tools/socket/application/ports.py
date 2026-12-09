"""Outbound port of the socket context: the transport the worker drives.

The application layer never imports a socket library: it validates, posts
commands and consumes events. Everything OS-specific lives behind this
protocol, in ``egt.tools.socket.infrastructure``.
"""

from __future__ import annotations

from collections.abc import Callable
from enum import Enum
from typing import Protocol, runtime_checkable

from egt.tools.socket.domain.endpoint import Endpoint
from egt.tools.socket.domain.errors import SocketToolError
from egt.tools.socket.domain.mode import NetMode


class TransportErrorKind(str, Enum):
    """Why a transport operation failed."""

    OPEN_FAILED = "open_failed"
    ACCEPT_FAILED = "accept_failed"
    RECEIVE_FAILED = "receive_failed"
    SEND_FAILED = "send_failed"
    PEER_CLOSED = "peer_closed"
    NOT_READY = "not_ready"


class TransportError(SocketToolError):
    """An adapter-level socket failure, wrapped so no OSError leaks inward."""

    def __init__(self, kind: TransportErrorKind, detail: str) -> None:
        super().__init__(detail)
        self.kind = kind

    @property
    def detail(self) -> str:
        """The adapter's own sentence (usually the OS error text)."""
        return str(self)


@runtime_checkable
class NetTransport(Protocol):
    """One socket, opened only when the user asked for it.

    Every method is called on the ``socket-worker`` thread except ``close``,
    which may also be called from there only during shutdown. Implementations
    never call back into the application layer; they return values or raise
    :class:`TransportError`.
    """

    def open(self, mode: NetMode, endpoint: Endpoint) -> None:
        """Create the socket: dial, listen, or bind, according to ``mode``."""

    def accept(self, timeout_s: float) -> str | None:
        """Wait at most ``timeout_s`` for a client; its address, or ``None`` on timeout."""

    def receive(self, timeout_s: float) -> tuple[bytes, str | None] | None:
        """Wait at most ``timeout_s``; ``(payload, peer)``, or ``None`` on timeout.

        Raises :class:`TransportError` with ``PEER_CLOSED`` when the stream ends
        (TCP), or ``RECEIVE_FAILED`` for any other failure.
        """

    def send(self, data: bytes) -> int:
        """Send ``data``; returns the number of bytes written (UDP: the datagram size)."""

    def close(self) -> None:
        """Close every socket this transport owns. Idempotent."""

    @property
    def peer(self) -> str | None:
        """The peer last accepted/received from (UDP reply target), if any."""


TransportFactory = Callable[[], NetTransport]
