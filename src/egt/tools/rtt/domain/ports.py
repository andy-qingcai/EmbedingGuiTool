"""The two memory ports the RTT domain works through.

Nothing here knows GDB: the adapter that reaches the target (a GDB RSP session,
a fake in a test) supplies these. Addresses are absolute target addresses.
"""

from __future__ import annotations

from typing import Protocol, runtime_checkable


@runtime_checkable
class MemoryReader(Protocol):
    """Read target memory; returns fewer bytes only when the range is cut short."""

    def read_memory(self, address: int, length: int) -> bytes: ...


@runtime_checkable
class MemoryWriter(Protocol):
    """Write target memory; raises when the target refuses the range."""

    def write_memory(self, address: int, data: bytes) -> None: ...
