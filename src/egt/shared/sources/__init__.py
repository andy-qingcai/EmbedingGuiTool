"""The shared vocabulary of byte sources: what a tool reads and how.

Every tool that reads bytes from "somewhere" (a serial session, a file, a
replay later) speaks these types at its application boundary. The vocabulary
is deliberately small and stdlib-only - a tool still owns its ports, its
worker and its processing - but it removes the copy of the same DTOs, ports
and adapters each tool used to carry.

Two rules keep this a vocabulary rather than a framework:

* a source is described by a :class:`SourceInfo` (identity, health, a few
  consumer hints) and moves bytes as :class:`RawChunk`; it never decodes,
  frames or interprets them;
* whatever is specific to a transport (DTR/RTS, capture-to-disk, a device's
  power state) stays in that transport's adapter and is never generalized
  here.
"""

from __future__ import annotations

from egt.shared.sources.file import BLOCK_BYTES, FileSource
from egt.shared.sources.model import RawChunk, SourceInfo, SourceKind, SourcePort
from egt.shared.sources.ports import (
    FileSourcePort,
    RawSourceListener,
    SerialSourcePort,
    SourceError,
    Unsubscribe,
)

__all__ = [
    "BLOCK_BYTES",
    "FileSource",
    "FileSourcePort",
    "RawChunk",
    "RawSourceListener",
    "SerialSourcePort",
    "SourceError",
    "SourceInfo",
    "SourceKind",
    "SourcePort",
    "Unsubscribe",
]
