"""The processing stage: ``DataChunk`` in, ``StreamRecord`` out.

Owns the per-session framer, the record sequence numbers and the text decoder.
Pure application logic: no threads, no I/O, no Qt, no pyserial. The caller (the
session runtime) feeds ingestion chunks; TX chunks bypass the framer and become
one verbatim ``DATA`` record each.
"""

from __future__ import annotations

import codecs as _pycodecs
from collections.abc import Sequence

from egt.shared.codecs import safe_decode
from egt.tools.serial.domain.errors import ConfigError
from egt.tools.serial.domain.framing import FramedRecord, Framer, create_framer
from egt.tools.serial.domain.stream import (
    DataChunk,
    Direction,
    FramingMode,
    RecordKind,
    StreamRecord,
)


def canonical_encoding(encoding: str) -> str:
    """Validate a codec name and return it lowercased (the user's spelling kept).

    Mirrors ``SerialConfig`` normalisation so UI combo boxes always compare
    equal after a round-trip. Unknown codecs raise :class:`ConfigError`.
    """
    text = str(encoding).strip().lower()
    try:
        _pycodecs.lookup(text)
    except (LookupError, TypeError) as exc:
        raise ConfigError(f"未知编码：{encoding!r}") from exc
    return text


class StreamPipeline:
    """Turns raw chunks into sequenced, decoded records for one session."""

    def __init__(self, session_id: str, framing: FramingMode, encoding: str) -> None:
        self._session_id = session_id
        self._encoding = canonical_encoding(encoding)
        self._framing = FramingMode(framing)
        self._framer: Framer = create_framer(self._framing)
        self._next_seq = 1

    # -- state -------------------------------------------------------------

    @property
    def session_id(self) -> str:
        return self._session_id

    @property
    def framing(self) -> FramingMode:
        return self._framing

    @property
    def encoding(self) -> str:
        return self._encoding

    @property
    def pending_bytes(self) -> int:
        """RX bytes buffered inside the framer (a partial line, for example)."""
        return self._framer.pending_bytes

    # -- processing --------------------------------------------------------

    def feed(self, chunk: DataChunk) -> list[StreamRecord]:
        """Process one ingestion chunk; returns the records it completed."""
        if not chunk.data:
            return []
        if chunk.direction is Direction.RX:
            framed: Sequence[FramedRecord] = self._framer.feed(chunk.data, chunk.timestamp_ns)
            return [
                self._record(f.kind, f.data, f.timestamp_ns, Direction.RX, truncated=f.truncated)
                for f in framed
            ]
        return [self._record(RecordKind.DATA, chunk.data, chunk.timestamp_ns, Direction.TX)]

    def flush(self) -> list[StreamRecord]:
        """Idle refresh: drain the framer's partial tail so no byte waits forever."""
        return [
            self._record(f.kind, f.data, f.timestamp_ns, Direction.RX, truncated=f.truncated)
            for f in self._framer.flush()
        ]

    # -- runtime options ---------------------------------------------------

    def set_framing(self, mode: FramingMode) -> list[StreamRecord]:
        """Switch the framer; returns the old framer's flushed tail first.

        The residual is drained *before* the swap, so the caller can publish it
        ahead of any record produced under the new mode.
        """
        mode = FramingMode(mode)
        if mode is self._framing:
            return []
        drained = self.flush()
        self._framing = mode
        self._framer = create_framer(mode)
        return drained

    def set_encoding(self, encoding: str) -> None:
        """Change the decoder for subsequent records. Unknown codecs raise ConfigError."""
        self._encoding = canonical_encoding(encoding)

    # -- notices -----------------------------------------------------------

    def make_notice(self, text: str, now_ns: int) -> StreamRecord:
        """A ``NOTICE`` record (system direction, empty data) that consumes a seq."""
        return self._record(RecordKind.NOTICE, b"", now_ns, Direction.SYS, text=text)

    # -- internals ---------------------------------------------------------

    def _record(
        self,
        kind: RecordKind,
        data: bytes,
        timestamp_ns: int,
        direction: Direction,
        *,
        text: str | None = None,
        truncated: bool = False,
    ) -> StreamRecord:
        payload = bytes(data)
        if text is None:
            text = safe_decode(payload, self._encoding)
        record = StreamRecord(
            seq=self._next_seq,
            session_id=self._session_id,
            direction=direction,
            timestamp_ns=timestamp_ns,
            kind=kind,
            data=payload,
            text=text,
            truncated=truncated,
        )
        self._next_seq += 1
        return record
