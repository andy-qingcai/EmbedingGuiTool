"""The data transfer objects: a frame holds exactly rows x cols values; the snapshots start
empty and honest."""

from __future__ import annotations

import math
from array import array

import pytest

from egt.tools.heatmap.application.dtos import (
    FrameData,
    FrameNotice,
    HeatmapSnapshot,
    RawChunk,
    SourceInfo,
    SourceKind,
)
from egt.tools.heatmap.domain.errors import StoreError
from egt.tools.heatmap.domain.spec import FrameSpec

NAN = math.nan


def frame(**changes: object) -> FrameData:
    fields: dict[str, object] = {
        "index": 3,
        "timestamp_ns": 1_000,
        "rows": 2,
        "cols": 2,
        "cells": array("d", [1.0, 2.0, 3.0, 4.0]),
        "minimum": 1.0,
        "maximum": 4.0,
    }
    fields.update(changes)
    return FrameData(**fields)  # type: ignore[arg-type]


class TestFrameData:
    def test_a_frame_holds_rows_times_cols_values(self) -> None:
        made = frame()
        assert (made.index, made.timestamp_ns, made.rows, made.cols) == (3, 1_000, 2, 2)
        assert (made.minimum, made.maximum, made.after_gap) == (1.0, 4.0, False)
        assert len(made) == 4

    @pytest.mark.parametrize("cells", [array("d"), array("d", [1.0]), array("d", [1.0] * 5)])
    def test_any_other_number_of_values_is_a_contract_violation(self, cells: array) -> None:
        with pytest.raises(StoreError, match="2 x 2"):
            frame(cells=cells)

    @pytest.mark.parametrize(("rows", "cols"), [(0, 4), (2, -1), (2.0, 2), (True, 4), ("2", 2)])
    def test_a_shape_that_is_not_two_counts_is_a_contract_violation(
        self, rows: object, cols: object
    ) -> None:
        with pytest.raises(StoreError, match="frame shape"):
            frame(rows=rows, cols=cols)

    def test_nan_values_are_carried_as_they_are(self) -> None:
        made = frame(cells=array("d", [NAN, 2.0, NAN, 4.0]), minimum=2.0, maximum=4.0)
        assert math.isnan(made.cells[0]) and made.cells[3] == 4.0

    def test_a_frame_with_no_finite_value_has_no_range(self) -> None:
        made = frame(cells=array("d", [NAN] * 4), minimum=None, maximum=None)
        assert made.minimum is None and made.maximum is None


class TestRawChunk:
    def test_the_length_is_the_byte_count(self) -> None:
        assert len(RawChunk("s1", 5, b"\x01\x02\x03")) == 3
        assert len(RawChunk("s1", 5, b"")) == 0

    def test_a_chunk_may_hold_any_bytes(self) -> None:
        assert RawChunk("s1", 5, b"\xff\x00\r\n").data == b"\xff\x00\r\n"


class TestSnapshot:
    def test_a_snapshot_starts_empty(self) -> None:
        snapshot = HeatmapSnapshot(revision=0)
        assert (snapshot.source, snapshot.owned, snapshot.spec) == (None, False, FrameSpec())
        assert (snapshot.total, snapshot.first_index, snapshot.retained) == (0, 0, 0)
        assert (snapshot.dropped_frames, snapshot.gaps, snapshot.skipped_bytes) == (0, 0, 0)
        assert (snapshot.dropped_chunks, snapshot.sources, snapshot.loading) == (0, (), False)
        assert snapshot.latest_timestamp_ns is None and snapshot.error is None

    def test_the_source_kinds(self) -> None:
        assert (SourceKind.SERIAL.value, SourceKind.FILE.value) == ("serial", "file")

    def test_a_source_says_whether_it_is_alive_and_why_not(self) -> None:
        alive = SourceInfo("s1", SourceKind.SERIAL, "传感器", is_open=True)
        gone = SourceInfo("s1", SourceKind.SERIAL, "传感器", is_open=False, error="设备已断开")
        assert alive.error is None and gone.error == "设备已断开"


class TestFrameNotice:
    def test_a_notice_only_names_indices(self) -> None:
        notice = FrameNotice(first_index=0, latest=41, total=42)
        assert (notice.first_index, notice.latest, notice.total) == (0, 41, 42)
