"""Value objects shared by every byte-consuming tool."""

from __future__ import annotations

from dataclasses import dataclass
from enum import Enum


class SourceKind(str, Enum):
    """Where a data source's bytes come from."""

    SERIAL = "serial"  # a session of the serial tool: subscribed to, or opened on request
    FILE = "file"


@dataclass(frozen=True, slots=True)
class SourcePort:
    """A serial port a tool may ask the serial service to open."""

    device: str
    description: str = ""


@dataclass(frozen=True, slots=True)
class SourceInfo:
    """A data source as the outside world describes it (not: what was decoded from it).

    ``encoding`` and ``line_framed`` are hints for consumers that read text:
    a byte-oriented consumer ignores them. They live here (instead of in the
    one tool that reads text) so the serial adapter can fill them once for
    every session it offers.
    """

    source_id: str
    kind: SourceKind
    display_name: str
    #: SERIAL: the session is alive - opening or open, as the serial tool
    #: reports it; False once it closed or failed. A FILE source is open by
    #: definition. The lists of sessions (``*.sources``) only ever hold alive ones.
    is_open: bool = False
    #: Why the source cannot be used, when that is known (a failed open, a lost port).
    error: str | None = None
    #: Text consumers (a line parser): how the session's bytes are decoded.
    encoding: str = "utf-8"
    #: SERIAL: the session hands over whole lines (its framing is LINE), so what
    #: arrives first is a complete line. Otherwise the first bytes may be the
    #: tail of a line that began before the consumer read this source.
    line_framed: bool = False


@dataclass(frozen=True, slots=True)
class RawChunk:
    """Raw bytes of one source in arrival order: the ingest stage's output.

    ``timestamp_ns`` is the wall-clock time the bytes arrived (for SERIAL, the
    record's timestamp). The chunk never raises on any content - interpreting
    the bytes is the processing stage's business.
    """

    source_id: str
    timestamp_ns: int
    data: bytes

    def __len__(self) -> int:
        return len(self.data)
