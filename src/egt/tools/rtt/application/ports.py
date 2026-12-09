"""Outbound ports of the RTT application layer.

The worker talks to the target through these two methods only; the GDB RSP
client behind them (and its socket) is an infrastructure detail. A test can
hand the worker an in-memory image with the same methods.
"""

from __future__ import annotations

from typing import Protocol, runtime_checkable


@runtime_checkable
class RttSessionPort(Protocol):
    """One open target connection: memory access only, no policy."""

    def read_memory(self, address: int, length: int) -> bytes: ...

    def write_memory(self, address: int, data: bytes) -> None: ...

    def close(self) -> None:
        """Close the connection; idempotent."""


@runtime_checkable
class RttSessionFactory(Protocol):
    """Opens a session to a GDB Server; raises when the server is unreachable."""

    def open(self, host: str, port: int) -> RttSessionPort: ...
