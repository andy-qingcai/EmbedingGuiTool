"""The socket lifecycle state, as the display and the runtime both know it."""

from __future__ import annotations

from enum import Enum


class NetState(str, Enum):
    """Lifecycle of the one socket the tool owns.

    ``IDLE -> CONNECTING -> CONNECTED`` for a client or UDP bind;
    ``IDLE -> CONNECTING -> LISTENING -> CONNECTED -> LISTENING`` for a server.
    A failure returns to ``IDLE`` with the reason in the snapshot.
    """

    IDLE = "idle"
    CONNECTING = "connecting"
    LISTENING = "listening"
    CONNECTED = "connected"

    @property
    def label(self) -> str:
        """Short user-facing name (Chinese)."""
        return _LABELS[self]

    @property
    def is_active(self) -> bool:
        """Whether the tool currently owns a socket."""
        return self is not NetState.IDLE

    @property
    def can_send(self) -> bool:
        """Whether a payload can be handed to the socket in this state."""
        return self is NetState.CONNECTED


_LABELS = {
    NetState.IDLE: "未连接",
    NetState.CONNECTING: "连接中…",
    NetState.LISTENING: "监听中",
    NetState.CONNECTED: "已连接",
}
