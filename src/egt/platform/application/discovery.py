"""Tool discovery: find candidate tool modules without ever blocking startup.

Discovery never raises for an individual candidate: a broken plugin must cost
one log line (a :class:`DiscoveryIssue`), not the whole workbench session.
"""

from __future__ import annotations

import importlib.metadata
import logging
from collections.abc import Callable
from dataclasses import dataclass
from typing import Any, Protocol, runtime_checkable

from egt.platform.application.registry import validate_tool_module

_LOG = logging.getLogger(__name__)

DEFAULT_ENTRY_POINT_GROUP = "egt.tools"

#: Anything that can produce a discovery outcome on demand (an object with
#: ``discover()`` or a plain callable returning a ``DiscoveryReport``).
ToolDiscovery = Callable[[], "DiscoveryReport"]


@dataclass(frozen=True, slots=True)
class DiscoveryIssue:
    """One candidate that could not be turned into a usable tool module."""

    name: str
    message: str
    exception: BaseException | None = None

    def __str__(self) -> str:
        if self.exception is not None:
            return f"{self.name}: {self.message} ({self.exception!r})"
        return f"{self.name}: {self.message}"


@dataclass(frozen=True, slots=True)
class DiscoveryReport:
    """Outcome of one discovery pass: usable modules plus per-candidate problems."""

    modules: tuple[Any, ...] = ()
    issues: tuple[DiscoveryIssue, ...] = ()


@runtime_checkable
class _Discoverer(Protocol):
    def discover(self) -> DiscoveryReport: ...


def _as_callable(discoverer: ToolDiscovery | _Discoverer) -> ToolDiscovery:
    """Accept either a bare callable or an object exposing ``discover()``."""
    discover_method = getattr(discoverer, "discover", None)
    if callable(discover_method):
        return discover_method
    if callable(discoverer):
        return discoverer  # type: ignore[return-value]
    raise TypeError(f"{discoverer!r} is neither callable nor has discover()")


class EntryPointDiscovery:
    """Load tool candidates from an ``importlib.metadata`` entry-point group.

    Each entry point may resolve to a class (instantiated with no arguments) or
    a zero-argument factory function (called); the result must satisfy the tool
    module duck-type check. Candidates are independent: one failure produces an
    issue and the rest still load.
    """

    def __init__(self, group: str = DEFAULT_ENTRY_POINT_GROUP) -> None:
        self._group = group

    @property
    def group(self) -> str:
        return self._group

    def discover(self) -> DiscoveryReport:
        modules: list[Any] = []
        issues: list[DiscoveryIssue] = []
        entry_points = importlib.metadata.entry_points(group=self._group)
        for entry_point in entry_points:
            try:
                candidate = self._resolve(entry_point)
                validate_tool_module(candidate)
            except Exception as exc:  # noqa: BLE001 - isolate every candidate
                issue = DiscoveryIssue(
                    name=entry_point.name,
                    message=f"entry point {entry_point.value!r} could not be loaded",
                    exception=exc,
                )
                issues.append(issue)
                _LOG.warning("tool discovery: %s", issue)
            else:
                modules.append(candidate)
        return DiscoveryReport(modules=tuple(modules), issues=tuple(issues))

    def _resolve(self, entry_point: Any) -> Any:
        """Entry point -> instance: class gets no-arg construction, callable gets a call."""
        obj = entry_point.load()
        if isinstance(obj, type):
            return obj()
        if callable(obj):
            return obj()
        return obj


class CompositeDiscovery:
    """Run several discoverers and merge their reports into one."""

    def __init__(self, *discoverers: ToolDiscovery | _Discoverer) -> None:
        self._discoverers = [_as_callable(d) for d in discoverers]

    def discover(self) -> DiscoveryReport:
        modules: list[Any] = []
        issues: list[DiscoveryIssue] = []
        for run in self._discoverers:
            name = getattr(run, "__name__", None) or getattr(type(run), "__name__", "discoverer")
            try:
                report = run()
            except Exception as exc:  # noqa: BLE001 - a discoverer itself may be broken
                issues.append(
                    DiscoveryIssue(
                        name=name,
                        message="discoverer failed",
                        exception=exc,
                    )
                )
                continue
            modules.extend(report.modules)
            issues.extend(report.issues)
        return DiscoveryReport(modules=tuple(modules), issues=tuple(issues))
