"""ToolActivator tests: lifecycle state machine without any Qt involvement.

The fixtures mirror the real shell flow: panes are noted from *inside* the
activate callback (the tool calls ``host.add_pane`` while ``module.activate``
is still on the stack), never after it returns.
"""

from __future__ import annotations

from collections.abc import Callable
from typing import Any

import pytest

from egt.platform.application.activator import ToolActivator
from egt.platform.domain.tools import ToolDescriptor


class RecordingHooks:
    """Captures what the activator asked the shell to do.

    ``pane_plan`` declares how many panes each tool adds during its activate
    callback, replaying the real ``host.add_pane`` timing.
    """

    def __init__(self) -> None:
        self.activated: list[str] = []
        self.deactivated: list[str] = []
        self.errors: list[tuple[str, str]] = []
        self.pane_plan: dict[str, int] = {}
        self.note_pane: Callable[[str, str], None] = lambda tool_id, pane_id: None

    def on_activate(self, tool_id: str) -> None:
        self.activated.append(tool_id)
        for i in range(self.pane_plan.get(tool_id, 0)):
            self.note_pane(tool_id, f"{tool_id}.pane{i}")

    def on_deactivate(self, tool_id: str) -> None:
        self.deactivated.append(tool_id)

    def on_error(self, tool_id: str, message: str) -> None:
        self.errors.append((tool_id, message))


class BareTool:
    """Duck-typed module with scripted activate/deactivate behaviour."""

    def __init__(
        self,
        tool_id: str = "bare",
        *,
        activate_error: Exception | None = None,
        deactivate_error: Exception | None = None,
    ) -> None:
        self._descriptor = ToolDescriptor(id=tool_id, name=tool_id.capitalize())
        self.activate_error = activate_error
        self.deactivate_error = deactivate_error
        self.activate_calls = 0
        self.deactivate_calls = 0

    @property
    def descriptor(self) -> ToolDescriptor:
        return self._descriptor

    def activate(self, host: Any = None) -> None:
        self.activate_calls += 1
        if self.activate_error is not None:
            raise self.activate_error

    def deactivate(self) -> None:
        self.deactivate_calls += 1
        if self.deactivate_error is not None:
            raise self.deactivate_error


@pytest.fixture()
def hooks() -> RecordingHooks:
    return RecordingHooks()


@pytest.fixture()
def activator(hooks: RecordingHooks) -> ToolActivator:
    activator = ToolActivator(
        on_activate=hooks.on_activate,
        on_deactivate=hooks.on_deactivate,
        on_error=hooks.on_error,
    )
    hooks.note_pane = activator.note_pane_added
    return activator


def activate_with_panes(
    hooks: RecordingHooks, activator: ToolActivator, tool_id: str, panes: int = 1
) -> None:
    """Activate ``tool_id`` with ``panes`` panes added during the callback."""
    hooks.pane_plan[tool_id] = panes
    activator.activate(tool_id)


class TestActivate:
    def test_successful_activation_is_active_with_panes(
        self, hooks: RecordingHooks, activator: ToolActivator
    ) -> None:
        activate_with_panes(hooks, activator, "alpha", panes=2)
        assert activator.is_active("alpha")
        assert activator.active_tools() == ("alpha",)
        assert activator.panes_of("alpha") == ("alpha.pane0", "alpha.pane1")
        assert hooks.activated == ["alpha"]
        assert hooks.errors == []

    def test_activate_is_idempotent(
        self, hooks: RecordingHooks, activator: ToolActivator
    ) -> None:
        activate_with_panes(hooks, activator, "alpha")
        activator.activate("alpha")
        activator.activate("alpha")
        assert hooks.activated == ["alpha"]
        assert activator.panes_of("alpha") == ("alpha.pane0",)

    def test_activate_with_zero_panes_deactivates_and_reports(
        self, hooks: RecordingHooks, activator: ToolActivator
    ) -> None:
        activator.activate("lonely")
        assert not activator.is_active("lonely")
        assert activator.active_tools() == ()
        assert hooks.deactivated == ["lonely"]
        assert hooks.errors == [("lonely", "activation produced no panes")]

    def test_activate_raising_module_is_reported_not_leaked(self, hooks: RecordingHooks) -> None:
        def raising_activate(_tool_id: str) -> None:
            raise ValueError("boom")

        activator = ToolActivator(
            on_activate=raising_activate,
            on_deactivate=hooks.on_deactivate,
            on_error=hooks.on_error,
        )
        activator.activate("crashy")
        assert not activator.is_active("crashy")
        assert hooks.activated == []
        assert hooks.errors and "boom" in hooks.errors[0][1]

    def test_pane_added_for_inactive_tool_is_ignored(self, activator: ToolActivator) -> None:
        activator.note_pane_added("ghost", "ghost.pane")
        assert activator.panes_of("ghost") == ()
        assert not activator.is_active("ghost")


class TestPaneClosing:
    def test_closing_one_of_two_panes_keeps_tool_active(
        self, hooks: RecordingHooks, activator: ToolActivator
    ) -> None:
        activate_with_panes(hooks, activator, "alpha", panes=2)
        assert activator.note_pane_closed("alpha.pane0") is None
        assert activator.is_active("alpha")
        assert activator.panes_of("alpha") == ("alpha.pane1",)
        assert hooks.deactivated == []

    def test_last_pane_close_deactivates_and_returns_tool_id(
        self, hooks: RecordingHooks, activator: ToolActivator
    ) -> None:
        activate_with_panes(hooks, activator, "alpha")
        result = activator.note_pane_closed("alpha.pane0")
        assert result == "alpha"
        assert not activator.is_active("alpha")
        assert activator.active_tools() == ()
        assert hooks.deactivated == ["alpha"]

    def test_unknown_pane_returns_none(
        self, hooks: RecordingHooks, activator: ToolActivator
    ) -> None:
        activate_with_panes(hooks, activator, "alpha")
        assert activator.note_pane_closed("unknown.pane") is None
        assert activator.is_active("alpha")


class TestDeactivate:
    def test_deactivate_is_idempotent_and_tolerates_unknown(
        self, hooks: RecordingHooks, activator: ToolActivator
    ) -> None:
        activate_with_panes(hooks, activator, "alpha")
        activator.deactivate("alpha")
        activator.deactivate("alpha")
        activator.deactivate("ghost")
        assert hooks.deactivated == ["alpha"]
        assert activator.active_tools() == ()

    def test_deactivate_all_clears_every_tool(
        self, hooks: RecordingHooks, activator: ToolActivator
    ) -> None:
        activate_with_panes(hooks, activator, "beta")
        activate_with_panes(hooks, activator, "alpha", panes=3)
        activator.deactivate_all()
        assert activator.active_tools() == ()
        assert sorted(hooks.deactivated) == ["alpha", "beta"]

    def test_deactivate_exception_is_reported_tool_still_leaves_active_set(
        self, hooks: RecordingHooks
    ) -> None:
        def raising_deactivate(_tool_id: str) -> None:
            raise RuntimeError("teardown exploded")

        activator = ToolActivator(
            on_activate=hooks.on_activate,
            on_deactivate=raising_deactivate,
            on_error=hooks.on_error,
        )
        activator.activate("alpha")
        activator.note_pane_added("alpha", "alpha.pane")
        activator.deactivate("alpha")
        assert not activator.is_active("alpha")
        assert any("teardown exploded" in msg for _, msg in hooks.errors)

    def test_tool_module_deactivate_exception_is_isolated(
        self, hooks: RecordingHooks
    ) -> None:
        tool = BareTool("bare", deactivate_error=RuntimeError("cannot release"))
        activator = ToolActivator(
            on_activate=lambda _tid: None,
            on_deactivate=lambda _tid: tool.deactivate(),
            on_error=hooks.on_error,
        )
        # A tool whose deactivate raises still ends up deactivated in the model.
        activator.activate("bare")
        activator.note_pane_added("bare", "bare.pane")
        activator.deactivate("bare")
        assert tool.deactivate_calls == 1
        assert not activator.is_active("bare")
        assert any("cannot release" in msg for _, msg in hooks.errors)


class TestQueries:
    def test_active_tools_is_sorted(
        self, hooks: RecordingHooks, activator: ToolActivator
    ) -> None:
        activate_with_panes(hooks, activator, "zeta")
        activate_with_panes(hooks, activator, "alpha")
        assert activator.active_tools() == ("alpha", "zeta")

    def test_panes_of_unknown_tool_is_empty(self, activator: ToolActivator) -> None:
        assert activator.panes_of("ghost") == ()

    def test_is_active_false_for_unknown(self, activator: ToolActivator) -> None:
        assert not activator.is_active("ghost")
