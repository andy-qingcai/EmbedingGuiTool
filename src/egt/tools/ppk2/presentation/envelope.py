"""Display stage, segment 1: envelope extraction from sample batches (no Qt).

Turns the firehose of samples (100 kSa/s, hours of it) into something a
``QPainter`` can draw: one :class:`Bucket` per fixed run of samples holding the
``(min, max)`` of its currents. Min/max is what keeps single-sample spikes
visible: a 8 A spike lasting 10 µs dominates the max of its bucket no matter
how calm the neighbours are, so zooming out never smooths it away.

Buckets form a ring: beyond ``max_buckets`` (~100 s of data at the default
50 samples/bucket) the oldest buckets are evicted and counted in ``dropped``.
Trimming only affects the *display*: the capture on disk keeps everything.

All-NaN buckets (the device reported every sample in the run as lost) become
*gap buckets* (``min_ua is None``); the chart paints them as grey markers.
"""

from __future__ import annotations

import math
from collections import deque
from dataclasses import dataclass

from egt.tools.ppk2.application.dtos import SampleBatch


@dataclass(frozen=True, slots=True)
class Bucket:
    """One envelope column: the (min, max) of a fixed run of samples.

    ``start_index`` is the sample index of the run's first sample, so
    ``start_index / SAMPLE_RATE_HZ`` is its time relative to the measurement
    start. ``min_ua is None`` marks a gap: the whole run was reported lost.
    """

    start_index: int
    min_ua: float | None
    max_ua: float | None

    @property
    def is_gap(self) -> bool:
        return self.min_ua is None

    @property
    def mid_ua(self) -> float | None:
        if self.min_ua is None or self.max_ua is None:
            return None
        return (self.min_ua + self.max_ua) / 2.0


class EnvelopeBuffer:
    """Ring of per-bucket (start_index, min, max) rows built from batches.

    Batches must arrive in stream order (monotonically growing
    ``start_index``); a backward index raises :class:`ValueError`. A forward
    jump (a whole batch vanished, e.g. dropped by the display bridge) is
    tolerated: every fully skipped bucket is synthesised as a gap bucket so
    the ring stays contiguous and window lookups stay O(1).
    """

    __slots__ = (
        "_bucket_samples",
        "_max_buckets",
        "_buckets",
        "_first_start",
        "_dropped",
        "_latest",
        "_next_index",
        "_open_start",
        "_open_min",
        "_open_max",
        "_open_count",
    )

    def __init__(self, bucket_samples: int = 50, max_buckets: int = 200_000) -> None:
        if bucket_samples < 1:
            raise ValueError(f"bucket_samples must be >= 1, got {bucket_samples!r}")
        if max_buckets < 1:
            raise ValueError(f"max_buckets must be >= 1, got {max_buckets!r}")
        self._bucket_samples = int(bucket_samples)
        self._max_buckets = int(max_buckets)
        self._buckets: deque[Bucket] = deque()
        self._first_start: int | None = None  # start index of buckets[0] (ring origin)
        self._dropped = 0
        self._latest = -1  # sample index of the newest appended sample
        self._next_index: int | None = None  # next expected stream position
        self._open_start: int | None = None  # tail bucket not yet sealed
        self._open_min: float | None = None
        self._open_max: float | None = None
        self._open_count = 0

    # ---- ingestion -------------------------------------------------------------

    def append(self, batch: SampleBatch) -> None:
        """Fold one batch into the envelope. NaN samples are ignored.

        A restart of the index space (a fresh measurement reusing the buffer)
        is the caller's concern: call :meth:`clear` first, else the backward
        index raises.
        """
        if not len(batch.current_ua):
            return
        start = int(batch.start_index)
        if self._next_index is None:
            self._next_index = start
        elif start < self._next_index:
            raise ValueError(
                f"non-monotonic append: start_index {start} < next expected {self._next_index}"
            )
        elif start > self._next_index:
            self._skip_forward(start)
        index = start
        for value in batch.current_ua:
            self._add(index, value)
            index += 1
        self._next_index = index

    def _add(self, index: int, value: float) -> None:
        bucket_start = index - index % self._bucket_samples
        if bucket_start != self._open_start:
            self._seal_open()
            self._open_start = bucket_start
            self._open_min = None
            self._open_max = None
            self._open_count = 0
        self._open_count += 1
        if not math.isnan(value):
            if self._open_min is None or value < self._open_min:
                self._open_min = value
            if self._open_max is None or value > self._open_max:
                self._open_max = value
        self._latest = index
        if self._open_count >= self._bucket_samples:
            self._seal_open()  # complete run: seal eagerly so the ring limit is exact

    def _skip_forward(self, start: int) -> None:
        """The stream jumped: synthesise gap buckets for fully skipped runs.

        Buckets only partially covered by the hole are left to the incoming
        data (they become partial buckets); the invisible remainder is a
        display-level limitation, never a data loss (the capture keeps all).
        """
        if self._open_start is not None:
            frontier = self._open_start + self._bucket_samples
            if start < frontier:
                return  # the hole is inside the open bucket: nothing to synthesise
            self._seal_open()
        else:
            frontier = self._next_index or 0
        position = frontier
        while position + self._bucket_samples <= start:
            self._push(Bucket(position, None, None))
            position += self._bucket_samples

    def _seal_open(self) -> None:
        if self._open_start is None:
            return
        self._push(Bucket(self._open_start, self._open_min, self._open_max))
        self._open_start = None
        self._open_min = None
        self._open_max = None
        self._open_count = 0

    def _push(self, bucket: Bucket) -> None:
        if len(self._buckets) >= self._max_buckets:
            self._buckets.popleft()
            self._dropped += 1
        self._buckets.append(bucket)
        if self._first_start is None:
            self._first_start = bucket.start_index

    # ---- queries ---------------------------------------------------------------

    @property
    def buckets(self) -> tuple[Bucket, ...]:
        """All buckets, oldest first; the (possibly partial) tail included."""
        sealed = tuple(self._buckets)
        if self._open_start is not None:
            sealed += (Bucket(self._open_start, self._open_min, self._open_max),)
        return sealed

    def window(self, start_index: int, end_index: int) -> list[Bucket]:
        """Buckets overlapping ``[start_index, end_index)`` (sample indices)."""
        if end_index <= start_index:
            return []
        result: list[Bucket] = []
        if self._buckets and self._first_start is not None:
            aligned = (int(start_index) // self._bucket_samples) * self._bucket_samples
            position = (aligned - self._first_start) // self._bucket_samples
            position = max(0, position)
            while position < len(self._buckets):
                bucket = self._buckets[position]
                if bucket.start_index >= end_index:
                    break
                if bucket.start_index + self._bucket_samples > start_index:
                    result.append(bucket)
                position += 1
        if (
            self._open_start is not None
            and self._open_start < end_index
            and self._open_start + self._bucket_samples > start_index
        ):
            result.append(Bucket(self._open_start, self._open_min, self._open_max))
        return result

    def bucket_at(self, index: int) -> Bucket | None:
        """The bucket covering sample ``index``, or ``None`` when out of the ring."""
        bucket_start = (int(index) // self._bucket_samples) * self._bucket_samples
        if self._open_start == bucket_start:
            return Bucket(bucket_start, self._open_min, self._open_max)
        if self._first_start is None:
            return None
        position = (bucket_start - self._first_start) // self._bucket_samples
        if 0 <= position < len(self._buckets):
            bucket = self._buckets[position]
            return bucket if bucket.start_index == bucket_start else None
        return None

    @property
    def bucket_samples(self) -> int:
        return self._bucket_samples

    @property
    def max_buckets(self) -> int:
        return self._max_buckets

    @property
    def latest_index(self) -> int:
        """Sample index of the newest sample, ``-1`` when empty."""
        return self._latest

    @property
    def first_index(self) -> int | None:
        """Sample index of the oldest retained bucket, ``None`` when empty."""
        if self._buckets:
            return self._buckets[0].start_index
        if self._open_start is not None:
            return self._open_start
        return None

    @property
    def dropped(self) -> int:
        """Buckets evicted by the ring limit since creation (cumulative)."""
        return self._dropped

    def __len__(self) -> int:
        return len(self._buckets) + (1 if self._open_start is not None else 0)

    def clear(self) -> None:
        """Drop every bucket (e.g. a measurement restarted). ``dropped`` stays."""
        self._buckets.clear()
        self._first_start = None
        self._latest = -1
        self._next_index = None
        self._open_start = None
        self._open_min = None
        self._open_max = None
        self._open_count = 0
