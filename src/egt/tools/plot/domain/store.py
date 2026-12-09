"""The bounded series store of the plot tool: rows of named numbers, indexed by position.

PROCESSING output lands here. One row is one parsed line (or frame) at a
monotonic integer index counting from the start of the source; each series
holds one ``float`` per row (``NaN`` = no value in that row). The store is a
ring: past ``max_rows`` the oldest rows are dropped and counted, never silently.
It also takes at most ``max_series`` series (``MAX_SERIES`` by default), for the
same reason: a value of a series beyond them is counted (:attr:`undrawn_values`)
and never stored.

Two instances exist in a running tool - the worker's authoritative one and the
display's copy - and each is owned by one thread (no locks inside).

So that a chart can draw hundreds of thousands of rows per series without
walking them all, every series also keeps per-bucket summaries (``bucket_rows``
rows each: first, last, min, max and how many of them were valid), maintained in
O(1) as rows arrive. :meth:`SeriesStore.aggregate` folds them into pixel columns.
"""

from __future__ import annotations

import math
from array import array
from collections.abc import Mapping, Sequence
from dataclasses import dataclass

from egt.tools.plot.domain.errors import StoreError

#: Slots a chart may ask for at most (:meth:`SeriesStore.aggregate` clips to it).
MAX_COLUMNS = 4000
#: Largest ``bucket_rows`` (bucket counts are stored in one byte).
MAX_BUCKET_ROWS = 255
#: Most series one store holds by default. Every series is a column over every
#: retained row, so the number of series bounds the memory as much as the number
#: of rows does: a device that prints a new key name on every line (an id, a
#: timestamp) would otherwise open a series per line, none of them ever closed.
MAX_SERIES = 32

_NAN = math.nan
_INF = math.inf

#: One pixel column of one series: ``(first, last, min, max, count)`` over the
#: valid values mapped to it.
Column = tuple[float, float, float, float, int]


@dataclass(frozen=True, slots=True)
class ColumnStats:
    """Whole-buffer statistics of one series (over the rows still retained)."""

    count: int
    minimum: float | None
    maximum: float | None
    last: float | None


def _is_value(value: float) -> bool:
    """Whether ``value`` is a real sample (neither NaN nor infinite).

    Every comparison with NaN is false, so the chained comparison rejects NaN
    and both infinities in one go.
    """
    return -_INF < value < _INF


class _Series:
    """One series: its values, their bucket summaries and the running statistics."""

    __slots__ = (
        "values",
        "bucket_first",
        "bucket_last",
        "bucket_min",
        "bucket_max",
        "bucket_count",
        "valid",
        "minimum",
        "maximum",
        "last",
        "dirty",
    )

    def __init__(self) -> None:
        self.values = array("d")
        self.bucket_first = array("d")
        self.bucket_last = array("d")
        self.bucket_min = array("d")
        self.bucket_max = array("d")
        self.bucket_count = array("B")
        self.valid = 0
        self.minimum = _NAN
        self.maximum = _NAN
        self.last: float | None = None
        self.dirty = False  # an eviction dropped buckets: min / max / valid are stale

    def open_bucket(self) -> None:
        self.bucket_first.append(_NAN)
        self.bucket_last.append(_NAN)
        self.bucket_min.append(_NAN)
        self.bucket_max.append(_NAN)
        self.bucket_count.append(0)

    def note(self, position: int, value: float) -> None:
        """Fold a valid ``value`` that landed in bucket ``position``."""
        if self.bucket_count[position] == 0:
            self.bucket_first[position] = value
            self.bucket_min[position] = value
            self.bucket_max[position] = value
        elif value < self.bucket_min[position]:
            self.bucket_min[position] = value
        elif value > self.bucket_max[position]:
            self.bucket_max[position] = value
        self.bucket_last[position] = value
        self.bucket_count[position] += 1
        if self.valid == 0 or value < self.minimum:
            self.minimum = value
        if self.valid == 0 or value > self.maximum:
            self.maximum = value
        self.valid += 1
        self.last = value

    def recount(self) -> None:
        """Recompute the statistics an eviction made stale (the newest value survives it)."""
        valid = 0
        minimum = _NAN
        maximum = _NAN
        for position, count in enumerate(self.bucket_count):
            if not count:
                continue
            valid += count
            if not _is_value(minimum) or self.bucket_min[position] < minimum:
                minimum = self.bucket_min[position]
            if not _is_value(maximum) or self.bucket_max[position] > maximum:
                maximum = self.bucket_max[position]
        self.valid = valid
        self.minimum = minimum
        self.maximum = maximum
        self.dirty = False


class SeriesStore:
    """Rows of named numbers at a monotonically growing index, bounded, with summaries."""

    def __init__(
        self, *, max_rows: int = 200_000, bucket_rows: int = 8, max_series: int = MAX_SERIES
    ) -> None:
        if max_rows < bucket_rows:
            raise ValueError(f"max_rows must be >= bucket_rows, got {max_rows!r}")
        if not 1 <= bucket_rows <= MAX_BUCKET_ROWS:
            raise ValueError(f"bucket_rows must be in 1..{MAX_BUCKET_ROWS}, got {bucket_rows!r}")
        if not 1 <= int(max_series):
            raise ValueError(f"max_series must be >= 1, got {max_series!r}")
        self.max_rows = int(max_rows)
        self.bucket_rows = int(bucket_rows)
        self.max_series = int(max_series)
        # Rows dropped per eviction: a bucket-aligned sixteenth of the capacity,
        # so that the O(rows) compaction amortises over many appends.
        self._evict_rows = max(bucket_rows, (max_rows // 16 // bucket_rows) * bucket_rows)
        self._series: dict[str, _Series] = {}
        self._timestamps = array("q")
        self._first_index = 0
        self._next_index = 0
        self._dropped = 0
        self._gap_rows = 0
        self._undrawn = 0
        self._refused = False

    # ---- ingestion -----------------------------------------------------------------

    def clear(self) -> None:
        """Forget every row, series and counter; the next row is index 0 again."""
        self._series.clear()
        self._timestamps = array("q")
        self._first_index = 0
        self._next_index = 0
        self._dropped = 0
        self._gap_rows = 0
        self._undrawn = 0
        self._refused = False

    def restart_at(self, index: int) -> None:
        """Forget everything and let the next appended row be ``index``.

        For a stream that jumped so far ahead that materialising the gap as
        rows would cost more than it shows. Nothing is claimed to be retained.
        """
        self.clear()
        self._first_index = index
        self._next_index = index

    def add_series(self, name: str) -> bool:
        """Make room for a series: its earlier rows (if any) are gaps.

        False once the store holds :attr:`max_series` series and ``name`` is a
        new one: nothing is ever stored under it (counted, see
        :attr:`undrawn_values`).
        """
        if name in self._series:
            return True
        if len(self._series) >= self.max_series:
            return False
        series = _Series()
        if self.row_count:
            series.values = array("d", [_NAN]) * self.row_count
            for _ in range(self._bucket_count()):
                series.open_bucket()
        self._series[name] = series
        return True

    def append(
        self, index: int, timestamp_ns: int, values: Mapping[str, float] | None = None
    ) -> int:
        """One row at ``index``: ``values`` names the series that carry a value."""
        columns = {name: [value] for name, value in (values or {}).items()}
        return self.extend(index, [timestamp_ns], columns)

    def extend(
        self,
        start_index: int,
        timestamps: Sequence[int],
        columns: Mapping[str, Sequence[float]],
    ) -> int:
        """Append rows from ``start_index`` on, given as per-series columns of equal length.

        Returns the number of rows added, gap rows included. A start beyond the
        current end is a *gap*: the skipped indices become NaN rows (counted in
        :attr:`gap_rows`) so later rows keep their true index - unless the gap
        alone exceeds the capacity, in which case the store restarts at the new
        position and counts what it had as dropped. A start before the end
        raises :class:`StoreError`.

        A column that names a series the store cannot take any more
        (:attr:`max_series`) is left out; its values are counted in
        :attr:`undrawn_values` and belong to no series.
        """
        count = len(timestamps)
        for name, column in columns.items():
            if len(column) != count:
                raise StoreError(f"series {name!r} has {len(column)} values for {count} rows")
        if count == 0:
            return 0
        if start_index < self._next_index:
            raise StoreError(
                f"non-monotonic append: start index {start_index} < next {self._next_index}"
            )
        # Checked and committed from here on.
        taken: dict[str, Sequence[float]] = {}
        for name, column in columns.items():
            if self.add_series(name):
                taken[name] = column
            else:
                self._refused = True
                self._undrawn += sum(1 for value in column if _is_value(value))
        gap = start_index - self._next_index
        if gap > self.max_rows:
            gone = self._dropped + self.row_count  # ``restart_at`` clears the counters
            self.restart_at(start_index)
            self._dropped = gone
            gap = 0
        if gap:
            self._push(gap, array("q", [timestamps[0]]) * gap, ())
            self._gap_rows += gap
        self._push(count, timestamps, tuple(taken.items()))
        self._evict_if_full()
        return gap + count

    # ---- shape ----------------------------------------------------------------------

    @property
    def first_index(self) -> int:
        """Index of the oldest row still retained."""
        return self._first_index

    @property
    def latest_index(self) -> int | None:
        """Index of the newest row, or ``None`` when the store is empty."""
        return self._next_index - 1 if self.row_count else None

    @property
    def end_index(self) -> int:
        """One past the newest row: the index the next appended row gets."""
        return self._next_index

    @property
    def row_count(self) -> int:
        """Rows currently retained."""
        return self._next_index - self._first_index

    @property
    def dropped_rows(self) -> int:
        """Rows gone because the ring was full (or the stream jumped ahead)."""
        return self._dropped

    @property
    def gap_rows(self) -> int:
        """Rows that exist only because the stream skipped ahead."""
        return self._gap_rows

    @property
    def series(self) -> tuple[str, ...]:
        """Series names, in order of first appearance."""
        return tuple(self._series)

    @property
    def series_full(self) -> bool:
        """Whether a series was refused because the store holds ``max_series`` already."""
        return self._refused

    @property
    def undrawn_values(self) -> int:
        """Values that came for a refused series: they are in no series, so they are not drawn."""
        return self._undrawn

    # ---- reads ----------------------------------------------------------------------

    def timestamp_at(self, index: int) -> int | None:
        """The wall-clock nanoseconds of row ``index``, or ``None`` if not retained."""
        position = index - self._first_index
        if not 0 <= position < self.row_count:
            return None
        return self._timestamps[position]

    def value_at(self, name: str, index: int) -> float | None:
        """The value of ``name`` at row ``index``; ``None`` for a gap or a dropped row."""
        series = self._series.get(name)
        if series is None:
            return None
        position = index - self._first_index
        if not 0 <= position < len(series.values):
            return None
        value = series.values[position]
        return value if _is_value(value) else None

    def read(self, start_index: int, end_index: int) -> tuple[int, array, list[tuple[str, array]]]:
        """Copy of rows ``[start_index, end_index)`` clipped to what is retained.

        Returns ``(first index read, timestamps, [(name, values), ...])``; an
        empty range reads as ``(clipped start, empty array, [])``.
        """
        start = max(start_index, self._first_index)
        end = min(end_index, self._next_index)
        if end <= start:
            return start, array("q"), []
        lo, hi = start - self._first_index, end - self._first_index
        return (
            start,
            self._timestamps[lo:hi],
            [(name, series.values[lo:hi]) for name, series in self._series.items()],
        )

    def stats(self, name: str) -> ColumnStats:
        """Count, min, max and last valid value of ``name`` over the retained rows."""
        series = self._series.get(name)
        if series is None:
            return ColumnStats(0, None, None, None)
        if series.dirty:
            series.recount()
        if series.valid == 0:
            return ColumnStats(0, None, None, None)
        return ColumnStats(series.valid, series.minimum, series.maximum, series.last)

    def aggregate(
        self, name: str, start_index: int, end_index: int, columns: int
    ) -> list[Column | None]:
        """Fold rows ``[start_index, end_index)`` of ``name`` into ``columns`` slots.

        Slot ``c`` summarises the rows whose position in the range maps to it
        (``(index - start) * columns // count``): ``(first, last, min, max,
        count)`` of the *valid* values among them, or ``None`` when there was
        none (a gap). The range is clipped to what is retained. Rows are read
        one by one when few fall into a slot, and taken from the bucket
        summaries when many do - with the same answer either way: the result is
        exact for the rows of each slot.
        """
        series = self._series.get(name)
        if series is None or columns <= 0:
            return []
        start = max(start_index, self._first_index)
        end = min(end_index, self._next_index)
        count = end - start
        if count <= 0:
            return []
        columns = min(columns, MAX_COLUMNS)
        if count < 2 * self.bucket_rows * columns:
            return self._aggregate_values(series, start, end, columns)
        return self._aggregate_buckets(series, start, end, columns)

    # ---- internals ------------------------------------------------------------------

    def _bucket_count(self) -> int:
        """Buckets touched by the retained rows (the last one may be partial)."""
        if not self.row_count:
            return 0
        bucket_rows = self.bucket_rows
        return (self._next_index - 1) // bucket_rows - self._first_index // bucket_rows + 1

    def _push(
        self,
        count: int,
        timestamps: Sequence[int],
        plan: Sequence[tuple[str, Sequence[float]]],
    ) -> None:
        sources = dict(plan)
        columns = [(series, sources.get(name)) for name, series in self._series.items()]
        bucket_rows = self.bucket_rows
        first_bucket = self._first_index // bucket_rows
        timestamps_out = self._timestamps
        next_index = self._next_index
        for row in range(count):
            index = next_index + row
            timestamps_out.append(timestamps[row])
            position = index // bucket_rows - first_bucket
            for series, source in columns:
                value = _NAN if source is None else source[row]
                series.values.append(value)
                if position == len(series.bucket_count):
                    series.open_bucket()
                if _is_value(value):
                    series.note(position, value)
        self._next_index = next_index + count

    def _evict_if_full(self) -> None:
        """Drop whole ``_evict_rows`` blocks from the front until back under ``max_rows``."""
        excess = self.row_count - self.max_rows
        if excess <= 0:
            return
        step = self._evict_rows
        count = step * -(-excess // step)  # enough whole blocks, so the index stays aligned
        buckets = count // self.bucket_rows
        del self._timestamps[:count]
        for series in self._series.values():
            del series.values[:count]
            del series.bucket_first[:buckets]
            del series.bucket_last[:buckets]
            del series.bucket_min[:buckets]
            del series.bucket_max[:buckets]
            del series.bucket_count[:buckets]
            series.dirty = True
        self._first_index += count
        self._dropped += count

    def _aggregate_values(
        self, series: _Series, start: int, end: int, columns: int
    ) -> list[Column | None]:
        """Slot summaries read straight from the values (few rows per slot)."""
        values = series.values
        base = self._first_index
        count = end - start
        out: list[list[float] | None] = [None] * columns
        for index in range(start, end):
            value = values[index - base]
            if _is_value(value):
                _fold(out, (index - start) * columns // count, value)
        return [_column(acc) for acc in out]

    def _aggregate_buckets(
        self, series: _Series, start: int, end: int, columns: int
    ) -> list[Column | None]:
        """Slot summaries folded from the bucket arrays (many rows per slot).

        A bucket that lies inside one slot is folded in O(1); one that straddles
        a slot boundary has its few rows read instead, so every slot ends up with
        exactly its own rows - the same answer :meth:`_aggregate_values` gives.
        """
        bucket_rows = self.bucket_rows
        count = end - start
        out: list[list[float] | None] = [None] * columns
        first_bucket = self._first_index // bucket_rows
        base = self._first_index
        values = series.values
        for bucket in range(start // bucket_rows, (end - 1) // bucket_rows + 1):
            low = max(start, bucket * bucket_rows)
            high = min(end, (bucket + 1) * bucket_rows)
            slot = (low - start) * columns // count
            position = bucket - first_bucket
            # A bucket is folded in O(1) only when the range holds all of it and
            # it lies inside one slot; otherwise its few rows are read one by one.
            whole = low == bucket * bucket_rows and high == (bucket + 1) * bucket_rows
            if whole and slot == (high - 1 - start) * columns // count:
                bucket_count = series.bucket_count[position]
                if not bucket_count:
                    continue
                acc = out[slot]
                if acc is None:
                    out[slot] = [
                        series.bucket_first[position],
                        series.bucket_last[position],
                        series.bucket_min[position],
                        series.bucket_max[position],
                        float(bucket_count),
                    ]
                else:
                    acc[1] = series.bucket_last[position]
                    if series.bucket_min[position] < acc[2]:
                        acc[2] = series.bucket_min[position]
                    if series.bucket_max[position] > acc[3]:
                        acc[3] = series.bucket_max[position]
                    acc[4] += bucket_count
            else:
                for index in range(low, high):
                    value = values[index - base]
                    if _is_value(value):
                        _fold(out, (index - start) * columns // count, value)
        return [_column(acc) for acc in out]


def _fold(out: list[list[float] | None], slot: int, value: float) -> None:
    """Add one valid ``value`` to slot ``slot``'s accumulator ``[first, last, min, max, count]``."""
    acc = out[slot]
    if acc is None:
        out[slot] = [value, value, value, value, 1.0]
    else:
        acc[1] = value
        if value < acc[2]:
            acc[2] = value
        elif value > acc[3]:
            acc[3] = value
        acc[4] += 1


def _column(acc: list[float] | None) -> Column | None:
    """The ``(first, last, min, max, count)`` tuple behind a slot's accumulator."""
    return None if acc is None else (acc[0], acc[1], acc[2], acc[3], int(acc[4]))
