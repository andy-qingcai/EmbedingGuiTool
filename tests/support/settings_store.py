"""A ``KeyValueStore`` double for the settings service: counts saves, can refuse them.

``refuse=True`` is what a read-only settings directory looks like to the
service: every save raises, and nothing reaches the disk.
"""

from __future__ import annotations

from collections.abc import Mapping
from typing import Any


class CountingStore:
    def __init__(self, data: dict[str, Any] | None = None, *, refuse: bool = False) -> None:
        self.data: dict[str, Any] = dict(data or {})
        self.saves = 0
        self.refuse = refuse

    def load(self) -> dict[str, Any]:
        return dict(self.data)

    def save(self, data: Mapping[str, Any]) -> None:
        if self.refuse:
            raise OSError("read-only file system")
        self.saves += 1
        self.data = dict(data)
