"""Socket transport for the GDB Remote Serial Protocol (standard library only).

The tool opens a TCP connection to a **GDB Server the user already runs**; it
never claims the USB/J-Link probe itself. That is the whole point of going
through GDB: an IDE or another J-Link session may keep the device, and this
tool still reads the RTT control block and its buffers.

Only 127.0.0.1 / a host the user typed is ever connected to; nothing here
disconnects a probe or changes the target's run state.
"""

from __future__ import annotations

import socket

from egt.tools.rtt.domain.errors import RspConnectionError, RspTimeoutError, RttConnectionError


class SocketTransport:
    """One connected TCP socket, presenting the ``RspTransport`` protocol."""

    def __init__(self, sock: socket.socket) -> None:
        self._socket = sock
        self._closed = False

    @classmethod
    def connect(cls, host: str, port: int, *, timeout_s: float = 3.0) -> SocketTransport:
        """Connect to a GDB Server; a refusal is a Chinese, typed error."""
        try:
            sock = socket.create_connection((host, int(port)), timeout=timeout_s)
        except OSError as exc:
            raise RttConnectionError(f"连接 GDB Server {host}:{port} 失败：{exc}") from exc
        sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        return cls(sock)

    @property
    def closed(self) -> bool:
        return self._closed

    def write(self, data: bytes) -> None:
        if self._closed:
            raise RspConnectionError("GDB Server 连接已关闭")
        try:
            self._socket.sendall(data)
        except OSError as exc:
            raise RspConnectionError(f"写入 GDB Server 失败：{exc}") from exc

    def read(self, size: int, timeout_s: float) -> bytes:
        if self._closed:
            raise RspConnectionError("GDB Server 连接已关闭")
        try:
            self._socket.settimeout(max(timeout_s, 0.001))
            return self._socket.recv(size)
        except TimeoutError as exc:
            raise RspTimeoutError("等待 GDB Server 回复超时") from exc
        except OSError as exc:
            raise RspConnectionError(f"读取 GDB Server 失败：{exc}") from exc

    def close(self) -> None:
        if self._closed:
            return
        self._closed = True
        try:
            self._socket.close()
        except OSError:
            pass


__all__ = ["SocketTransport"]
