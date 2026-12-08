"""Tool activation lifecycle state machine (pure logic, no Qt).

The activator tracks which tools are active and which panes belong to them, but
never touches Qt: actually calling ``module.activate(host)`` / ``module.deactivate()``
is delegated to callbacks injected by the shell. The shell therefore stays the
only place where widgets are created or destroyed.

Rules enforced here:

* ``activate`` is idempotent - a second call for an active tool does nothing.
* A tool left with **no panes after activation** is a defect: it is deactivated
  immediately and the problem is reported through ``on_error``.
* Closing the *last* pane of a tool deactivates it;
  :meth:`note_pane_closed` returns that tool's id so the shell can tear down UI.
* Exceptions raised by the injected callbacks are caught, reported via
  ``on_error(tool_id, message)`` and never leak to the caller.
"""

from __future__ import annotations

import logging
from collections.abc import Callable

_LOG = logging.getLogger(__name__)

ErrorCallback = Callable[[str, str], None]
ActionCallback = Callable[[str], None]


class ToolActivator:
    """Lifecycle state machine for tool activation and pane bookkeeping."""

    def __init__(
        self,
        on_activate: ActionCallback | None = None,
        on_deactivate: ActionCallback | None = None,
        on_error: ErrorCallback | None = None,
    ) -> None:
        self._on_activate = on_activate
        self._on_deactivate = on_deactivate
        self._on_error = on_error
        # tool_id -> pane ids, insertion-ordered (activation is the tool's UI state)
        self._panes: dict[str, dict[str, None]] = {}

    # -- activation ---------------------------------------------------------

    def activate(self, tool_id: str) -> None:
        """Activate ``tool_id``. Idempotent for an already-active tool.

        After the activate callback returns, a tool with zero panes is treated
        as a defect: it is deactivated right away and the problem is reported.
        """
        if self.is_active(tool_id):
            return
        self._panes[tool_id] = {}
        try:
            if self._on_activate is not None:
                self._on_activate(tool_id)
        except Exception as exc:  # noqa: BLE001 - tool defects must not leak
            self._panes.pop(tool_id, None)
            self._report(tool_id, f"activation failed: {exc!r}", exc)
            return
        if not self._panes[tool_id]:
            self._panes.pop(tool_id, None)
            self._report(tool_id, "activation produced no panes", None)
            self._teardown(tool_id)
            return
        _LOG.debug("tool %r activated (panes: %s)", tool_id, list(self._panes[tool_id]))

    def deactivate(self, tool_id: str) -> None:
        """Deactivate ``tool_id`` (no-op for unknown/inactive ids)."""
        if not self.is_active(tool_id):
            return
        self._panes.pop(tool_id, None)
        self._teardown(tool_id)
        _LOG.debug("tool %r deactivated", tool_id)

    def deactivate_all(self) -> None:
        """Deactivate every active tool (order: sorted ids, deterministic)."""
        for tool_id in sorted(self._panes):
            self.deactivate(tool_id)

    # -- pane bookkeeping ---------------------------------------------------

    def note_pane_added(self, tool_id: str, pane_id: str) -> None:
        """Record that the active tool ``tool_id`` added pane ``pane_id``."""
        panes = self._panes.get(tool_id)
        if panes is None:
            return
        panes[pane_id] = None

    def note_pane_closed(self, pane_id: str) -> str | None:
        """Forget ``pane_id``; return the owning tool id if it became pane-less.

        A pane-less active tool is deactivated as part of this call. Unknown
        pane ids return ``None`` and change nothing.
        """
        for tool_id, panes in list(self._panes.items()):
            if pane_id in panes:
                del panes[pane_id]
                if not panes:
                    self._panes.pop(tool_id, None)
                    self._teardown(tool_id)
                    _LOG.debug("tool %r deactivated: last pane %r closed", tool_id, pane_id)
                    return tool_id
                return None
        return None

    # -- queries ------------------------------------------------------------

    def is_active(self, tool_id: str) -> bool:
        return tool_id in self._panes

    def active_tools(self) -> tuple[str, ...]:
        """Active tool ids, sorted for stable iteration."""
        return tuple(sorted(self._panes))

    def panes_of(self, tool_id: str) -> tuple[str, ...]:
        """Pane ids owned by ``tool_id`` (insertion order); empty for unknown ids."""
        return tuple(self._panes.get(tool_id, {}))

    # -- internals ----------------------------------------------------------

    def _teardown(self, tool_id: str) -> None:
        """Invoke the deactivate callback, converting failures into reports."""
        if self._on_deactivate is None:
            return
        try:
            self._on_deactivate(tool_id)
        except Exception as exc:  # noqa: BLE001 - tool defects must not leak
            self._report(tool_id, f"deactivation failed: {exc!r}", exc)

    def _report(self, tool_id: str, message: str, exc: Exception | None) -> None:
        _LOG.error("tool %r: %s", tool_id, message, exc_info=exc)
        if self._on_error is not None:
            try:
                self._on_error(tool_id, message)
            except Exception:  # noqa: BLE001 - the error sink itself must not break us
                _LOG.exception("on_error callback failed while reporting %r", tool_id)
