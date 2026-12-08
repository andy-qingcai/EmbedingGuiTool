"""ToolHostAdapter: the concrete :class:`egt.platform.presentation.api.ToolHost`.

One adapter per active tool. It is the only object a tool holds on the shell:
the shell stays tool-agnostic and the tool stays shell-agnostic. All methods
are GUI-thread only (the pane operations drive QDockWidget state).
"""

from __future__ import annotations

import logging
from pathlib import Path
from typing import Any, Protocol

from egt.platform.application.settings import SettingsService
from egt.platform.presentation.api import (
    PaneClosedCallback,
    PaneHandle,
    PaneSpec,
    Unsubscribe,
)
from egt.shared.events import EventBus

_LOG = logging.getLogger(__name__)


class _ShellHooks(Protocol):
    """What the adapter needs from the main window (structural, for typing only)."""

    def install_pane(self, tool_id: str, spec: PaneSpec) -> PaneHandle: ...
    def uninstall_pane(self, pane_id: str) -> None: ...
    def pane_exists(self, pane_id: str) -> bool: ...
    def pane_owner(self, pane_id: str) -> str | None: ...
    def focus_pane(self, pane_id: str) -> bool: ...
    def show_status_message(self, message: str, timeout_ms: int = 0) -> None: ...
    def report_error(self, message: str, detail: str = "") -> None: ...


class ToolHostAdapter:
    """Per-activation service bundle handed to ``ToolModule.activate``."""

    def __init__(
        self,
        tool_id: str,
        shell: _ShellHooks,
        settings: SettingsService,
        event_bus: EventBus,
        workspace_dir: Path,
        services: dict[str, Any] | None = None,
    ) -> None:
        self._tool_id = tool_id
        self._shell = shell
        self._settings = settings
        self._event_bus = event_bus
        self._workspace_dir = workspace_dir
        self._services: dict[str, Any] = dict(services or {})
        self._pane_closed_callbacks: list[PaneClosedCallback] = []

    # -- panes --------------------------------------------------------------

    @property
    def tool_id(self) -> str:
        return self._tool_id

    def add_pane(self, spec: PaneSpec) -> PaneHandle:
        """Dock ``spec.widget``; a duplicate ``pane_id`` raises :class:`ValueError`."""
        if self._shell.pane_exists(spec.pane_id):
            raise ValueError(f"pane_id {spec.pane_id!r} already exists")
        return self._shell.install_pane(self._tool_id, spec)

    def remove_pane(self, pane_id: str) -> None:
        """Close and destroy a pane owned by this tool; anything else raises KeyError."""
        if self._shell.pane_owner(pane_id) != self._tool_id:
            raise KeyError(pane_id)
        self._shell.uninstall_pane(pane_id)

    def focus_pane(self, pane_id: str) -> bool:
        """Show, raise and activate the pane; returns whether it exists."""
        if not self.has_pane(pane_id):
            return False
        return self._shell.focus_pane(pane_id)

    def has_pane(self, pane_id: str) -> bool:
        """Whether ``pane_id`` is a live pane owned by this tool."""
        return self._shell.pane_owner(pane_id) == self._tool_id

    def on_pane_closed(self, callback: PaneClosedCallback) -> Unsubscribe:
        """Subscribe to pane-close events for this tool's panes; returns the unsubscriber."""
        self._pane_closed_callbacks.append(callback)

        def _unsubscribe() -> None:
            try:
                self._pane_closed_callbacks.remove(callback)
            except ValueError:  # pragma: no cover - double unsubscribe is harmless
                pass

        return _unsubscribe

    def notify_pane_closed(self, pane_id: str) -> None:
        """Internal: the shell reports that one of this tool's panes was closed."""
        for callback in list(self._pane_closed_callbacks):
            try:
                callback(pane_id)
            except Exception:  # noqa: BLE001 - tool callbacks are zero-trust
                _LOG.exception("on_pane_closed callback of tool %r failed", self._tool_id)

    # -- shell services -----------------------------------------------------

    def show_status_message(self, message: str, timeout_ms: int = 0) -> None:
        self._shell.show_status_message(message, timeout_ms)

    def report_error(self, message: str, detail: str = "") -> None:
        self._shell.report_error(message, detail)

    @property
    def settings(self) -> SettingsService:
        return self._settings

    @property
    def event_bus(self) -> EventBus:
        return self._event_bus

    @property
    def workspace_dir(self) -> Path:
        return self._workspace_dir

    def get_service(self, key: str) -> Any | None:
        """Look up a service published by another context (``None`` when absent)."""
        return self._services.get(key)
