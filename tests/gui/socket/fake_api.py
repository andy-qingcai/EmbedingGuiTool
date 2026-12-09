"""In-memory ``NetApi`` for GUI tests - no threads, no sockets.

Listeners are called synchronously on the *caller's* thread, like the real
service calls them from its worker; a test may therefore emit from a
``threading.Thread`` to exercise the bridge. The synchronous guards mirror
``SocketService`` exactly: an endpoint must be an ``Endpoint``, server/UDP
binds must be loopback, an active connection refuses a second open, and sends
need a connection and a non-empty byte payload. ``test_fake_parity.py`` drives
both and compares the exception classes.

Test knobs: ``auto_complete`` (leave the open in CONNECTING for a manual
``finish_open`` / ``fail_open``), per-request ``*_error`` exceptions, and
``emit`` / ``seed`` to push traffic or state.
"""

from __future__ import annotations

import threading

from egt.tools.socket.application import messages
from egt.tools.socket.application.dtos import (
    Direction,
    Endpoint,
    NetMessage,
    NetMode,
    NetSnapshot,
    NetState,
)
from egt.tools.socket.application.facade import NetListener, Unsubscribe
from egt.tools.socket.domain.errors import (
    AlreadyActiveError,
    EndpointError,
    LoopbackRequiredError,
    NotConnectedError,
    SocketToolError,
)

_FIXED_TS_NS = 1_700_000_000_123_000_000


class FakeNetApi:
    """``SocketService`` stand-in: the same requests and refusals, no worker."""

    def __init__(self, *, auto_complete: bool = True) -> None:
        self.auto_complete = auto_complete
        self.state = NetState.IDLE
        self.mode: NetMode | None = None
        self.endpoint: Endpoint | None = None
        self.peer: str | None = None
        self.error: str | None = None
        self.rx_bytes = 0
        self.tx_bytes = 0
        self.revision = 0
        self.requests: list[str] = []
        self.sent: list[bytes] = []
        self.shutdown_calls = 0
        self.connect_error: Exception | None = None
        self.listen_error: Exception | None = None
        self.bind_error: Exception | None = None
        self.send_error: Exception | None = None
        self.disconnect_error: Exception | None = None
        self.snapshot_error: Exception | None = None
        self._listeners: list[NetListener] = []
        self._lock = threading.RLock()
        self._shut_down = False

    # ---- test steering ------------------------------------------------------------

    def seed(
        self,
        *,
        state: NetState | None = None,
        mode: NetMode | None | object = ...,
        endpoint: Endpoint | None | object = ...,
        peer: str | None | object = ...,
        error: str | None | object = ...,
        rx_bytes: int | None = None,
        tx_bytes: int | None = None,
        publish: bool = True,
    ) -> NetSnapshot:
        with self._lock:
            if state is not None:
                self.state = state
            if mode is not ...:
                self.mode = mode  # type: ignore[assignment]
            if endpoint is not ...:
                self.endpoint = endpoint  # type: ignore[assignment]
            if peer is not ...:
                self.peer = peer  # type: ignore[assignment]
            if error is not ...:
                self.error = error  # type: ignore[assignment]
            if rx_bytes is not None:
                self.rx_bytes = rx_bytes
            if tx_bytes is not None:
                self.tx_bytes = tx_bytes
        if publish:
            return self._publish()
        return self.snapshot()

    def finish_open(self) -> NetSnapshot:
        """Complete the pending open as the worker would (CONNECTED / LISTENING)."""
        with self._lock:
            if self.state is not NetState.CONNECTING:
                return self.snapshot()
            if self.mode is NetMode.TCP_SERVER:
                self.state = NetState.LISTENING
                self.peer = None
                sentence = messages.listening(self.endpoint) if self.endpoint else "监听中"
            elif self.mode is NetMode.UDP:
                self.state = NetState.CONNECTED
                self.peer = None
                sentence = messages.bound(self.endpoint) if self.endpoint else "已绑定"
            else:
                self.state = NetState.CONNECTED
                self.peer = str(self.endpoint) if self.endpoint else None
                sentence = messages.connected(self.endpoint) if self.endpoint else "已连接"
            self.error = None
        self._emit_message(NetMessage.system(sentence, _FIXED_TS_NS))
        return self._publish()

    def fail_open(self, reason: str) -> NetSnapshot:
        """Complete the pending open with a failure (IDLE + error + SYS line)."""
        with self._lock:
            sentence = (
                messages.open_failed(self.mode, self.endpoint, reason)
                if self.mode is not None and self.endpoint is not None
                else reason
            )
            self.state = NetState.IDLE
            self.peer = None
            self.error = sentence
        self._emit_message(NetMessage.system(sentence, _FIXED_TS_NS))
        return self._publish()

    def emit(
        self,
        direction: Direction,
        data: bytes,
        *,
        timestamp_ns: int = _FIXED_TS_NS,
        peer: str | None = None,
    ) -> NetSnapshot:
        """Push one message (counters and snapshot follow, like the worker)."""
        message = NetMessage(direction, timestamp_ns, data)
        with self._lock:
            if direction is Direction.RX:
                self.rx_bytes += len(data)
            elif direction is Direction.TX:
                self.tx_bytes += len(data)
            if peer is not None:
                self.peer = peer
        self._emit_message(message)
        return self._publish()

    def emit_system(self, text: str) -> NetSnapshot:
        self._emit_message(NetMessage.system(text, _FIXED_TS_NS))
        return self._publish()

    # ---- NetApi -------------------------------------------------------------------

    def connect(self, endpoint: Endpoint) -> None:
        self._require_running()
        self.requests.append("connect")
        self._require_endpoint(endpoint)
        self._require_idle()
        if self.connect_error is not None:
            raise self.connect_error
        self._begin(NetMode.TCP_CLIENT, endpoint)

    def listen(self, endpoint: Endpoint) -> None:
        self._require_running()
        self.requests.append("listen")
        self._require_endpoint(endpoint)
        if not endpoint.is_loopback:
            raise LoopbackRequiredError(messages.listen_loopback_only(endpoint.host))
        self._require_idle()
        if self.listen_error is not None:
            raise self.listen_error
        self._begin(NetMode.TCP_SERVER, endpoint)

    def bind(self, endpoint: Endpoint) -> None:
        self._require_running()
        self.requests.append("bind")
        self._require_endpoint(endpoint)
        if not endpoint.is_loopback:
            raise LoopbackRequiredError(messages.bind_loopback_only(endpoint.host))
        self._require_idle()
        if self.bind_error is not None:
            raise self.bind_error
        self._begin(NetMode.UDP, endpoint)

    def disconnect(self) -> None:
        self._require_running()
        self.requests.append("disconnect")
        if self.disconnect_error is not None:
            raise self.disconnect_error
        with self._lock:
            if self.state is NetState.IDLE:
                return
            self.state = NetState.IDLE
            self.peer = None
            self.error = None
        self._emit_message(NetMessage.system(messages.disconnected(), _FIXED_TS_NS))
        self._publish()

    def send(self, data: bytes) -> None:
        self._require_running()
        self.requests.append("send")
        if not isinstance(data, (bytes, bytearray, memoryview)):
            raise SocketToolError(messages.payload_not_bytes(data))
        payload = bytes(data)
        if not payload:
            raise SocketToolError(messages.empty_payload())
        with self._lock:
            if self.state is not NetState.CONNECTED:
                raise NotConnectedError(messages.not_connected())
            if self.send_error is not None:
                raise self.send_error
            self.sent.append(payload)
            self.tx_bytes += len(payload)
        self._emit_message(NetMessage(Direction.TX, _FIXED_TS_NS, payload))
        self._publish()

    def snapshot(self) -> NetSnapshot:
        if self.snapshot_error is not None:
            raise self.snapshot_error
        with self._lock:
            return NetSnapshot(
                revision=self.revision,
                state=self.state,
                mode=self.mode,
                endpoint=self.endpoint,
                peer=self.peer,
                error=self.error,
                rx_bytes=self.rx_bytes,
                tx_bytes=self.tx_bytes,
            )

    def subscribe(self, listener: NetListener) -> Unsubscribe:
        with self._lock:
            self._listeners.append(listener)

        def _unsubscribe() -> None:
            with self._lock:
                try:
                    self._listeners.remove(listener)
                except ValueError:
                    pass

        if self._shut_down:
            _unsubscribe()
            return lambda: None
        return _unsubscribe

    def shutdown(self, timeout_s: float = 3.0) -> None:
        self.shutdown_calls += 1
        with self._lock:
            self._shut_down = True
            self.state = NetState.IDLE
            self._listeners.clear()

    # ---- helpers -------------------------------------------------------------------

    def listener_count(self) -> int:
        with self._lock:
            return len(self._listeners)

    def _begin(self, mode: NetMode, endpoint: Endpoint) -> None:
        with self._lock:
            self.mode = mode
            self.endpoint = endpoint
            self.state = NetState.CONNECTING
            self.peer = None
            self.error = None
            self.rx_bytes = 0
            self.tx_bytes = 0
        self._publish()
        if self.auto_complete:
            self.finish_open()

    def _require_running(self) -> None:
        if self._shut_down:
            raise RuntimeError(messages.service_closed())

    @staticmethod
    def _require_endpoint(endpoint: object) -> None:
        if not isinstance(endpoint, Endpoint):
            raise EndpointError(messages.endpoint_not_an_endpoint(endpoint))

    def _require_idle(self) -> None:
        with self._lock:
            if self.state is not NetState.IDLE:
                raise AlreadyActiveError(messages.already_active(self.mode, self.endpoint))

    def _emit_message(self, message: NetMessage) -> None:
        with self._lock:
            listeners = tuple(self._listeners)
        for listener in listeners:
            listener.on_message(message)

    def _publish(self) -> NetSnapshot:
        with self._lock:
            self.revision += 1
            snapshot = NetSnapshot(
                revision=self.revision,
                state=self.state,
                mode=self.mode,
                endpoint=self.endpoint,
                peer=self.peer,
                error=self.error,
                rx_bytes=self.rx_bytes,
                tx_bytes=self.tx_bytes,
            )
            listeners = tuple(self._listeners)
        for listener in listeners:
            listener.on_snapshot(snapshot)
        return snapshot
