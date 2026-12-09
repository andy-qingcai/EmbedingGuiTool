"""Socket-tool bounded context: quick TCP client / server / UDP debugging.

Four layers, dependencies inward only::

    domain          pure Python: endpoint, mode, message, lifecycle state, errors
    application     use cases (NetApi), DTOs, ports, the socket-worker runtime
    infrastructure  stdlib ``socket`` transport
    presentation    PyQt6 pane, rendering and the worker -> GUI bridge

The worker owns the socket; the display only posts commands and listens. No
socket exists until the user presses 连接 / 开始监听 / 绑定. Server and UDP binds
are restricted to loopback by the application layer.
"""

from __future__ import annotations

from egt.tools.socket.application.facade import register_default_api_builder
from egt.tools.socket.application.service import SocketService
from egt.tools.socket.infrastructure.stdlib_transport import StdlibTransport


def _build_default_service() -> SocketService:
    """Compose the production service: one stdlib transport per user action."""
    return SocketService(StdlibTransport)


# The display layer may import only the facade, so the concrete composition
# registers here, in the context's package root (which Python imports before
# any submodule). A no-argument ``SocketToolModule`` finds it on activation.
register_default_api_builder(_build_default_service)
