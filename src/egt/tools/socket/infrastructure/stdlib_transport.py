"""Standard-library socket adapter: the only place a socket is created.

One :class:`StdlibTransport` owns the sockets of one session:

* TCP client - one connected socket.
* TCP server - a listening socket plus at most one accepted client; when the
  client leaves, the listening socket stays open for the next one.
* UDP - one bound datagram socket; replies go to the peer that last sent a
  datagram (``sendto``), which is what a one-address debugger UI can express.

Every blocking call has a timeout so the worker thread can react to a
disconnect command promptly. Nothing here opens, binds or connects until
:meth:`open` is called by the worker, and the worker only calls it after the
user asked for it.
"""

from __future__ import annotations

import socket

from egt.tools.socket.application.ports import TransportError, TransportErrorKind
from egt.tools.socket.domain.endpoint import Endpoint
from egt.tools.socket.domain.mode import NetMode

_RECEIVE_BUFFER = 65_536
_CONNECT_TIMEOUT_S = 3.0
_SEND_TIMEOUT_S = 2.0

Address = tuple


def _format_address(address: tuple) -> str:
    """``host:port`` with IPv6 literals bracketed."""
    host = str(address[0])
    port = address[1]
    return f"[{host}]:{port}" if ":" in host else f"{host}:{port}"


def _bound_socket(host: str, port: int, sock_type: int, *, reuse_address: bool) -> socket.socket:
    """Bind the first address ``getaddrinfo`` yields for ``host`` (v4 or v6)."""
    try:
        infos = socket.getaddrinfo(host, port, type=sock_type, flags=socket.AI_PASSIVE)
    except OSError as exc:
        raise TransportError(TransportErrorKind.OPEN_FAILED, str(exc)) from exc
    last_error: OSError | None = None
    for family, type_, proto, _canonical, sockaddr in infos:
        candidate = socket.socket(family, type_, proto)
        try:
            if reuse_address:
                candidate.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
            candidate.bind(sockaddr)
        except OSError as exc:
            last_error = exc
            candidate.close()
            continue
        return candidate
    detail = str(last_error) if last_error is not None else "没有可用的地址"
    raise TransportError(TransportErrorKind.OPEN_FAILED, detail)


class StdlibTransport:
    """A :class:`~egt.tools.socket.application.ports.NetTransport` on ``socket``."""

    def __init__(self) -> None:
        self._mode: NetMode | None = None
        self._socket: socket.socket | None = None
        self._server: socket.socket | None = None
        self._client: socket.socket | None = None
        self._udp: socket.socket | None = None
        self._udp_peer: tuple | None = None
        self._peer_text: str | None = None
        self._closed = False

    # ---- open --------------------------------------------------------------------

    def open(self, mode: NetMode, endpoint: Endpoint) -> None:
        if self._closed:
            raise TransportError(TransportErrorKind.OPEN_FAILED, "transport is closed")
        self._mode = NetMode(mode)
        try:
            if self._mode is NetMode.TCP_CLIENT:
                self._open_client(endpoint)
            elif self._mode is NetMode.TCP_SERVER:
                self._open_server(endpoint)
            else:
                self._open_udp(endpoint)
        except TransportError:
            self.close()
            raise
        except OSError as exc:
            self.close()
            raise TransportError(TransportErrorKind.OPEN_FAILED, str(exc)) from exc

    def _open_client(self, endpoint: Endpoint) -> None:
        sock = socket.create_connection((endpoint.host, endpoint.port), timeout=_CONNECT_TIMEOUT_S)
        self._socket = sock
        try:
            self._peer_text = _format_address(sock.getpeername())
        except OSError:
            self._peer_text = str(endpoint)

    def _open_server(self, endpoint: Endpoint) -> None:
        server = _bound_socket(
            endpoint.host, endpoint.port, socket.SOCK_STREAM, reuse_address=True
        )
        try:
            server.listen(1)
        except OSError:
            server.close()
            raise
        self._server = server
        self._peer_text = None

    def _open_udp(self, endpoint: Endpoint) -> None:
        self._udp = _bound_socket(
            endpoint.host, endpoint.port, socket.SOCK_DGRAM, reuse_address=False
        )
        self._peer_text = None

    # ---- accept / receive ---------------------------------------------------------

    def accept(self, timeout_s: float) -> str | None:
        server = self._server
        if server is None:
            return None
        server.settimeout(max(timeout_s, 0.0))
        try:
            client, address = server.accept()
        except TimeoutError:
            return None
        except OSError as exc:
            raise TransportError(TransportErrorKind.ACCEPT_FAILED, str(exc)) from exc
        self._client = client
        self._peer_text = _format_address(address)
        return self._peer_text

    def receive(self, timeout_s: float) -> tuple[bytes, str | None] | None:
        if self._udp is not None:
            return self._receive_udp(timeout_s)
        sock = self._client if self._client is not None else self._socket
        if sock is None:
            return None
        sock.settimeout(max(timeout_s, 0.0))
        try:
            data = sock.recv(_RECEIVE_BUFFER)
        except TimeoutError:
            return None
        except OSError as exc:
            raise TransportError(TransportErrorKind.RECEIVE_FAILED, str(exc)) from exc
        if not data:
            if self._client is not None:
                self._drop_client()
            raise TransportError(TransportErrorKind.PEER_CLOSED, "peer closed the connection")
        return data, None

    def _receive_udp(self, timeout_s: float) -> tuple[bytes, str | None] | None:
        udp = self._udp
        if udp is None:
            return None
        udp.settimeout(max(timeout_s, 0.0))
        try:
            data, address = udp.recvfrom(_RECEIVE_BUFFER)
        except TimeoutError:
            return None
        except OSError as exc:
            raise TransportError(TransportErrorKind.RECEIVE_FAILED, str(exc)) from exc
        self._udp_peer = address
        self._peer_text = _format_address(address)
        return data, self._peer_text

    # ---- send ---------------------------------------------------------------------

    def send(self, data: bytes) -> int:
        if self._udp is not None:
            if self._udp_peer is None:
                raise TransportError(
                    TransportErrorKind.NOT_READY,
                    "还没有收到对端数据，UDP 无法确定发送地址",
                )
            self._udp.settimeout(_SEND_TIMEOUT_S)
            try:
                return self._udp.sendto(data, self._udp_peer)
            except TimeoutError as exc:
                raise TransportError(TransportErrorKind.SEND_FAILED, "发送超时") from exc
            except OSError as exc:
                raise TransportError(TransportErrorKind.SEND_FAILED, str(exc)) from exc
        sock = self._client if self._client is not None else self._socket
        if sock is None:
            raise TransportError(TransportErrorKind.NOT_READY, "没有可以发送的套接字")
        sock.settimeout(_SEND_TIMEOUT_S)
        try:
            sock.sendall(data)
        except TimeoutError as exc:
            raise TransportError(TransportErrorKind.SEND_FAILED, "发送超时") from exc
        except OSError as exc:
            raise TransportError(TransportErrorKind.SEND_FAILED, str(exc)) from exc
        return len(data)

    # ---- close / peer -------------------------------------------------------------

    @property
    def peer(self) -> str | None:
        return self._peer_text

    def _drop_client(self) -> None:
        client = self._client
        self._client = None
        if client is not None:
            try:
                client.close()
            except OSError:
                pass

    def close(self) -> None:
        self._closed = True
        self._drop_client()
        for attribute in ("_server", "_socket", "_udp"):
            sock = getattr(self, attribute)
            setattr(self, attribute, None)
            if sock is not None:
                try:
                    sock.close()
                except OSError:
                    pass
        self._udp_peer = None
