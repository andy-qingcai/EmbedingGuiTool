"""The ``socket-worker`` runtime: one thread owns the socket and its state.

Ownership model
---------------
The worker is the only place a transport is created, opened, polled, written
or closed. State, counters and the published snapshot are guarded by one
condition lock; other threads only post commands or read the snapshot.

No callback is ever made while the lock is held: a listener may call
``snapshot()`` or post another command, and holding the lock across the
callback would deadlock it. Idle means blocked on the condition; an active
socket is polled with a short timeout so a queued command is handled promptly.

The runtime never opens anything by itself. ``request_open`` posts a command
that came from a user action; until then the worker sleeps and no socket
exists.
"""

from __future__ import annotations

import logging
import threading
from collections import deque
from dataclasses import dataclass

from egt.shared.clock import Clock, SystemClock
from egt.tools.socket.application import messages
from egt.tools.socket.application.dtos import NetSnapshot
from egt.tools.socket.application.ports import (
    NetTransport,
    TransportError,
    TransportErrorKind,
    TransportFactory,
)
from egt.tools.socket.domain.endpoint import Endpoint
from egt.tools.socket.domain.errors import AlreadyActiveError, NotConnectedError, SocketToolError
from egt.tools.socket.domain.message import Direction, NetMessage
from egt.tools.socket.domain.mode import NetMode
from egt.tools.socket.domain.state import NetState

_LOG = logging.getLogger(__name__)

_STOP = object()


@dataclass(frozen=True, slots=True)
class _Open:
    mode: NetMode
    endpoint: Endpoint


@dataclass(frozen=True, slots=True)
class _Disconnect:
    pass


@dataclass(frozen=True, slots=True)
class _Send:
    data: bytes


class SocketRuntime:
    """The worker thread plus the state only it may mutate."""

    def __init__(
        self,
        transport_factory: TransportFactory,
        *,
        clock: Clock | None = None,
        command_capacity: int = 32,
        poll_interval_s: float = 0.02,
    ) -> None:
        if command_capacity < 1:
            raise ValueError(f"command_capacity must be >= 1, got {command_capacity!r}")
        if poll_interval_s <= 0:
            raise ValueError(f"poll_interval_s must be > 0, got {poll_interval_s!r}")
        self._transport_factory = transport_factory
        self._clock = clock if clock is not None else SystemClock()
        self._command_capacity = int(command_capacity)
        self._poll_interval_s = float(poll_interval_s)

        self._cond = threading.Condition(threading.Lock())
        self._pending: deque[object] = deque()
        self._listeners: list[object] = []
        self._stop = False

        # worker-owned (mutated under the lock so snapshot() stays consistent)
        self._transport: NetTransport | None = None
        self._state = NetState.IDLE
        self._mode: NetMode | None = None
        self._endpoint: Endpoint | None = None
        self._peer: str | None = None
        self._error: str | None = None
        self._rx_bytes = 0
        self._tx_bytes = 0
        self._revision = 0
        self._snapshot = NetSnapshot()

        self._thread = threading.Thread(target=self._run, name="socket-worker", daemon=True)
        self._thread.start()

    # ---- caller-thread surface ---------------------------------------------------

    def request_open(self, mode: NetMode, endpoint: Endpoint) -> None:
        """Reserve the lifecycle and queue one open. Raises while one is active."""
        with self._cond:
            if self._stop:
                raise RuntimeError(messages.service_closed())
            if self._state is not NetState.IDLE:
                raise AlreadyActiveError(messages.already_active(self._mode, self._endpoint))
            if len(self._pending) >= self._command_capacity:
                raise SocketToolError(messages.queue_full(self._command_capacity))
            self._state = NetState.CONNECTING
            self._mode = mode
            self._endpoint = endpoint
            self._peer = None
            self._error = None
            self._rx_bytes = 0
            self._tx_bytes = 0
            self._pending.append(_Open(mode, endpoint))
            self._cond.notify_all()

    def request_disconnect(self) -> None:
        """Queue a close; a no-op while idle."""
        with self._cond:
            if self._stop:
                raise RuntimeError(messages.service_closed())
            if self._state is NetState.IDLE:
                return
            if len(self._pending) >= self._command_capacity:
                raise SocketToolError(messages.queue_full(self._command_capacity))
            self._pending.append(_Disconnect())
            self._cond.notify_all()

    def request_send(self, data: bytes) -> None:
        """Queue a payload. Raises unless a connection is up and the queue has room."""
        payload = bytes(data)
        with self._cond:
            if self._stop:
                raise RuntimeError(messages.service_closed())
            if self._state is not NetState.CONNECTED:
                raise NotConnectedError(messages.not_connected())
            if not payload:
                raise SocketToolError(messages.empty_payload())
            if len(self._pending) >= self._command_capacity:
                raise SocketToolError(messages.queue_full(self._command_capacity))
            self._pending.append(_Send(payload))
            self._cond.notify_all()

    def snapshot(self) -> NetSnapshot:
        """The latest published snapshot (O(1))."""
        with self._cond:
            return self._snapshot

    def add_listener(self, listener: object) -> object:
        """Register ``listener``; returns its unsubscriber."""

        def _unsubscribe() -> None:
            with self._cond:
                try:
                    self._listeners.remove(listener)
                except ValueError:
                    pass

        with self._cond:
            self._listeners.append(listener)
        return _unsubscribe

    def drop_listeners(self) -> None:
        """Forget every listener (shutdown)."""
        with self._cond:
            self._listeners.clear()

    def stop(self, timeout_s: float) -> bool:
        """Ask the worker to exit and join it; True when it ended in time."""
        with self._cond:
            self._stop = True
            self._cond.notify_all()
        self._thread.join(max(timeout_s, 0.0))
        return not self._thread.is_alive()

    # ---- worker loop -------------------------------------------------------------

    def _run(self) -> None:
        try:
            while True:
                command = self._next_command()
                if command is _STOP:
                    break
                if command is None:
                    self._poll()
                else:
                    self._handle(command)
        finally:
            self._close_transport()
            with self._cond:
                self._state = NetState.IDLE
                self._peer = None
            # Last honest snapshot (the socket is closed); the service drops the
            # listeners right after the join.
            self._publish()

    def _next_command(self) -> object | None:
        with self._cond:
            while True:
                if self._stop:
                    return _STOP
                if self._pending:
                    return self._pending.popleft()
                if self._state is NetState.IDLE:
                    self._cond.wait()
                    continue
                return None

    def _handle(self, command: object) -> None:
        if isinstance(command, _Open):
            self._handle_open(command)
        elif isinstance(command, _Disconnect):
            self._handle_disconnect()
        elif isinstance(command, _Send):
            self._handle_send(command.data)

    def _handle_open(self, command: _Open) -> None:
        # Publish CONNECTING before a dial that may block for the connect
        # timeout: the badge must say "connecting", not keep the old state.
        self._publish()
        transport: NetTransport | None = None
        try:
            transport = self._transport_factory()
            transport.open(command.mode, command.endpoint)
        except TransportError as exc:
            self._discard(transport)
            self._fail_open(
                messages.open_failed(command.mode, command.endpoint, exc.detail)
            )
            return
        except Exception as exc:  # noqa: BLE001 - an adapter defect must not kill the worker
            _LOG.exception("socket: transport open raised unexpectedly")
            self._discard(transport)
            self._fail_open(messages.open_failed(command.mode, command.endpoint, str(exc)))
            return
        with self._cond:
            self._transport = transport
            self._state = NetState.LISTENING if command.mode.is_server else NetState.CONNECTED
            self._peer = None if command.mode.is_server else str(command.endpoint)
            self._error = None
        if command.mode is NetMode.TCP_CLIENT:
            sentence = messages.connected(command.endpoint)
        elif command.mode is NetMode.TCP_SERVER:
            sentence = messages.listening(command.endpoint)
        else:
            sentence = messages.bound(command.endpoint)
        self._publish(self._notice(sentence))

    def _handle_send(self, data: bytes) -> None:
        with self._cond:
            transport = self._transport
            connected = self._state is NetState.CONNECTED
        if transport is None or not connected:
            return  # the connection went away between the request and this command
        try:
            sent = transport.send(data)
        except TransportError as exc:
            self._fail_connection(messages.send_failed(exc.detail))
            return
        except Exception as exc:  # noqa: BLE001 - an adapter defect must not kill the worker
            _LOG.exception("socket: transport send raised unexpectedly")
            self._fail_connection(messages.send_failed(str(exc)))
            return
        written = max(0, min(int(sent), len(data)))
        payload = data[:written] if written < len(data) else data
        with self._cond:
            self._tx_bytes += written
        self._publish(NetMessage(Direction.TX, self._clock.now_ns(), payload))

    def _handle_disconnect(self) -> None:
        with self._cond:
            was_active = self._state is not NetState.IDLE
        self._close_transport()
        if not was_active:
            return
        with self._cond:
            self._state = NetState.IDLE
            self._peer = None
            self._error = None
        self._publish(self._notice(messages.disconnected()))

    def _poll(self) -> None:
        with self._cond:
            state = self._state
            transport = self._transport
        if transport is None:
            return
        if state is NetState.LISTENING:
            self._poll_accept(transport)
        elif state is NetState.CONNECTED:
            self._poll_receive(transport)

    def _poll_accept(self, transport: NetTransport) -> None:
        try:
            peer = transport.accept(self._poll_interval_s)
        except TransportError as exc:
            self._fail_connection(messages.accept_failed(exc.detail))
            return
        except Exception as exc:  # noqa: BLE001 - an adapter defect must not kill the worker
            _LOG.exception("socket: transport accept raised unexpectedly")
            self._fail_connection(messages.accept_failed(str(exc)))
            return
        if peer is None:
            return
        with self._cond:
            self._state = NetState.CONNECTED
            self._peer = peer
            self._error = None
        self._publish(self._notice(messages.peer_connected(peer)))

    def _poll_receive(self, transport: NetTransport) -> None:
        try:
            result = transport.receive(self._poll_interval_s)
        except TransportError as exc:
            if exc.kind is TransportErrorKind.PEER_CLOSED:
                self._peer_closed()
            else:
                self._fail_connection(messages.receive_failed(exc.detail))
            return
        except Exception as exc:  # noqa: BLE001 - an adapter defect must not kill the worker
            _LOG.exception("socket: transport receive raised unexpectedly")
            self._fail_connection(messages.receive_failed(str(exc)))
            return
        if result is None:
            return
        data, peer = result
        with self._cond:
            self._rx_bytes += len(data)
            if peer is not None:
                self._peer = peer
        self._publish(NetMessage(Direction.RX, self._clock.now_ns(), data))

    def _peer_closed(self) -> None:
        with self._cond:
            mode = self._mode
            peer = self._peer
        if mode is NetMode.TCP_SERVER:
            # The accepted client's socket died; the listening socket lives on.
            with self._cond:
                self._state = NetState.LISTENING
                self._peer = None
            self._publish(self._notice(messages.peer_left(peer or "客户端")))
            return
        self._close_transport()
        with self._cond:
            self._state = NetState.IDLE
            self._peer = None
            self._error = None
        self._publish(self._notice(messages.closed_by_peer(peer or "对端")))

    def _fail_open(self, sentence: str) -> None:
        with self._cond:
            self._state = NetState.IDLE
            self._peer = None
            self._error = sentence
        self._publish(self._notice(sentence))

    def _fail_connection(self, sentence: str) -> None:
        self._close_transport()
        with self._cond:
            self._state = NetState.IDLE
            self._peer = None
            self._error = sentence
        self._publish(self._notice(sentence))

    def _close_transport(self) -> None:
        with self._cond:
            transport = self._transport
            self._transport = None
        if transport is None:
            return
        try:
            transport.close()
        except Exception:  # noqa: BLE001 - closing must always finish
            _LOG.exception("socket: closing the transport failed")

    def _discard(self, transport: NetTransport | None) -> None:
        if transport is None:
            return
        try:
            transport.close()
        except Exception:  # noqa: BLE001 - a half-open transport is still discarded
            _LOG.exception("socket: closing a half-open transport failed")

    # ---- publishing (worker thread) ---------------------------------------------

    def _notice(self, text: str) -> NetMessage:
        return NetMessage.system(text, self._clock.now_ns())

    def _publish(self, message: NetMessage | None = None) -> None:
        """Bump the revision, then deliver outside the lock (message, then snapshot)."""
        with self._cond:
            self._revision += 1
            snapshot = NetSnapshot(
                revision=self._revision,
                state=self._state,
                mode=self._mode,
                endpoint=self._endpoint,
                peer=self._peer,
                error=self._error,
                rx_bytes=self._rx_bytes,
                tx_bytes=self._tx_bytes,
            )
            self._snapshot = snapshot
            listeners = tuple(self._listeners)
        if message is not None:
            for listener in listeners:
                try:
                    listener.on_message(message)  # type: ignore[attr-defined]
                except Exception:  # noqa: BLE001 - one bad listener must not stop the worker
                    _LOG.exception("socket: listener on_message failed")
        for listener in listeners:
            try:
                listener.on_snapshot(snapshot)  # type: ignore[attr-defined]
            except Exception:  # noqa: BLE001 - one bad listener must not stop the worker
                _LOG.exception("socket: listener on_snapshot failed")
