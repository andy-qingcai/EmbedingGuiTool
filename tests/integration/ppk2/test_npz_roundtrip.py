"""Integration: capture write -> read round trip on real files.

The npz must stay byte-compatible with the verified ``ppk2_mcp`` layout
(``meta`` JSON string / ``current_ua`` float32 / ``logic`` uint8), so its
offline analysis tools can read EGT captures directly.
"""

from __future__ import annotations

import json
from array import array
from pathlib import Path

import numpy as np
import pytest

from egt.shared.clock import ManualClock
from egt.tools.ppk2.application.dtos import SampleBatch
from egt.tools.ppk2.domain.model import CaptureMeta
from egt.tools.ppk2.infrastructure.npz_capture import (
    NpzCaptureRepository,
    read_capture,
)

_NPZ_KEYS = {"meta", "current_ua", "logic"}


def _meta(cid: str = "roundtrip_a") -> CaptureMeta:
    return CaptureMeta(
        capture_id=cid,
        mode="AMPERE",
        vdd_mv=5000,
        sample_rate=100_000.0,
        n_samples=0,
        started_at=1_700_000_000.0,
        duration_s=0.0,
        missed_samples=0,
        calibrated=False,
        hw_code=45299,
    )


def _write_capture(repo: NpzCaptureRepository) -> Path:
    writer = repo.start(_meta())
    writer.append(
        SampleBatch(
            0,
            array("f", [0.0, 1.5, float("nan"), -3.25, 1234.5, 0.009]),
            bytes([1, 0, 1, 0, 1, 0]),
            1,
            0,
        )
    )
    writer.append(SampleBatch(6, array("f", [42.0, float("nan")]), b"\xc3\x3c", 1, 1))
    writer.update_meta(missed_samples=2, duration_s=8 / 100_000.0)
    return writer.finalize()


def test_roundtrip_arrays_are_element_wise_identical(tmp_path: Path) -> None:
    repo = NpzCaptureRepository(tmp_path / "sessions", clock=ManualClock())
    path = _write_capture(repo)
    meta, currents, logic = read_capture(path)

    ref_currents = np.asarray(
        array("f", [0.0, 1.5, float("nan"), -3.25, 1234.5, 0.009, 42.0, float("nan")]),
        dtype=np.float32,
    )
    ref_logic = np.frombuffer(
        bytes([1, 0, 1, 0, 1, 0]) + b"\xc3\x3c", dtype=np.uint8
    )
    assert currents.dtype == np.float32
    assert logic.dtype == np.uint8
    assert (np.isnan(currents) == np.isnan(ref_currents)).all()
    assert (
        currents[~np.isnan(currents)] == ref_currents[~np.isnan(ref_currents)]
    ).all()
    assert np.array_equal(logic, ref_logic)
    # NaN counts as a "lost sample" slot; missed_samples stays caller-owned
    assert meta.n_samples == 8
    assert meta.missed_samples == 2
    assert meta.mode == "AMPERE"
    assert meta.hw_code == 45299
    assert meta.path == str(path)


def test_npz_key_set_and_dtypes_exactly_match_ppk2_mcp(tmp_path: Path) -> None:
    repo = NpzCaptureRepository(tmp_path / "sessions", clock=ManualClock())
    path = _write_capture(repo)
    with np.load(path, allow_pickle=False) as archive:
        assert set(archive.files) == _NPZ_KEYS
        assert archive["current_ua"].dtype == np.float32
        assert archive["logic"].dtype == np.uint8
        # ppk2_mcp's offline loader does exactly this:
        meta = CaptureMeta(**json.loads(str(archive["meta"])))
    assert meta.capture_id == "roundtrip_a"
    assert meta.sample_rate == pytest.approx(100_000.0)
    assert meta.vdd_mv == 5000


def test_abort_keeps_recoverable_spool_records(tmp_path: Path) -> None:
    repo = NpzCaptureRepository(tmp_path / "sessions", clock=ManualClock())
    writer = repo.start(_meta("roundtrip_b"))
    writer.append(SampleBatch(0, array("f", [7.5, 8.5]), b"\x01\x02", 0, 0))
    writer.abort()
    spool = writer.spool_path
    assert spool.exists()
    records = np.fromfile(spool, dtype=[("current_ua", "<f4"), ("logic", "u1")])
    assert records["current_ua"].tolist() == [7.5, 8.5]
    assert records["logic"].tolist() == [1, 2]


def test_two_captures_land_in_one_run_dir(tmp_path: Path) -> None:
    repo = NpzCaptureRepository(tmp_path / "sessions", clock=ManualClock())
    writer_a = repo.start(_meta("roundtrip_a"))
    path_a = writer_a.finalize()
    writer_b = repo.start(_meta("roundtrip_b"))
    path_b = writer_b.finalize()
    assert path_a.parent == path_b.parent == repo.run_dir
    assert read_capture(path_a)[0].capture_id == "roundtrip_a"
    assert read_capture(path_b)[0].capture_id == "roundtrip_b"
