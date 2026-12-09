"""Application facade implementation: synchronous checks, worker, shutdown.

``SocketService`` is what the composition of the tool hands to the display. It
validates arguments and preconditions on the caller's thread (raising a
Chinese :class:`~egt.shared.errors.EgtError`), posts at most a few commands to
the ``socket-worker`` and forwards the worker's events unchanged.

The tool never opens a socket on construction or activation: only ``connect``,
``listen`` and ``bind`` do, and the pane calls them from a button click.
"""

from __future__ import annotations

import logging
import threading

from egt.shared.clock import Clock
from egt.tools.socket.application import messages
from egt.tools.socket.application.dtos import Endpoint, NetSnapshot
from egt.tools.socket.application.facade import NetListener, Unsubscribe
from egt.tools.socket.application.ports import TransportFactory
from egt.tools.socket.application.runtime import SocketRuntime
from egt.tools.socket.domain.errors import EndpointError, LoopbackRequiredError, SocketToolError
from egt.tools.socket.domain.mode import NetMode

_LOG = logging.getLogger(__name__)


class SocketService:
    """Owns the worker runtime, the synchronous checks and the shutdown path."""

    def __init__(
        self,
        transport_factory: TransportFactory,
        *,
        clock: Clock | None = None,
        command_capacity: int = 32,
        poll_interval_s: float = 0.02,
    ) -> None:
        self._lock = threading.Lock()
        self._shut_down = False
        self._runtime = SocketRuntime(
            transport_factory,
            clock=clock,
            command_capacity=command_capacity,
            poll_interval_s=poll_interval_s,
        )

    # ---- opening / closing --------------------------------------------------------

    def connect(self, endpoint: Endpoint) -> None:
        """Dial ``endpoint`` with TCP; failures arrive asynchronously."""
        self._require_running()
        self._require_endpoint(endpoint)
        self._runtime.request_open(NetMode.TCP_CLIENT, endpoint)

    def listen(self, endpoint: Endpoint) -> None:
        """Listen for one TCP client at a time; loopback addresses only."""
        self._require_running()
        self._require_endpoint(endpoint)
        if not endpoint.is_loopback:
            raise LoopbackRequiredError(messages.listen_loopback_only(endpoint.host))
        self._runtime.request_open(NetMode.TCP_SERVER, endpoint)

    def bind(self, endpoint: Endpoint) -> None:
        """Bind a UDP endpoint; loopback addresses only."""
        self._require_running()
        self._require_endpoint(endpoint)
        if not endpoint.is_loopback:
            raise LoopbackRequiredError(messages.bind_loopback_only(endpoint.host))
        self._runtime.request_open(NetMode.UDP, endpoint)

    def disconnect(self) -> None:
        """Close the socket and return to IDLE. Idempotent."""
        self._require_running()
        self._runtime.request_disconnect()

    # ---- sending -------------------------------------------------------------------

    def send(self, data: bytes) -> None:
        """Queue a payload; raises unless connected and the queue has room."""
        self._require_running()
        if not isinstance(data, (bytes, bytearray, memoryview)):
            raise SocketToolError(messages.payload_not_bytes(data))
        payload = bytes(data)
        if not payload:
            raise SocketToolError(messages.empty_payload())
        self._runtime.request_send(payload)

    # ---- observation -----------------------------------------------------------------

    def snapshot(self) -> NetSnapshot:
        """The latest published snapshot (works after shutdown as well)."""
        return self._runtime.snapshot()

    def subscribe(self, listener: NetListener) -> Unsubscribe:
        """Deliver the worker's events to ``listener``; a no-op after shutdown."""
        unsubscribe = self._runtime.add_listener(listener)
        with self._lock:
            if not self._shut_down:
                return unsubscribe  # type: ignore[return-value]
        unsubscribe()  # shutdown won the race: it dropped every listener
        return lambda: None

    def shutdown(self, timeout_s: float = 3.0) -> None:
        """Stop the worker, close the socket and drop every listener. Idempotent."""
        with self._lock:
            first_call = not self._shut_down
            self._shut_down = True
        if not first_call:
            return
        ended = self._runtime.stop(timeout_s)
        self._runtime.drop_listeners()
        if not ended:
            _LOG.warning("socket: worker did not end within %.1f s", timeout_s)

    # ---- guards ----------------------------------------------------------------------

    def _require_running(self) -> None:
        with self._lock:
            if self._shut_down:
                raise RuntimeError(messages.service_closed())

    @staticmethod
    def _require_endpoint(endpoint: object) -> None:
        if not isinstance(endpoint, Endpoint):
            raise EndpointError(messages.endpoint_not_an_endpoint(endpoint))
