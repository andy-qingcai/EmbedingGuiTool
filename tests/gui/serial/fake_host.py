"""``ToolHost`` double for the serial tool's GUI tests.

The implementation is shared (:mod:`tests.support.fake_host`); this module
only pins the tool id the serial modules build their pane ids from.
"""

from __future__ import annotations

from dataclasses import dataclass

from tests.support.fake_host import FakePaneHandle
from tests.support.fake_host import FakeToolHost as _SharedToolHost


@dataclass
class FakeToolHost(_SharedToolHost):
    tool_id_value: str = "serial"


__all__ = ["FakePaneHandle", "FakeToolHost"]
