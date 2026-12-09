"""``ToolHost`` double for the firmware tool's GUI tests.

The implementation is shared (:mod:`tests.support.fake_host`); this module
only pins the tool id the firmware module uses.
"""

from __future__ import annotations

from dataclasses import dataclass

from tests.support.fake_host import FakePaneHandle
from tests.support.fake_host import FakeToolHost as _SharedToolHost


@dataclass
class FakeToolHost(_SharedToolHost):
    tool_id_value: str = "firmware"


__all__ = ["FakePaneHandle", "FakeToolHost"]
