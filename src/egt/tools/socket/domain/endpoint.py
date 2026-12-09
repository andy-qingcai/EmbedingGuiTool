"""The host/port value object shared by every mode."""

from __future__ import annotations

import ipaddress
from dataclasses import dataclass

from egt.tools.socket.domain.errors import EndpointError

_MIN_PORT = 1
_MAX_PORT = 65_535


@dataclass(frozen=True, slots=True)
class Endpoint:
    """A network endpoint (host name or IP literal, port).

    Validation is deliberately synchronous and strict: the value object is the
    last place a malformed address can be refused before a socket is touched.
    """

    host: str
    port: int

    def __post_init__(self) -> None:
        if not isinstance(self.host, str):
            raise EndpointError(f"地址必须是字符串，收到 {type(self.host).__name__}")
        host = self.host.strip()
        if not host:
            raise EndpointError("地址不能为空")
        if host != self.host or any(character.isspace() for character in host):
            raise EndpointError("地址不能包含空白字符")
        if isinstance(self.port, bool) or not isinstance(self.port, int):
            raise EndpointError(f"端口必须是整数，收到 {self.port!r}")
        if not _MIN_PORT <= self.port <= _MAX_PORT:
            raise EndpointError(f"端口必须在 {_MIN_PORT}–{_MAX_PORT} 之间，收到 {self.port}")

    @property
    def is_loopback(self) -> bool:
        """Whether the host is a loopback address (``127.0.0.0/8``, ``::1``, ``localhost``)."""
        host = self.host.lower()
        if host == "localhost" or host.endswith(".localhost"):
            return True
        try:
            return ipaddress.ip_address(host).is_loopback
        except ValueError:
            return False

    @property
    def is_ipv6_literal(self) -> bool:
        """Whether ``host`` is an IPv6 literal (affects display and socket family)."""
        try:
            return isinstance(ipaddress.ip_address(self.host), ipaddress.IPv6Address)
        except ValueError:
            return ":" in self.host

    def __str__(self) -> str:
        host = f"[{self.host}]" if self.is_ipv6_literal else self.host
        return f"{host}:{self.port}"
