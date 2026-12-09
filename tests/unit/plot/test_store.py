"""SeriesStore: rows, gaps, eviction, statistics and the pixel-slot aggregation."""

from __future__ import annotations

import math
import random
from array import array

import pytest

from egt.tools.plot.domain.errors import StoreError
from egt.tools.plot.domain.store import MAX_COLUMNS, MAX_SERIES, ColumnStats, SeriesStore

NAN = math.nan
INF = math.inf

Slot = tuple[float, float, float, float, int] | None


def fed(**kwargs: int) -> SeriesStore:
    """A store with three series over four rows (``b`` and ``c`` each miss one)."""
    store = SeriesStore(**kwargs)
    store.extend(
        0,
        [10, 20, 30, 40],
        {
            "a": [1.0, 2.0, 3.0, 4.0],
            "b": [10.0, 20.0, NAN, 40.0],
            "c": [0.0, -1.0, 0.5, NAN],
        },
    )
    return store


def reference_slots(values: list[float], start: int, end: int, columns: int) -> list[Slot]:
    """Slot summaries computed the obvious way, independent of the store."""
    count = end - start
    out: list[Slot] = [None] * columns
    for index in range(start, end):
        value = values[index]
        if not math.isfinite(value):
            continue
        slot = (index - start) * columns // count
        current = out[slot]
        if current is None:
            out[slot] = (value, value, value, value, 1)
        else:
            out[slot] = (
                current[0],
                value,
                min(current[2], value),
                max(current[3], value),
                current[4] + 1,
            )
    return out


class TestShape:
    def test_an_empty_store(self) -> None:
        store = SeriesStore()
        assert (store.first_index, store.latest_index, store.end_index) == (0, None, 0)
        assert (store.row_count, store.dropped_rows, store.gap_rows, store.series) == (0, 0, 0, ())
        assert store.stats("nothing") == ColumnStats(0, None, None, None)
        assert store.aggregate("nothing", 0, 10, 4) == []
        assert store.read(0, 10) == (0, array("q"), [])
        assert store.timestamp_at(0) is None and store.value_at("a", 0) is None

    def test_extend_fills_rows_series_and_timestamps(self) -> None:
        store = fed()
        assert (store.first_index, store.latest_index, store.end_index) == (0, 3, 4)
        assert store.row_count == 4 and store.series == ("a", "b", "c")
        assert [store.value_at("a", i) for i in range(4)] == [1.0, 2.0, 3.0, 4.0]
        assert [store.value_at("b", i) for i in range(4)] == [10.0, 20.0, None, 40.0]
        assert store.timestamp_at(2) == 30
        assert store.value_at("a", 4) is None and store.value_at("a", -1) is None

    def test_append_adds_one_row_at_a_time(self) -> None:
        store = SeriesStore()
        assert store.append(0, 5, {"x": 1.5}) == 1
        assert store.append(1, 6) == 1  # nothing in this row: every series has a gap
        assert store.append(2, 7, {"y": 2.5, "x": 3.5}) == 1
        assert store.series == ("x", "y")
        assert [store.value_at("x", i) for i in range(3)] == [1.5, None, 3.5]
        assert [store.value_at("y", i) for i in range(3)] == [None, None, 2.5]

    def test_read_copies_the_rows_in_series_order(self) -> None:
        start, stamps, columns = fed().read(1, 3)
        assert start == 1
        assert list(stamps) == [20, 30]
        assert [name for name, _ in columns] == ["a", "b", "c"]
        assert [list(values) for _, values in columns[:1]] == [[2.0, 3.0]]
        assert math.isnan(list(columns[1][1])[1]) and list(columns[2][1]) == [-1.0, 0.5]

    def test_constructor_bounds(self) -> None:
        with pytest.raises(ValueError):
            SeriesStore(max_rows=4, bucket_rows=8)
        with pytest.raises(ValueError):
            SeriesStore(bucket_rows=0)
        with pytest.raises(ValueError):
            SeriesStore(bucket_rows=256)

    def test_clear_and_restart(self) -> None:
        store = fed(max_rows=64)
        store.restart_at(1_000)
        assert (store.first_index, store.end_index, store.series) == (1_000, 1_000, ())
        store.extend(1_002, [1], {"a": [9.0]})
        assert store.latest_index == 1_002 and store.gap_rows == 2
        store.clear()
        assert (store.first_index, store.end_index, store.row_count) == (0, 0, 0)


class TestGapsAndErrors:
    def test_a_start_beyond_the_end_becomes_gap_rows(self) -> None:
        store = SeriesStore()
        store.extend(0, [1], {"a": [1.0]})
        added = store.extend(3, [9], {"a": [3.0]})
        assert added == 3  # two gap rows and the new one
        assert store.gap_rows == 2 and store.row_count == 4
        assert [store.value_at("a", i) for i in range(4)] == [1.0, None, None, 3.0]
        assert [store.timestamp_at(i) for i in range(4)] == [1, 9, 9, 9]

    def test_a_start_before_the_end_is_a_contract_violation(self) -> None:
        with pytest.raises(StoreError, match="non-monotonic"):
            fed().extend(2, [1], {"a": [1.0]})

    def test_columns_of_different_lengths_are_a_contract_violation(self) -> None:
        with pytest.raises(StoreError, match="values for"):
            SeriesStore().extend(0, [1, 2], {"a": [1.0]})

    def test_an_empty_extend_adds_nothing(self) -> None:
        store = fed()
        assert store.extend(4, [], {"a": []}) == 0
        assert store.row_count == 4 and store.series == ("a", "b", "c")

    def test_a_gap_larger_than_the_capacity_restarts_the_store(self) -> None:
        store = fed(max_rows=32)
        assert store.extend(1_000_000, [2], {"a": [2.0]}) == 1
        assert (store.first_index, store.latest_index, store.row_count) == (1_000_000, 1_000_000, 1)
        assert store.dropped_rows == 4 and store.gap_rows == 0

    def test_a_series_appearing_later_is_backfilled_with_gaps(self) -> None:
        store = SeriesStore()
        store.extend(0, [1, 2], {"a": [1.0, 2.0]})
        store.extend(2, [3], {"b": [5.0], "a": [3.0]})
        assert store.series == ("a", "b")
        assert [store.value_at("b", i) for i in range(3)] == [None, None, 5.0]
        assert store.stats("b") == ColumnStats(1, 5.0, 5.0, 5.0)

    def test_infinities_are_gaps_too(self) -> None:
        store = SeriesStore()
        store.extend(0, [1, 2], {"a": [INF, -INF]})
        assert store.stats("a") == ColumnStats(0, None, None, None)
        assert store.aggregate("a", 0, 2, 2) == [None, None]

    def test_an_empty_read_clips_its_start_to_the_first_retained_row(self) -> None:
        # The caller loops from the start it is given: told a start that was
        # evicted, it would ask for the same empty range again and again.
        store = SeriesStore(max_rows=16, bucket_rows=8)
        store.extend(0, list(range(24)), {"a": [float(index) for index in range(24)]})
        assert store.first_index == 8
        for start, end in ((0, 8), (5, 7), (3, 3)):
            first, timestamps, columns = store.read(start, end)
            assert (first, len(timestamps), columns) == (8, 0, [])

    def test_adding_a_known_series_again_changes_nothing(self) -> None:
        store = fed()
        store.add_series("a")
        store.add_series("d")
        assert store.series == ("a", "b", "c", "d")
        assert [store.value_at("d", i) for i in range(4)] == [None] * 4


class TestStats:
    def test_count_min_max_and_last_valid_value(self) -> None:
        store = fed()
        assert store.stats("a") == ColumnStats(4, 1.0, 4.0, 4.0)
        assert store.stats("b") == ColumnStats(3, 10.0, 40.0, 40.0)
        assert store.stats("c") == ColumnStats(3, -1.0, 0.5, 0.5)  # last valid, not last row

    def test_a_series_without_one_valid_value(self) -> None:
        store = SeriesStore()
        store.extend(0, [1, 2], {"a": [NAN, NAN]})
        assert store.stats("a") == ColumnStats(0, None, None, None)

    def test_statistics_follow_the_retained_rows_after_evictions(self) -> None:
        store = SeriesStore(max_rows=64, bucket_rows=8)
        values = [float((i * 37) % 101) for i in range(300)]
        store.extend(0, list(range(300)), {"a": values, "b": [NAN] * 300})
        kept = values[store.first_index :]
        assert store.stats("a") == ColumnStats(len(kept), min(kept), max(kept), kept[-1])
        assert store.stats("b") == ColumnStats(0, None, None, None)

    def test_values_in_one_bucket_update_min_and_max(self) -> None:
        store = SeriesStore(bucket_rows=4)
        store.extend(0, [1, 2, 3], {"a": [5.0, 2.0, 9.0]})
        assert store.stats("a") == ColumnStats(3, 2.0, 9.0, 9.0)


class TestEviction:
    def test_one_big_append_ends_under_the_capacity(self) -> None:
        store = SeriesStore(max_rows=64, bucket_rows=8)
        store.extend(0, list(range(100)), {"a": [float(i) for i in range(100)]})
        assert store.row_count == 60 and store.first_index == 40
        assert store.dropped_rows == 40 and store.latest_index == 99
        assert store.value_at("a", 40) == 40.0 and store.value_at("a", 39) is None

    def test_row_by_row_the_ring_stays_under_the_capacity(self) -> None:
        store = SeriesStore(max_rows=64, bucket_rows=8)
        for index in range(300):
            store.append(index, index, {"a": float(index)})
            assert store.row_count <= 64
        assert store.row_count >= 57 and store.latest_index == 299
        assert store.dropped_rows == 300 - store.row_count
        assert store.first_index % 8 == 0  # bucket-aligned

    def test_every_series_stays_exact_through_evictions_and_a_late_series(self) -> None:
        store = SeriesStore(max_rows=40, bucket_rows=8)
        history: dict[str, list[float]] = {"a": [], "b": []}
        for index in range(90):
            history["a"].append(float(index))
            history["b"].append(float(index * 2) if index % 3 else NAN)
            if index == 30:
                history["c"] = [NAN] * 30  # joins late: its earlier rows are gaps
            if "c" in history:
                history["c"].append(float(index))
            columns = {name: values[index] for name, values in history.items()}
            store.append(index, index, columns)
        first, end = store.first_index, store.end_index
        for name, values in history.items():
            assert store.aggregate(name, first, end, 7) == reference_slots(values, first, end, 7)
        kept = history["c"][first:]
        assert store.stats("c") == ColumnStats(len(kept), min(kept), max(kept), kept[-1])


class TestAggregate:
    @pytest.mark.parametrize("name", ["a", "b", "c"])
    def test_one_slot_per_row_is_exact_including_gaps(self, name: str) -> None:
        store = fed()
        values = [store.value_at(name, i) for i in range(4)]
        assert store.aggregate(name, 0, 4, 4) == reference_slots(
            [v if v is not None else NAN for v in values], 0, 4, 4
        )
        assert store.aggregate("b", 0, 4, 4)[2] is None
        assert store.aggregate("c", 0, 4, 4)[3] is None

    def test_two_rows_per_slot(self) -> None:
        store = fed()
        assert store.aggregate("a", 0, 4, 2) == [
            (1.0, 2.0, 1.0, 2.0, 2),
            (3.0, 4.0, 3.0, 4.0, 2),
        ]
        assert store.aggregate("b", 0, 4, 2) == [
            (10.0, 20.0, 10.0, 20.0, 2),
            (40.0, 40.0, 40.0, 40.0, 1),
        ]

    def test_more_slots_than_rows_leave_them_empty(self) -> None:
        assert fed().aggregate("a", 0, 4, 8)[:4] == [
            (1.0, 1.0, 1.0, 1.0, 1),
            None,
            (2.0, 2.0, 2.0, 2.0, 1),
            None,
        ]

    def test_the_range_is_clipped_to_what_is_retained(self) -> None:
        store = fed()
        assert store.aggregate("a", -5, 100, 2) == [
            (1.0, 2.0, 1.0, 2.0, 2),
            (3.0, 4.0, 3.0, 4.0, 2),
        ]
        assert store.aggregate("a", 2, 4, 2) == [
            (3.0, 3.0, 3.0, 3.0, 1),
            (4.0, 4.0, 4.0, 4.0, 1),
        ]

    @pytest.mark.parametrize(
        ("start", "end", "columns"), [(4, 4, 4), (3, 1, 4), (0, 4, 0), (0, 4, -3)]
    )
    def test_empty_ranges_and_non_positive_slot_counts(
        self, start: int, end: int, columns: int
    ) -> None:
        assert fed().aggregate("a", start, end, columns) == []

    def test_the_slot_count_is_capped(self) -> None:
        assert len(fed().aggregate("a", 0, 4, MAX_COLUMNS * 2)) == MAX_COLUMNS

    @pytest.mark.parametrize("columns", [1, 2, 3, 7, 50, 400])
    @pytest.mark.parametrize(("start", "end"), [(0, 2000), (13, 1990), (400, 433), (1990, 2000)])
    def test_slots_are_exact_on_the_row_path_and_the_bucket_path(
        self, start: int, end: int, columns: int
    ) -> None:
        """With 8-row buckets a 2000-row range takes the bucket path for every slot
        count here, a 33-row or 10-row range the row path (or a mix of both)."""
        rng = random.Random(7)
        values = [rng.uniform(-100, 100) if rng.random() > 0.1 else NAN for _ in range(2000)]
        store = SeriesStore(bucket_rows=8)
        store.extend(0, list(range(2000)), {"v": values})
        assert store.aggregate("v", start, end, columns) == reference_slots(
            values, start, end, columns
        )

    @pytest.mark.parametrize(
        ("bucket_rows", "start", "end", "columns"),
        [
            (8, 0, 1500, 300),
            (8, 0, 1500, 37),
            (8, 701, 709, 5),
            (8, 0, 1500, 1),
            (16, 3, 1497, 23),
            (255, 0, 1500, 2),  # row path: 1500 < 2 * 255 * 2
            (1, 0, 1500, 911),  # buckets of one row
        ],
    )
    def test_against_the_reference_for_several_bucket_sizes(
        self, bucket_rows: int, start: int, end: int, columns: int
    ) -> None:
        rng = random.Random(2026)
        values = [rng.uniform(-5, 5) if rng.random() > 0.05 else NAN for _ in range(1500)]
        store = SeriesStore(bucket_rows=bucket_rows)
        store.extend(0, list(range(1500)), {"v": values})
        assert store.aggregate("v", start, end, columns) == reference_slots(
            values, start, end, columns
        )

    @pytest.mark.parametrize(
        ("rows", "gap_rows", "columns", "expected"),
        [
            # the gap buckets end the slot: folded, they would make the last value NaN
            (32, (24, 32), 1, [(1.0, 1.0, 1.0, 1.0, 24)]),
            # the gap buckets are a slot of their own: folded, they would be a column of NaNs
            (
                64,
                (16, 32),
                4,
                [(1.0, 1.0, 1.0, 1.0, 16), None] + [(1.0, 1.0, 1.0, 1.0, 16)] * 2,
            ),
        ],
        ids=["gap-last", "gap-alone"],
    )
    def test_whole_buckets_of_gaps_leave_no_trace_on_the_bucket_path(
        self, rows: int, gap_rows: tuple[int, int], columns: int, expected: list[Slot]
    ) -> None:
        # Whole 8-row buckets are all gaps. Folded from the summaries they must
        # leave no trace: read row by row they contribute nothing.
        values = [1.0] * rows
        values[gap_rows[0] : gap_rows[1]] = [NAN] * (gap_rows[1] - gap_rows[0])
        store = SeriesStore(bucket_rows=8)
        store.extend(0, list(range(rows)), {"v": values})
        slots = store.aggregate("v", 0, rows, columns)
        assert rows >= 2 * store.bucket_rows * columns  # the summaries are what is read
        assert slots == expected
        assert slots == reference_slots(values, 0, rows, columns)

    def test_a_slot_with_a_spike_keeps_its_extremes(self) -> None:
        store = SeriesStore()
        values = [0.0] * 1000
        values[777] = 1234.0
        values[778] = -999.0
        store.extend(0, list(range(1000)), {"v": values})
        slots = store.aggregate("v", 0, 1000, 10)
        assert slots[7] == (0.0, 0.0, -999.0, 1234.0, 100)


class TestSeriesLimit:
    """The store takes at most ``max_series`` series: each one is a column over every row."""

    def test_series_past_the_limit_are_refused_and_their_values_counted(self) -> None:
        store = SeriesStore(max_series=2)
        added = store.extend(
            0, [1, 2], {"a": [1.0, NAN], "b": [NAN, 2.0], "c": [3.0, 4.0], "d": [NAN, 7.0]}
        )
        assert added == 2  # the rows arrive all the same
        assert store.series == ("a", "b")
        assert store.series_full is True
        assert store.undrawn_values == 3  # c twice and d once: a gap is not a value
        assert store.value_at("c", 0) is None and store.value_at("d", 1) is None
        assert [name for name, _column in store.read(0, 2)[2]] == ["a", "b"]

    def test_nothing_is_refused_while_there_is_room(self) -> None:
        store = SeriesStore(max_series=3)
        columns = {name: [1.0, 2.0, 3.0] for name in "abc"}
        store.extend(0, [1, 2, 3], columns)
        store.extend(3, [4], {name: [4.0] for name in "cba"})  # the known series go on
        assert store.series == ("a", "b", "c")
        assert store.series_full is False and store.undrawn_values == 0

    def test_a_known_series_goes_on_while_a_new_one_is_refused(self) -> None:
        store = SeriesStore(max_series=2)
        store.extend(0, [1], {"a": [1.0], "b": [2.0]})
        assert store.extend(1, [2], {"b": [5.0], "c": [6.0]}) == 1
        assert store.value_at("b", 1) == 5.0 and store.value_at("c", 1) is None
        assert store.undrawn_values == 1

    def test_a_series_refused_once_stays_refused_while_the_rows_go_on(self) -> None:
        # Evicting rows frees row memory, not a series' column: the series on
        # show must not change under the user's eyes as the ring turns.
        store = SeriesStore(max_rows=16, bucket_rows=8, max_series=1)
        store.extend(0, list(range(40)), {"a": [1.0] * 40, "b": [2.0] * 40})
        assert store.dropped_rows > 0
        assert store.series == ("a",) and store.series_full is True
        assert store.undrawn_values == 40

    def test_clear_forgets_the_refusal(self) -> None:
        store = SeriesStore(max_series=1)
        store.extend(0, [1], {"a": [1.0], "b": [2.0]})
        store.clear()
        assert store.series_full is False and store.undrawn_values == 0
        store.extend(0, [1], {"b": [2.0]})  # the next stream may start with any series
        assert store.series == ("b",) and store.undrawn_values == 0

    def test_the_default_limit_is_thirty_two(self) -> None:
        assert SeriesStore().max_series == MAX_SERIES == 32

    @pytest.mark.parametrize("max_series", [0, -1])
    def test_the_limit_must_be_positive(self, max_series: int) -> None:
        with pytest.raises(ValueError, match="max_series"):
            SeriesStore(max_series=max_series)
