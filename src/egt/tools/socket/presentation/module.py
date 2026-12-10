"""Plugin entry point: wires the socket tool into the platform shell.

Each connection is independent: it owns its own :class:`NetApi` service, its
own ``socket-worker`` thread, its own :class:`SocketBridge` and its own
:class:`SocketPane`. Panes use ``PanePlacement.SPLIT`` so several sockets stay
on screen side by side; the pane's 新建连接 button asks the module for one
more. The module only talks to the services through the ``NetApi`` facade
protocol and to the shell through :class:`ToolHost` - never to infrastructure.

A no-argument ``SocketToolModule()`` is what the composition root registers:
services (and their worker threads) are built per connection, so merely
constructing the module opens nothing and starts no thread. Closing a pane
closes only that connection; a service the module created is also shut down,
while an injected one stays with its owner.
"""

from __future__ import annotations

import logging
from collections.abc import Callable
from dataclasses import dataclass

from egt.platform.domain.tools import ToolDescriptor
from egt.platform.presentation.api import PaneArea, PanePlacement, PaneSpec, ToolHost, ToolModule
from egt.tools.socket.application.dtos import NetMessage, NetSnapshot
from egt.tools.socket.application.facade import NetApi, Unsubscribe, build_default_api
from egt.tools.socket.presentation.bridge import SocketBridge
from egt.tools.socket.presentation.view import SocketPane

_LOGGER = logging.getLogger(__name__)

PANE_ID = "socket.main"
PANE_TITLE = "网络调试"


@dataclass(slots=True)
class _Connection:
    """One independent socket session: its service, bridge, pane and callbacks."""

    pane_id: str
    api: NetApi
    owns_api: bool
    bridge: SocketBridge
    pane: SocketPane
    unsubscribe_api: Unsubscribe


class SocketToolModule(ToolModule):
    """The network debugger tool: one independent connection per pane."""

    def __init__(
        self,
        api: NetApi | None = None,
        *,
        api_factory: Callable[[], NetApi] | None = None,
    ) -> None:
        if api is not None and api_factory is not None:
            raise ValueError("pass either api or api_factory, not both")
        self._injected_api = api
        self._api_factory = api_factory
        self._injected_used = False
        self._active = False
        self._host: ToolHost | None = None
        self._unsubscribe_pane_closed: Unsubscribe | None = None
        self._connections: dict[str, _Connection] = {}
        self._next_number = 1

    # ---- ToolModule -----------------------------------------------------------------

    @property
    def descriptor(self) -> ToolDescriptor:
        return ToolDescriptor(
            id="socket",
            name="网络调试",
            description="快速 TCP 客户端 / TCP 服务端 / UDP 收发调试；可同时开多个连接",
        )

    def activate(self, host: ToolHost) -> None:
        if self._active:
            self.deactivate()
        self._injected_used = False
        self._next_number = 1
        self._active = True
        self._host = host
        self._unsubscribe_pane_closed = host.on_pane_closed(self._on_pane_closed)
        try:
            self._open_connection(host)
        except Exception:
            # Whatever was started (bridge, subscription, pane) is taken down
            # again: a failed activation must not leave a timer on a listener.
            self.deactivate()
            raise

    def deactivate(self) -> None:
        if not self._active:
            return
        self._active = False
        if self._unsubscribe_pane_closed is not None:
            self._unsubscribe_pane_closed()
            self._unsubscribe_pane_closed = None
        for connection in list(self._connections.values()):
            self._close_connection(connection, remove_pane=True)
        self._host = None
        self._next_number = 1
        self._injected_used = False

    # ---- connections -----------------------------------------------------------------

    def _take_api(self) -> tuple[NetApi, bool]:
        """A fresh service per connection; ``owns_api`` says who shuts it down."""
        if self._api_factory is not None:
            return self._api_factory(), False
        if self._injected_api is not None:
            if self._injected_used:
                raise RuntimeError(
                    "注入的单个服务只能承载一个连接；多连接请改用 api_factory"
                )
            self._injected_used = True
            return self._injected_api, False
        return build_default_api(), True

    def _open_connection(self, host: ToolHost) -> None:
        number = self._next_number
        self._next_number += 1
        pane_id = PANE_ID if number == 1 else f"socket.session.{number}"
        title = PANE_TITLE if number == 1 else f"{PANE_TITLE} {number}"

        api, owns_api = self._take_api()
        bridge = SocketBridge()
        bridge.message_ready.connect(
            lambda message, pid=pane_id: self._on_message(pid, message)
        )
        bridge.snapshot_changed.connect(
            lambda snapshot, pid=pane_id: self._on_snapshot(pid, snapshot)
        )
        bridge.overflow_notice.connect(lambda dropped, pid=pane_id: self._on_overflow(pid, dropped))
        bridge.start()
        subscription: Unsubscribe | None = None
        pane: SocketPane | None = None
        try:
            subscription = api.subscribe(bridge)
            pane = SocketPane(api, on_new_connection=self._request_new_connection)
            host.add_pane(
                PaneSpec(
                    widget=pane,
                    title=title,
                    pane_id=pane_id,
                    # Serial sessions and the other socket connections share the
                    # editor columns: every connection stays visible.
                    area=PaneArea.RIGHT,
                    placement=PanePlacement.SPLIT,
                )
            )
            self._connections[pane_id] = _Connection(
                pane_id, api, owns_api, bridge, pane, subscription
            )
        except Exception:
            if subscription is not None:
                subscription()
            bridge.stop()
            bridge.deleteLater()
            if pane is not None:
                pane.deleteLater()
            self._discard_api(api, owns_api)
            raise

        try:
            pane.apply_snapshot(api.snapshot())
        except Exception as exc:  # noqa: BLE001 - a dead service must not break activation
            _LOGGER.exception("socket: initial snapshot failed")
            host.report_error("网络调试：读取当前状态失败", str(exc))

    def _request_new_connection(self) -> None:
        """The pane's 新建连接 button: add one more independent socket pane."""
        host = self._host
        if not self._active or host is None:
            return
        try:
            self._open_connection(host)
        except Exception as exc:  # noqa: BLE001 - this runs inside a Qt slot
            _LOGGER.exception("socket: opening another connection failed")
            host.report_error("新建网络连接失败", str(exc))
        else:
            host.show_status_message(f"已新建网络连接（共 {self.connection_count} 个）", 3000)

    def _close_connection(self, connection: _Connection, *, remove_pane: bool) -> None:
        """Tear one connection down without touching the others."""
        if self._connections.pop(connection.pane_id, None) is not connection:
            return
        try:
            connection.unsubscribe_api()
        except Exception:  # noqa: BLE001 - teardown must always finish
            _LOGGER.exception("socket: unsubscribing connection %s failed", connection.pane_id)
        connection.bridge.stop()
        connection.bridge.deleteLater()
        host = self._host
        if remove_pane and host is not None:
            try:
                host.remove_pane(connection.pane_id)
            except KeyError:
                pass  # the shell already removed it
            except Exception:  # noqa: BLE001 - teardown must always finish
                _LOGGER.exception("socket: removing pane %s failed", connection.pane_id)
        try:
            connection.api.disconnect()
        except Exception as exc:  # noqa: BLE001 - teardown must always finish
            _LOGGER.exception("socket: disconnect failed")
            if host is not None:
                host.report_error(f"断开网络连接失败：{exc}")
        if connection.owns_api:
            try:
                connection.api.shutdown()
            except Exception as exc:  # noqa: BLE001 - teardown must always finish
                _LOGGER.exception("socket: shutdown failed")
                if host is not None:
                    host.report_error(f"停止网络调试服务失败：{exc}")

    @staticmethod
    def _discard_api(api: NetApi, owns_api: bool) -> None:
        """Drop a service whose pane never made it onto screen."""
        try:
            api.disconnect()
        except Exception:  # noqa: BLE001 - a failed activation is already reported
            _LOGGER.exception("socket: disconnect of an abandoned connection failed")
        if owns_api:
            try:
                api.shutdown()
            except Exception:  # noqa: BLE001 - a failed activation is already reported
                _LOGGER.exception("socket: shutdown of an abandoned connection failed")

    # ---- pane lifecycle -------------------------------------------------------------

    def _on_pane_closed(self, pane_id: str) -> None:
        connection = self._connections.get(pane_id)
        if connection is None:
            return
        # The shell already removed the pane; close only this connection. When
        # it was the last one the activator calls deactivate() next.
        self._close_connection(connection, remove_pane=False)

    # ---- bridge dispatch (GUI thread) ----------------------------------------------

    def _forward(self, pane_id: str, name: str, payload: object) -> None:
        connection = self._connections.get(pane_id)
        if connection is None:
            return
        try:
            getattr(connection.pane, name)(payload)
        except Exception:  # noqa: BLE001 - this runs inside a Qt slot
            _LOGGER.exception("网络调试面板处理 %s 失败", name)

    def _on_message(self, pane_id: str, message: NetMessage) -> None:
        self._forward(pane_id, "apply_message", message)

    def _on_snapshot(self, pane_id: str, snapshot: NetSnapshot) -> None:
        self._forward(pane_id, "apply_snapshot", snapshot)

    def _on_overflow(self, pane_id: str, dropped: int) -> None:
        self._forward(pane_id, "show_overflow", dropped)

    # ---- introspection ---------------------------------------------------------------

    def _first_connection(self) -> _Connection | None:
        return next(iter(self._connections.values()), None)

    @property
    def pane(self) -> SocketPane | None:
        connection = self._first_connection()
        return connection.pane if connection is not None else None

    @property
    def bridge(self) -> SocketBridge | None:
        connection = self._first_connection()
        return connection.bridge if connection is not None else None

    @property
    def api(self) -> NetApi | None:
        connection = self._first_connection()
        return connection.api if connection is not None else None

    @property
    def connection_count(self) -> int:
        return len(self._connections)
