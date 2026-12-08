"""Qt-aware test double: a configurable tool module for GUI tests.

Not a ``ToolModule`` subclass on purpose - it doubles as proof that the shell
accepts duck-typed external plugins. All pane widgets are throwaway QLabels.
"""

from __future__ import annotations

from typing import Any

from PyQt6.QtWidgets import QLabel

from egt.platform.domain.tools import ToolDescriptor
from egt.platform.presentation.api import PaneArea, PanePlacement, PaneSpec, ToolHost


class FakeTool:
    """Scriptable tool: pane count/area, close tracking, failure injection."""

    def __init__(
        self,
        tool_id: str = "fake",
        name: str | None = None,
        *,
        pane_count: int = 1,
        area: PaneArea = PaneArea.LEFT,
        closable: bool = True,
        placement: PanePlacement = PanePlacement.TAB,
        activate_error: Exception | None = None,
        deactivate_error: Exception | None = None,
        version: str = "1.0.0",
    ) -> None:
        self.descriptor_value = ToolDescriptor(
            id=tool_id, name=name or tool_id.capitalize(), version=version
        )
        self.pane_count = pane_count
        self.area = area
        self.closable = closable
        self.placement = placement
        self.activate_error = activate_error
        self.deactivate_error = deactivate_error
        self.activated_hosts: list[ToolHost] = []
        self.deactivate_calls = 0
        self.pane_closed_events: list[str] = []

    # -- ToolModule contract (duck-typed) -----------------------------------

    @property
    def descriptor(self) -> ToolDescriptor:
        return self.descriptor_value

    def activate(self, host: ToolHost) -> None:
        self.activated_hosts.append(host)
        if self.activate_error is not None:
            raise self.activate_error
        host.on_pane_closed(self.pane_closed_events.append)
        for index in range(self.pane_count):
            self.add_pane(host, index)

    def deactivate(self) -> None:
        self.deactivate_calls += 1
        if self.deactivate_error is not None:
            raise self.deactivate_error

    # -- helpers -------------------------------------------------------------

    @property
    def host(self) -> ToolHost | None:
        """Host of the latest activation (``None`` before/after teardown)."""
        return self.activated_hosts[-1] if self.activated_hosts else None

    def add_pane(
        self,
        host: ToolHost,
        index: int = 0,
        *,
        pane_id: str | None = None,
        area: PaneArea | None = None,
    ) -> Any:
        """Add one pane through ``host``; used by activate() and by tests."""
        return host.add_pane(
            PaneSpec(
                widget=QLabel(f"{self.descriptor.id} 面板 {index}"),
                title=f"{self.descriptor.name} 面板 {index}",
                pane_id=pane_id or f"{self.descriptor.id}.pane{index}",
                area=area or self.area,
                closable=self.closable,
                placement=self.placement,
            )
        )
