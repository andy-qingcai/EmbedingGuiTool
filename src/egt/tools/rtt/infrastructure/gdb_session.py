"""RTT session over a GDB Server: memory in, memory out, one socket.

:class:`GdbRttSession` adapts :class:`~egt.tools.rtt.domain.gdb_rsp.GdbRspClient`
to the application's ``RttSessionPort``. A session is one TCP connection; the
RTT control block is located and parsed by the application/domain layers, not
here. No reconnection happens by itself - a dead socket raises and the worker
reports it.
"""

from __future__ import annotations

from egt.tools.rtt.domain.errors import RspTimeoutError, RttConnectionError
from egt.tools.rtt.domain.gdb_rsp import GdbRspClient
from egt.tools.rtt.infrastructure.gdb_transport import SocketTransport


class GdbRttSession:
    """One GDB Server connection; ``read_memory``/``write_memory`` are RSP requests."""

    def __init__(
        self,
        transport: SocketTransport,
        *,
        timeout_s: float = 2.0,
        chunk_size: int = 1024,
    ) -> None:
        self._transport = transport
        self._client = GdbRspClient(
            transport,
            timeout_s=timeout_s,
            chunk_size=chunk_size,
        )
        self._closed = False

    @classmethod
    def open(
        cls,
        host: str,
        port: int,
        *,
        connect_timeout_s: float = 3.0,
        timeout_s: float = 2.0,
        chunk_size: int = 1024,
    ) -> GdbRttSession:
        transport = SocketTransport.connect(host, port, timeout_s=connect_timeout_s)
        session = cls(transport, timeout_s=timeout_s, chunk_size=chunk_size)
        try:
            try:
                session._client.handshake()  # noqa: SLF001 - the session owns its client
            except RspTimeoutError:
                # A server that does not answer qSupported can still serve m/M;
                # the next request will prove otherwise and report it.
                pass
        except Exception:
            session.close()
            raise
        return session

    @property
    def closed(self) -> bool:
        return self._closed

    def read_memory(self, address: int, length: int) -> bytes:
        self._require_open()
        return self._client.read_memory(address, length)

    def write_memory(self, address: int, data: bytes) -> None:
        self._require_open()
        self._client.write_memory(address, data)

    def close(self) -> None:
        if self._closed:
            return
        self._closed = True
        self._transport.close()

    def _require_open(self) -> None:
        if self._closed:
            raise RttConnectionError("GDB Server 会话已关闭")


class GdbRttSessionFactory:
    """Production factory: a new socket per ``open``; no automatic reconnection."""

    def __init__(
        self,
        *,
        connect_timeout_s: float = 3.0,
        timeout_s: float = 2.0,
        chunk_size: int = 1024,
    ) -> None:
        self._connect_timeout_s = connect_timeout_s
        self._timeout_s = timeout_s
        self._chunk_size = chunk_size

    def open(self, host: str, port: int) -> GdbRttSession:
        return GdbRttSession.open(
            host,
            port,
            connect_timeout_s=self._connect_timeout_s,
            timeout_s=self._timeout_s,
            chunk_size=self._chunk_size,
        )


__all__ = ["GdbRttSession", "GdbRttSessionFactory"]
