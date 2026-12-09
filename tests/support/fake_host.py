"""In-memory ``ToolHost`` for GUI tests of tools: records what the module did.

The one shared implementation; each tool's test package exposes it under its
own name and tool id (``tests/gui/<tool>/fake_host.py``).

``remove_pane`` fires the pane-closed callbacks (like the real shell);
``fire_pane_closed`` simulates the *user* closing a pane without removing it,
so tests can drive the module's pane-closed path deterministically.
"""

from __future__ import annotations

import tempfile
from dataclasses import dataclass, field
from pathlib import Path

from egt.platform.application.settings import SettingsService
from egt.platform.presentation.api import PaneClosedCallback, PaneSpec, Unsubscribe
from egt.shared.events import EventBus


class FakePaneHandle:
    """What ``add_pane`` hands back."""

    def __init__(self, pane_id: str) -> None:
        self._pane_id = pane_id
        self.closed = False

    @property
    def pane_id(self) -> str:
        return self._pane_id

    def close(self) -> None:
        self.closed = True


@dataclass
class FakeToolHost:
    """ToolHost protocol implementation with recording lists for assertions."""

    tool_id_value: str = "tool"

    panes: dict[str, PaneSpec] = field(default_factory=dict)
    added: list[PaneSpec] = field(default_factory=list)
    removed: list[str] = field(default_factory=list)
    focused: list[str] = field(default_factory=list)
    errors: list[tuple[str, str]] = field(default_factory=list)
    status_messages: list[str] = field(default_factory=list)
    _closed_callbacks: list[PaneClosedCallback] = field(default_factory=list)
    _settings: SettingsService = field(default_factory=SettingsService)
    _event_bus: EventBus = field(default_factory=EventBus)
    _workspace: Path = field(default_factory=lambda: Path(tempfile.mkdtemp(prefix="egt-test-")))

    @property
    def tool_id(self) -> str:
        return self.tool_id_value

    @property
    def settings(self) -> SettingsService:
        return self._settings

    @property
    def event_bus(self) -> EventBus:
        return self._event_bus

    @property
    def workspace_dir(self) -> Path:
        return self._workspace

    # ---- panes ------------------------------------------------------------------

    def add_pane(self, spec: PaneSpec) -> FakePaneHandle:
        if spec.pane_id in self.panes:
            raise ValueError(f"duplicate pane_id: {spec.pane_id}")
        self.panes[spec.pane_id] = spec
        self.added.append(spec)
        return FakePaneHandle(spec.pane_id)

    def remove_pane(self, pane_id: str) -> None:
        if pane_id not in self.panes:
            raise KeyError(pane_id)
        del self.panes[pane_id]
        self.removed.append(pane_id)
        self.fire_pane_closed(pane_id)

    def focus_pane(self, pane_id: str) -> bool:
        self.focused.append(pane_id)
        return pane_id in self.panes

    def has_pane(self, pane_id: str) -> bool:
        return pane_id in self.panes

    def on_pane_closed(self, callback: PaneClosedCallback) -> Unsubscribe:
        self._closed_callbacks.append(callback)

        def _unsubscribe() -> None:
            if callback in self._closed_callbacks:
                self._closed_callbacks.remove(callback)

        return _unsubscribe

    def fire_pane_closed(self, pane_id: str) -> None:
        """Simulate the user closing ``pane_id`` (callbacks run, pane stays recorded)."""
        for callback in list(self._closed_callbacks):
            callback(pane_id)

    # ---- messages -----------------------------------------------------------------

    def show_status_message(self, message: str, timeout_ms: int = 0) -> None:
        self.status_messages.append(message)

    def report_error(self, message: str, detail: str = "") -> None:
        self.errors.append((message, detail))

    def get_service(self, key: str) -> object | None:
        return None
