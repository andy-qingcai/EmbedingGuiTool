"""Plugin contract: what a tool module is and what the workbench hands it.

This is the *only* platform module a tool may import besides its own bounded
context and ``egt.shared``. It is Qt-aware on purpose - plugins are presentation
components. Every member here must be used from the GUI thread only; tools that
own worker threads bridge back with queued signals or timers.

Lifecycle::

    registry.register(module)          # startup, composition root or entry point
    module.activate(host)              # user opens the tool -> it adds its panes
    host.add_pane(PaneSpec(...))       # each pane is a dock widget
    module.deactivate()                # last pane closed, or the app exits

After ``deactivate`` the ``ToolHost`` handed to ``activate`` is invalid; a later
``activate`` receives a fresh one.
"""

from __future__ import annotations

from abc import ABC, abstractmethod
from collections.abc import Callable
from dataclasses import dataclass
from enum import Enum
from pathlib import Path
from typing import Any, Protocol, runtime_checkable

from PyQt6.QtWidgets import QWidget

from egt.platform.application.settings import SettingsService
from egt.platform.domain.tools import ToolDescriptor
from egt.shared.events import EventBus

PaneClosedCallback = Callable[[str], None]
Unsubscribe = Callable[[], None]


class PaneArea(Enum):
    """Initial docking area of a pane. The user can rearrange panes afterwards."""

    LEFT = "left"
    RIGHT = "right"
    TOP = "top"
    BOTTOM = "bottom"


class PanePlacement(Enum):
    """How a pane joins panes that already sit in its area.

    The tool knows whether its panes are alternatives (one visible at a time
    is fine) or must be watched together: a serial workbench with several
    ports open wants them side by side, so nothing it opened gets hidden.
    """

    TAB = "tab"  # a tab of the first pane there: compact, one visible at a time
    SPLIT = "split"  # split off the newest pane there: every pane stays visible


@dataclass(frozen=True, slots=True)
class PaneSpec:
    """Description of one dockable pane a tool adds to the workbench."""

    widget: QWidget
    title: str
    pane_id: str
    area: PaneArea = PaneArea.LEFT
    closable: bool = True
    placement: PanePlacement = PanePlacement.TAB

    def __post_init__(self) -> None:
        if not self.pane_id.strip():
            raise ValueError("pane_id must be a non-empty string")
        if not self.title.strip():
            raise ValueError("title must be a non-empty string")


@runtime_checkable
class PaneHandle(Protocol):
    """Handle on a pane owned by the tool that created it."""

    @property
    def pane_id(self) -> str: ...

    def close(self) -> None: ...


@runtime_checkable
class ToolHost(Protocol):
    """Per-activation services handed to one tool. GUI thread only.

    Panes added through this host belong to the tool; when the last one closes
    the shell calls ``ToolModule.deactivate``.
    """

    @property
    def tool_id(self) -> str: ...

    def add_pane(self, spec: PaneSpec) -> PaneHandle:
        """Dock ``spec.widget`` and return a handle. A duplicate ``pane_id`` raises ValueError."""

    def remove_pane(self, pane_id: str) -> None:
        """Close and destroy a pane this tool owns; unknown ids raise KeyError."""

    def focus_pane(self, pane_id: str) -> bool:
        """Raise, show and activate a pane; returns whether it exists."""

    def has_pane(self, pane_id: str) -> bool: ...

    def on_pane_closed(self, callback: PaneClosedCallback) -> Unsubscribe:
        """Call ``callback(pane_id)`` when a pane of this tool is closed (by user or shell)."""

    def show_status_message(self, message: str, timeout_ms: int = 0) -> None:
        """Transient text in the window status bar; ``timeout_ms=0`` keeps it until replaced."""

    def report_error(self, message: str, detail: str = "") -> None:
        """Surface a non-fatal problem (status bar + log pane) without interrupting the user."""

    @property
    def settings(self) -> SettingsService: ...

    @property
    def event_bus(self) -> EventBus: ...

    @property
    def workspace_dir(self) -> Path:
        """Directory for this run's output; sampling data goes to ``<workspace>/sessions/``."""

    def get_service(self, key: str) -> Any | None:
        """Look up another tool's published application service by its well-known key."""


class ToolModule(ABC):
    """A tool. One instance per registered tool.

    ``activate`` runs when the user opens the tool (and again after each
    deactivation); ``deactivate`` when its last pane closes or the app exits.
    Both are called on the GUI thread; the shell logs and contains exceptions.
    """

    @property
    @abstractmethod
    def descriptor(self) -> ToolDescriptor: ...

    @abstractmethod
    def activate(self, host: ToolHost) -> None: ...

    def deactivate(self) -> None:  # noqa: B027 - optional hook, empty by design
        """Release resources. The ``ToolHost`` from ``activate`` is invalid afterwards."""
