"""Platform domain: the tool descriptor value object.

The platform context knows *that* tools exist, never *what* a tool does. A
``ToolDescriptor`` is the only thing the shell learns about a tool before it is
activated.
"""

from __future__ import annotations

import re
from dataclasses import dataclass

from egt.shared.errors import EgtError

TOOL_ID_PATTERN = re.compile(r"^[a-z][a-z0-9._-]{0,63}$")


class ToolDescriptorError(EgtError):
    """A tool descriptor violates the platform's identity rules."""


@dataclass(frozen=True, slots=True)
class ToolDescriptor:
    """Immutable identity card of a tool.

    ``id`` is the stable machine identity (lowercase letters, digits, ``.`` ``_`` ``-``;
    must start with a letter). It keys registration, panes (``<tool_id>.<pane>``) and
    layout persistence - never localise it. ``name`` is what the user sees.
    """

    id: str
    name: str
    version: str = "0.1.0"
    description: str = ""

    def __post_init__(self) -> None:
        if not TOOL_ID_PATTERN.match(self.id):
            raise ToolDescriptorError(
                f"invalid tool id {self.id!r}: expected {TOOL_ID_PATTERN.pattern}"
            )
        if not self.name.strip():
            raise ToolDescriptorError(f"tool {self.id!r}: name must not be blank")

    def __str__(self) -> str:
        return f"{self.name} ({self.id} {self.version})"
