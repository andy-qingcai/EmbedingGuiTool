"""The transport mode the tool is running in."""

from __future__ import annotations

from enum import Enum


class NetMode(str, Enum):
    """What kind of socket the tool owns.

    ``TCP_CLIENT`` dials a remote endpoint; ``TCP_SERVER`` listens on a local
    one and accepts one client at a time; ``UDP`` binds a local datagram
    endpoint and replies to the last peer that sent something.
    """

    TCP_CLIENT = "tcp_client"
    TCP_SERVER = "tcp_server"
    UDP = "udp"

    @property
    def label(self) -> str:
        """Short user-facing name (Chinese)."""
        return _LABELS[self]

    @property
    def is_server(self) -> bool:
        """Whether this mode listens/accepts instead of dialing."""
        return self is NetMode.TCP_SERVER

    @property
    def binds(self) -> bool:
        """Whether the local endpoint is bound (server and UDP do; a client dials)."""
        return self is not NetMode.TCP_CLIENT

    @property
    def action_label(self) -> str:
        """Text of the pane's primary action button in this mode."""
        return _ACTION_LABELS[self]


_LABELS = {
    NetMode.TCP_CLIENT: "TCP 客户端",
    NetMode.TCP_SERVER: "TCP 服务端",
    NetMode.UDP: "UDP",
}
_ACTION_LABELS = {
    NetMode.TCP_CLIENT: "连接",
    NetMode.TCP_SERVER: "开始监听",
    NetMode.UDP: "绑定",
}
