"""Plugin entry point: wires the socket tool into the platform shell.

The module owns the :class:`SocketBridge` (one per activation), dispatches its
signals to the single :class:`SocketPane`, and registers the pane. It talks to
the worker only through the ``NetApi`` facade protocol and the
:class:`ToolHost` - never to infrastructure.

A no-argument ``SocketToolModule()`` is what the composition root registers:
the service (and its worker thread) is built on first activation, so merely
constructing the module opens nothing and starts no thread. ``deactivate``
closes the connection; a service this module created is also shut down, while
an injected one stays with its owner.
"""

from __future__ import annotations

import logging

from egt.platform.domain.tools import ToolDescriptor
from egt.platform.presentation.api import PaneArea, PanePlacement, PaneSpec, ToolHost, ToolModule
from egt.tools.socket.application.dtos import NetMessage, NetSnapshot
from egt.tools.socket.application.facade import NetApi, Unsubscribe, build_default_api
from egt.tools.socket.presentation.bridge import SocketBridge
from egt.tools.socket.presentation.view import SocketPane

_LOGGER = logging.getLogger(__name__)

PANE_ID = "socket.main"
PANE_TITLE = "网络调试"


class SocketToolModule(ToolModule):
    """The network debugger tool (one connection, one pane)."""

    def __init__(self, api: NetApi | None = None) -> None:
        self._api = api
        self._owns_api = False
        self._active = False
        self._host: ToolHost | None = None
        self._bridge: SocketBridge | None = None
        self._unsubscribe_api: Unsubscribe | None = None
        self._unsubscribe_pane_closed: Unsubscribe | None = None
        self._pane: SocketPane | None = None

    # ---- ToolModule -----------------------------------------------------------------

    @property
    def descriptor(self) -> ToolDescriptor:
        return ToolDescriptor(
            id="socket",
            name="网络调试",
            description="快速 TCP 客户端 / TCP 服务端 / UDP 收发调试",
        )

    def activate(self, host: ToolHost) -> None:
        if self._active:
            self.deactivate()
        api = self._api
        if api is None:
            api = build_default_api()
            self._api = api
            self._owns_api = True
        self._active = True
        self._host = host
        try:
            self._start(host, api)
        except Exception:
            # Whatever was started (bridge, subscription, pane) is taken down
            # again: a failed activation must not leave a timer on a listener.
            self.deactivate()
            raise

    def _start(self, host: ToolHost, api: NetApi) -> None:
        bridge = SocketBridge()
        bridge.message_ready.connect(self._on_message)
        bridge.snapshot_changed.connect(self._on_snapshot)
        bridge.overflow_notice.connect(self._on_overflow)
        bridge.start()
        self._bridge = bridge

        self._unsubscribe_api = api.subscribe(bridge)
        self._unsubscribe_pane_closed = host.on_pane_closed(self._on_pane_closed)

        pane = SocketPane(api)
        self._pane = pane
        host.add_pane(
            PaneSpec(
                widget=pane,
                title=PANE_TITLE,
                pane_id=PANE_ID,
                # A strip across the top, as a tab of whatever strip is there:
                # compact next to the serial/plot panes, and the layout is kept.
                area=PaneArea.TOP,
                placement=PanePlacement.TAB,
            )
        )
        try:
            pane.apply_snapshot(api.snapshot())
        except Exception as exc:  # noqa: BLE001 - a dead service must not break activation
            _LOGGER.exception("socket: initial snapshot failed")
            host.report_error("网络调试：读取当前状态失败", str(exc))

    def deactivate(self) -> None:
        if not self._active:
            return
        self._active = False
        if self._unsubscribe_api is not None:
            self._unsubscribe_api()
            self._unsubscribe_api = None
        if self._unsubscribe_pane_closed is not None:
            self._unsubscribe_pane_closed()
            self._unsubscribe_pane_closed = None
        if self._bridge is not None:
            self._bridge.stop()
            self._bridge.deleteLater()
            self._bridge = None
        if self._pane is not None:
            self._pane.deleteLater()
            self._pane = None
        self._close_service(self._host)
        self._host = None

    def _close_service(self, host: ToolHost | None) -> None:
        api = self._api
        if api is None:
            return
        try:
            api.disconnect()
        except Exception as exc:  # noqa: BLE001 - deactivate must always finish
            _LOGGER.exception("socket: disconnect on deactivation failed")
            if host is not None:
                host.report_error(f"断开网络连接失败：{exc}")
        if not self._owns_api:
            return
        try:
            api.shutdown()
        except Exception as exc:  # noqa: BLE001 - deactivate must always finish
            _LOGGER.exception("socket: shutdown on deactivation failed")
            if host is not None:
                host.report_error(f"停止网络调试服务失败：{exc}")
        finally:
            self._api = None
            self._owns_api = False

    # ---- pane lifecycle -------------------------------------------------------------

    def _on_pane_closed(self, pane_id: str) -> None:
        if pane_id != PANE_ID:
            return
        # the shell calls deactivate() now that the last pane is gone
        self._pane = None

    # ---- bridge dispatch (GUI thread) ----------------------------------------------

    def _forward(self, name: str, payload: object) -> None:
        pane = self._pane
        if pane is None:
            return
        try:
            getattr(pane, name)(payload)
        except Exception:  # noqa: BLE001 - this runs inside a Qt slot
            _LOGGER.exception("网络调试面板处理 %s 失败", name)

    def _on_message(self, message: NetMessage) -> None:
        self._forward("apply_message", message)

    def _on_snapshot(self, snapshot: NetSnapshot) -> None:
        self._forward("apply_snapshot", snapshot)

    def _on_overflow(self, dropped: int) -> None:
        self._forward("show_overflow", dropped)

    # ---- introspection ---------------------------------------------------------------

    @property
    def pane(self) -> SocketPane | None:
        return self._pane

    @property
    def bridge(self) -> SocketBridge | None:
        return self._bridge

    @property
    def api(self) -> NetApi | None:
        return self._api
