"""Error hierarchy root (shared kernel)."""

from __future__ import annotations


class EgtError(Exception):
    """Base class for every error EGT raises on purpose.

    Adapters wrap third-party exceptions into EgtError subclasses so that inner
    layers never depend on outward libraries' exception types.
    """
