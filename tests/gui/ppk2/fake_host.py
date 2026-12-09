"""``ToolHost`` double for the ppk2 tool's GUI tests.

The implementation is shared (:mod:`tests.support.fake_host`); this module
only pins the tool id the ppk2 modules build their pane ids from.
"""

from __future__ import annotations

from dataclasses import dataclass

from tests.support.fake_host import FakePaneHandle
from tests.support.fake_host import FakeToolHost as _SharedToolHost


@dataclass
class FakeToolHost(_SharedToolHost):
    tool_id_value: str = "ppk2"


__all__ = ["FakePaneHandle", "FakeToolHost"]
