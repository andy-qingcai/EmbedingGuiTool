"""Display stage, segment 2: bounded record buffer (no Qt).

Keeps the most recent records so re-rendering (mode switch, pause/resume) can
rebuild the full screen from memory. Trimming only affects *display*: the load
and capture stages keep their own data - this buffer is a display concern.
"""

from __future__ import annotations

from collections import deque
from collections.abc import Sequence

from egt.tools.serial.domain.stream import StreamRecord


class ReceiveBuffer:
    """FIFO of recent records with record-count and byte-count limits.

    When a limit is exceeded the *oldest* records are removed and counted, so
    ``dropped`` always tells the user how much of the stream is no longer on
    screen. One oversized record is dropped by itself (the buffer never grows
    past ``max_bytes``).
    """

    __slots__ = (
        "_records",
        "_max_records",
        "_max_bytes",
        "_byte_size",
        "_dropped",
        "_total_appended",
    )

    def __init__(self, max_records: int = 20_000, max_bytes: int = 4 * 1024 * 1024) -> None:
        if max_records < 1:
            raise ValueError(f"max_records must be >= 1, got {max_records!r}")
        if max_bytes < 1:
            raise ValueError(f"max_bytes must be >= 1, got {max_bytes!r}")
        self._records: deque[StreamRecord] = deque()
        self._max_records = max_records
        self._max_bytes = max_bytes
        self._byte_size = 0
        self._dropped = 0
        self._total_appended = 0

    def append(self, records: Sequence[StreamRecord]) -> int:
        """Add ``records`` and trim the oldest ones to stay within the limits.

        Returns how many records were removed by this call.
        """
        for record in records:
            self._records.append(record)
            self._byte_size += record.length
            self._total_appended += 1

        removed = 0
        while self._records and (
            len(self._records) > self._max_records or self._byte_size > self._max_bytes
        ):
            evicted = self._records.popleft()
            self._byte_size -= evicted.length
            self._dropped += 1
            removed += 1
        return removed

    @property
    def records(self) -> tuple[StreamRecord, ...]:
        """Snapshot of the buffered records, oldest first (safe to iterate)."""
        return tuple(self._records)

    def clear(self) -> None:
        """Drop every buffered record. The cumulative counters are kept."""
        self._records.clear()
        self._byte_size = 0

    @property
    def dropped(self) -> int:
        """Total records evicted by trimming since creation."""
        return self._dropped

    @property
    def total_appended(self) -> int:
        """Total records ever appended (trimmed or not)."""
        return self._total_appended

    @property
    def byte_size(self) -> int:
        """Sum of ``record.length`` over the currently buffered records."""
        return self._byte_size

    def __len__(self) -> int:
        return len(self._records)
