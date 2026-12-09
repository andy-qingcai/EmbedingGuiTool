"""The transfer objects check their shape where they are built, not where they are read."""

from __future__ import annotations

from array import array

import pytest

from egt.tools.plot.application.dtos import RawChunk, RowBatch
from egt.tools.plot.domain.errors import StoreError


def batch(series: tuple[str, ...], values: tuple[array, ...], count: int) -> RowBatch:
    return RowBatch(0, series, array("q", range(count)), values)


class TestRowBatch:
    def test_one_value_array_per_series_of_the_rows_length(self) -> None:
        rows = batch(("a", "b"), (array("d", [1.0, 2.0]), array("d", [3.0, 4.0])), 2)
        assert len(rows) == 2

    def test_a_missing_value_array_is_refused(self) -> None:
        with pytest.raises(StoreError, match="2 series names for 1 value arrays"):
            batch(("a", "b"), (array("d", [1.0, 2.0]),), 2)

    def test_a_short_value_array_is_refused(self) -> None:
        with pytest.raises(StoreError, match="series 'b' has 1 values for 2 rows"):
            batch(("a", "b"), (array("d", [1.0, 2.0]), array("d", [3.0])), 2)

    def test_an_empty_batch_is_well_formed(self) -> None:
        assert len(batch((), (), 0)) == 0


def test_a_raw_chunk_is_as_long_as_its_data() -> None:
    assert len(RawChunk("s1", 0, b"abc")) == 3
