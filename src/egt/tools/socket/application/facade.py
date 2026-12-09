"""The one application-layer facade the socket display may talk to.

Widgets depend on :class:`NetApi` (a protocol) and receive an implementation by
injection - in production ``SocketService``, in GUI tests a fake. The display
never touches threads or sockets; the service never touches Qt.

Threading contract
------------------
* One ``socket-worker`` thread owns the socket, its state machine and the
  counters. The GUI thread only posts commands through a bounded queue.
* ``connect`` / ``listen`` / ``bind`` / ``send`` validate synchronously (and
  raise), then the work happens on the worker. The outcome - success, a peer
  arriving or leaving, an asynchronous failure - arrives through the listener
  and the snapshot.
* Every listener callback runs on the **socket worker thread**. Callbacks must
  return quickly and must not touch widgets; the display bridges them with a
  queued Qt timer.
* ``snapshot`` / ``subscribe`` are safe from any thread; ``shutdown`` stops the
  worker and is idempotent. The service is not restartable afterwards.

Nothing in this module opens a socket on its own: every open is the direct
result of one of the use cases above, called from a user action.
"""

from __future__ import annotations

from collections.abc import Callable
from typing import Protocol, runtime_checkable

from egt.tools.socket.application.dtos import Endpoint, NetMessage, NetSnapshot

#: Key under which a composition root may publish the socket api in ToolHost.get_service.
SERVICE_KEY = "egt.socket.api"

Unsubscribe = Callable[[], None]


class NetListener(Protocol):
    """Observer of the socket session. All methods are called on the worker thread."""

    def on_message(self, message: NetMessage) -> None:
        """One RX, TX or SYS line, in stream order."""

    def on_snapshot(self, snapshot: NetSnapshot) -> None:
        """State, endpoint, counters or the last error changed."""


@runtime_checkable
class NetApi(Protocol):
    """Use cases of the socket context, as seen by the display."""

    def connect(self, endpoint: Endpoint) -> None:
        """Dial ``endpoint`` with TCP. Raises for a bad endpoint or when one is active.

        A refusal or timeout arrives asynchronously through ``snapshot().error``
        (and a SYS message); the state returns to IDLE.
        """

    def listen(self, endpoint: Endpoint) -> None:
        """Listen for TCP clients on ``endpoint``.

        Only loopback hosts are accepted (``LoopbackRequiredError`` otherwise):
        this tool is a debugger, not a service exposed to the network. One
        client at a time; when it leaves, listening continues.
        """

    def bind(self, endpoint: Endpoint) -> None:
        """Bind a UDP endpoint; replies go to the peer that last sent a datagram.

        Only loopback hosts are accepted, for the same reason as ``listen``.
        """

    def disconnect(self) -> None:
        """Close the socket and return to IDLE. Idempotent."""

    def send(self, data: bytes) -> None:
        """Queue ``data`` for the socket.

        Raises synchronously when nothing is connected or the payload is empty;
        an actual send failure arrives through the listener.
        """

    def snapshot(self) -> NetSnapshot: ...

    def subscribe(self, listener: NetListener) -> Unsubscribe: ...

    def shutdown(self, timeout_s: float = 3.0) -> None:
        """Stop the worker, close the socket and drop every listener. Idempotent."""


# ---- default construction hook ------------------------------------------------------

#: A builder the tool's own package registers at import time. The display layer
#: may only import this facade, so the composition of the concrete service and
#: its stdlib transport happens in ``egt.tools.socket.__init__`` (the context's
#: own package root) rather than in a widget module.
DefaultApiBuilder = Callable[[], NetApi]
_default_builder: DefaultApiBuilder | None = None


def register_default_api_builder(builder: DefaultApiBuilder) -> None:
    """Register how a no-argument :class:`SocketToolModule` builds its service."""
    global _default_builder
    _default_builder = builder


def build_default_api() -> NetApi:
    """Build the production service (one worker thread, no socket until a command)."""
    if _default_builder is None:  # pragma: no cover - the package root registers it
        raise RuntimeError("网络调试默认服务尚未注册")
    return _default_builder()
