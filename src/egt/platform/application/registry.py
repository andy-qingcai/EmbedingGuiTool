"""Tool registry: the platform's in-memory catalogue of tool modules.

The registry is tool-agnostic by construction: it validates the *shape* of a
candidate (callable ``activate``, valid :class:`ToolDescriptor`) but never what
the tool does. External plugins are not required to subclass our ABC, so
validation is duck-typed on purpose.
"""

from __future__ import annotations

from typing import Any

from egt.platform.domain.tools import ToolDescriptor
from egt.shared.errors import EgtError


class RegistryError(EgtError):
    """Base class for tool registration problems."""


class DuplicateToolError(RegistryError):
    """Two tool modules claim the same tool id."""


class InvalidToolModuleError(RegistryError):
    """A candidate does not satisfy the tool-module contract."""


def validate_tool_module(candidate: Any) -> ToolDescriptor:
    """Duck-type check for a tool module; returns its valid descriptor.

    Accepts anything with a callable ``activate`` and a ``descriptor`` that is a
    proper :class:`ToolDescriptor` - external plugins need not inherit our ABC.

    :raises InvalidToolModuleError: if the candidate misses either half.
    """

    activate = getattr(candidate, "activate", None)
    if not callable(activate):
        raise InvalidToolModuleError(
            f"tool module {candidate!r} has no callable activate()"
        )
    try:
        descriptor = candidate.descriptor
    except Exception as exc:  # noqa: BLE001 - a raising descriptor is a defect
        raise InvalidToolModuleError(
            f"tool module {candidate!r}: reading descriptor failed: {exc!r}"
        ) from exc
    if not isinstance(descriptor, ToolDescriptor):
        raise InvalidToolModuleError(
            f"tool module {candidate!r}: descriptor is {type(descriptor).__name__}, "
            "expected ToolDescriptor"
        )
    return descriptor


class ToolRegistry:
    """Id-keyed store of registered tool modules."""

    def __init__(self) -> None:
        self._modules: dict[str, Any] = {}

    def register(self, module: Any) -> None:
        """Add ``module`` under its descriptor id.

        :raises InvalidToolModuleError: if the module fails the duck-type check.
        :raises DuplicateToolError: if the id is already taken.
        """

        descriptor = validate_tool_module(module)
        tool_id = descriptor.id
        if tool_id in self._modules:
            raise DuplicateToolError(f"tool id {tool_id!r} is already registered")
        self._modules[tool_id] = module

    def unregister(self, tool_id: str) -> None:
        """Remove a tool; unknown ids raise :class:`KeyError`."""

        if tool_id not in self._modules:
            raise KeyError(tool_id)
        del self._modules[tool_id]

    def get(self, tool_id: str) -> Any:
        """The module registered under ``tool_id``; unknown ids raise KeyError."""

        return self._modules[tool_id]

    def all(self) -> tuple[Any, ...]:
        """Every registered module, sorted by display name (then id, deterministically)."""

        def sort_key(module: Any) -> tuple[str, str]:
            d = module.descriptor
            return (d.name, d.id)

        return tuple(sorted(self._modules.values(), key=sort_key))

    def ids(self) -> tuple[str, ...]:
        """Registered tool ids, sorted for stable iteration."""

        return tuple(sorted(self._modules))

    def __contains__(self, tool_id: object) -> bool:
        return tool_id in self._modules

    def __len__(self) -> int:
        return len(self._modules)
