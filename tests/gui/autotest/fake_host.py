"""``ToolHost`` double for the production-test GUI tests."""

from __future__ import annotations

from dataclasses import dataclass

from tests.support.fake_host import FakePaneHandle
from tests.support.fake_host import FakeToolHost as _SharedToolHost


@dataclass
class FakeToolHost(_SharedToolHost):
    tool_id_value: str = "autotest"


__all__ = ["FakePaneHandle", "FakeToolHost"]
