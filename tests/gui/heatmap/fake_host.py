"""``ToolHost`` double for the heatmap tool's GUI tests.

The implementation is shared (:mod:`tests.support.fake_host`); this module
only pins the tool id the heatmap module builds its pane id from.
"""

from __future__ import annotations

from dataclasses import dataclass

from tests.support.fake_host import FakePaneHandle
from tests.support.fake_host import FakeToolHost as _SharedToolHost


@dataclass
class FakeToolHost(_SharedToolHost):
    tool_id_value: str = "heatmap"


__all__ = ["FakePaneHandle", "FakeToolHost"]
