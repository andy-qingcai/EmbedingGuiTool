"""Test double for the platform ``ToolHost`` protocol.

Exists so plugins can be exercised without the real workbench shell (built
separately). Records every pane add/remove and every status/error message so
tests assert on interactions; :meth:`FakeToolHost.close_pane` simulates the
user closing a pane. Deliberately minimal: services this suite never uses
(settings, event bus, cross-tool services) return ``None``.
"""

from __future__ import annotations

import tempfile
from collections.abc import Callable
from pathlib import Path
from typing import Any

from egt.platform.presentation.api import PaneClosedCallback, PaneSpec


class FakePane:
    """In-memory :class:`~egt.platform.presentation.api.PaneHandle`."""

    def __init__(self, pane_id: str) -> None:
        self._pane_id = pane_id
        self.closed = False

    @property
    def pane_id(self) -> str:
        return self._pane_id

    def close(self) -> None:
        self.closed = True


class FakeToolHost:
    """Minimal ToolHost stand-in with interaction recording."""

    def __init__(self, tool_id: str = "crc") -> None:
        self._tool_id = tool_id
        self.specs: dict[str, PaneSpec] = {}
        self.panes: dict[str, FakePane] = {}
        self.added: list[str] = []
        self.removed: list[str] = []
        self.status_messages: list[str] = []
        self.errors: list[str] = []
        self._pane_closed_callbacks: list[PaneClosedCallback] = []

    # -- ToolHost protocol members ----------------------------------------
    @property
    def tool_id(self) -> str:
        return self._tool_id

    def add_pane(self, spec: PaneSpec) -> FakePane:
        if spec.pane_id in self.panes:
            raise ValueError(f"duplicate pane_id {spec.pane_id!r}")
        pane = FakePane(spec.pane_id)
        self.specs[spec.pane_id] = spec
        self.panes[spec.pane_id] = pane
        self.added.append(spec.pane_id)
        return pane

    def remove_pane(self, pane_id: str) -> None:
        if pane_id not in self.panes:
            raise KeyError(pane_id)
        self._close(pane_id)

    def focus_pane(self, pane_id: str) -> bool:
        return pane_id in self.panes

    def has_pane(self, pane_id: str) -> bool:
        return pane_id in self.panes

    def on_pane_closed(self, callback: PaneClosedCallback) -> Callable[[], None]:
        self._pane_closed_callbacks.append(callback)
        return lambda: self._pane_closed_callbacks.remove(callback)

    def show_status_message(self, message: str, timeout_ms: int = 0) -> None:
        self.status_messages.append(message)

    def report_error(self, message: str, detail: str = "") -> None:
        self.errors.append(message)

    @property
    def settings(self) -> Any:
        return None

    @property
    def event_bus(self) -> Any:
        return None

    @property
    def workspace_dir(self) -> Path:
        return Path(tempfile.gettempdir()) / "egt-fake-workspace"

    def get_service(self, key: str) -> Any | None:
        return None

    # -- test helpers -------------------------------------------------------
    def close_pane(self, pane_id: str) -> None:
        """Simulate the user closing a pane; fires ``on_pane_closed`` callbacks."""
        self._close(pane_id)

    def _close(self, pane_id: str) -> None:
        pane = self.panes.pop(pane_id)
        pane.closed = True
        self.removed.append(pane_id)
        for callback in list(self._pane_closed_callbacks):
            callback(pane_id)
