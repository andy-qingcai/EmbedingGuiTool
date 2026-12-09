"""Outbound ports of the heatmap context: where the bytes come from.

The vocabulary and the protocols are shared by every byte-consuming tool
(``egt.shared.sources``); this module keeps the heatmap imports stable (several
layers and tests import them here) and documents the one rule that matters:
the application layer never imports an adapter, only these protocols.
"""

from __future__ import annotations

from egt.shared.sources.ports import (
    FileSourcePort,
    RawSourceListener,
    SerialSourcePort,
    SourceError,
    Unsubscribe,
)

__all__ = [
    "FileSourcePort",
    "RawSourceListener",
    "SerialSourcePort",
    "SourceError",
    "Unsubscribe",
]
