"""Unit tests of the npz capture repository/writer: spool layout, meta
refreshing, finalize/abort, id validation and the never-overwrite guarantee."""

from __future__ import annotations

import json
import struct
from array import array
from datetime import datetime

import numpy as np
import pytest

from egt.shared.clock import ManualClock
from egt.tools.ppk2.application.dtos import SampleBatch
from egt.tools.ppk2.application.ports import CaptureError
from egt.tools.ppk2.domain.model import CaptureMeta
from egt.tools.ppk2.infrastructure.npz_capture import (
    NPZ_KEYS,
    NpzCaptureRepository,
    read_capture,
    validate_capture_id,
)


def _meta(cid: str = "cap_a", **overrides) -> CaptureMeta:
    fields = dict(
        capture_id=cid,
        mode="AMPERE",
        vdd_mv=3000,
        sample_rate=30000.0,
        n_samples=0,
        started_at=1_700_000_000.0,
        duration_s=0.0,
        missed_samples=1,
        calibrated=False,
        hw_code=45299,
    )
    fields.update(overrides)
    return CaptureMeta(**fields)


def _repo(tmp_path) -> NpzCaptureRepository:
    return NpzCaptureRepository(tmp_path / "sessions", clock=ManualClock())


def _batch(currents, logic) -> SampleBatch:
    return SampleBatch(0, array("f", currents), bytes(logic), 0, 0)


# ------------------------------------------------------------ run dir / spool


def test_start_creates_run_dir_and_spool(tmp_path):
    repo = _repo(tmp_path)
    writer = repo.start(_meta())
    assert repo.run_dir is not None
    assert repo.run_dir.parent == tmp_path / "sessions"
    assert writer.spool_path.exists()
    assert writer.npz_path.parent == repo.run_dir
    assert writer.capture_id == "cap_a"
    assert writer.n_samples == 0
    assert writer.meta.n_samples == 0


def test_run_dir_name_comes_from_the_injected_clock(tmp_path):
    expected = datetime.fromtimestamp(1_700_000_000).strftime("%Y%m%d_%H%M%S")
    repo = _repo(tmp_path)
    repo.start(_meta())
    assert repo.run_dir is not None
    assert repo.run_dir.name == f"ppk2_{expected}"


def test_spool_record_layout_is_fixed_width(tmp_path):
    writer = _repo(tmp_path).start(_meta())
    writer.append(_batch([1.5], [7]))
    raw = writer.spool_path.read_bytes()
    assert len(raw) == 5  # float32 + uint8, one record
    assert raw[:4] == struct.pack("<f", 1.5)
    assert raw[4] == 7


def test_append_updates_meta_counts_on_every_access(tmp_path):
    writer = _repo(tmp_path).start(_meta())
    writer.append(_batch([1.0, 2.0, 3.0], [0, 0, 1]))
    writer.append(_batch([4.0, 5.0, 6.0, 7.0], [1, 1, 0, 0]))
    assert writer.n_samples == 7
    assert writer.meta.n_samples == 7
    # Nominal sample axis, whatever the measured rate says (ppk2_mcp's definition).
    assert writer.meta.sample_rate == 30000.0
    assert writer.meta.duration_s == pytest.approx(7 / 100_000.0)


def test_update_meta_applies_fields_and_rejects_unknown(tmp_path):
    writer = _repo(tmp_path).start(_meta())
    writer.update_meta(vdd_mv=4200, missed_samples=9, calibrated=True)
    meta = writer.meta
    assert meta.vdd_mv == 4200
    assert meta.missed_samples == 9
    assert meta.calibrated is True
    with pytest.raises(ValueError):
        writer.update_meta(nonsense_field=1)


# ------------------------------------------------------------------ finalize


def test_finalize_writes_npz_removes_spool_and_round_trips(tmp_path):
    repo = _repo(tmp_path)
    writer = repo.start(_meta(missed_samples=1))
    writer.append(_batch([1.5, float("nan"), -0.25, 1234.5], [1, 0, 1, 0]))
    writer.append(_batch([9.0], [1]))
    path = writer.finalize()
    assert path == writer.npz_path
    assert path.exists() and path.suffix == ".npz"
    assert not writer.spool_path.exists()  # spool consumed
    with np.load(path, allow_pickle=False) as z:
        assert set(z.files) == NPZ_KEYS == {"meta", "current_ua", "logic"}
    meta, currents, logic = read_capture(path)
    ref = np.asarray(array("f", [1.5, float("nan"), -0.25, 1234.5, 9.0]), np.float32)
    assert currents.dtype == np.float32 and logic.dtype == np.uint8
    assert (np.isnan(currents) == np.isnan(ref)).all()
    assert (currents[~np.isnan(currents)] == ref[~np.isnan(ref)]).all()
    assert logic.tolist() == [1, 0, 1, 0, 1]
    assert meta.n_samples == 5
    assert meta.missed_samples == 1
    assert meta.path == str(path)


def test_finalize_empty_capture_produces_empty_arrays(tmp_path):
    writer = _repo(tmp_path).start(_meta())
    path = writer.finalize()
    _, currents, logic = read_capture(path)
    assert currents.size == 0 and logic.size == 0


def test_finalize_corrupt_spool_keeps_spool_and_raises(tmp_path):
    writer = _repo(tmp_path).start(_meta())
    writer.append(_batch([1.0, 2.0], [0, 1]))
    with open(writer.spool_path, "ab") as spool:
        spool.write(b"\x01\x02")  # torn write: record no longer a multiple of 5
    with pytest.raises(CaptureError):
        writer.finalize()
    assert writer.spool_path.exists()  # recoverable, not deleted


def test_finalize_existing_npz_keeps_spool_and_raises(tmp_path):
    writer = _repo(tmp_path).start(_meta())
    writer.append(_batch([1.0], [0]))
    writer.npz_path.write_bytes(b"not a real npz")  # someone else's file
    with pytest.raises(CaptureError):
        writer.finalize()
    assert writer.spool_path.exists()
    assert writer.npz_path.read_bytes() == b"not a real npz"  # untouched


def test_append_and_finalize_after_finalize_raise(tmp_path):
    writer = _repo(tmp_path).start(_meta())
    writer.finalize()
    with pytest.raises(CaptureError):
        writer.append(_batch([1.0], [0]))
    with pytest.raises(CaptureError):
        writer.finalize()


# -------------------------------------------------------------------- abort


def test_abort_keeps_spool_and_blocks_further_appends(tmp_path):
    writer = _repo(tmp_path).start(_meta())
    writer.append(_batch([1.0, 2.0, 3.0], [1, 1, 0]))
    writer.abort()
    assert writer.spool_path.exists()  # partial data stays recoverable
    with pytest.raises(CaptureError):
        writer.append(_batch([1.0], [0]))
    writer.abort()  # idempotent
    records = np.fromfile(writer.spool_path, dtype=[("current_ua", "<f4"), ("logic", "u1")])
    assert records["current_ua"].tolist() == [1.0, 2.0, 3.0]


def test_abort_after_finalize_raises(tmp_path):
    writer = _repo(tmp_path).start(_meta())
    writer.finalize()
    with pytest.raises(CaptureError):
        writer.abort()


# -------------------------------------------------------- ids / no clobber


@pytest.mark.parametrize("bad", ["", "../evil", "a/b", ".hidden", "x..y", "a b", None])
def test_invalid_capture_ids_rejected(bad):
    with pytest.raises(CaptureError):
        validate_capture_id(bad)


@pytest.mark.parametrize("good", ["cap_a", "A-b._9", "run_20261208_1"])
def test_valid_capture_ids_accepted(good):
    validate_capture_id(good)


def test_start_refuses_existing_spool(tmp_path):
    repo = _repo(tmp_path)
    first = repo.start(_meta())
    first.append(_batch([1.0], [0]))
    first.abort()  # spool kept
    with pytest.raises(CaptureError):
        repo.start(_meta())  # same id: never overwrite


def test_start_refuses_existing_npz(tmp_path):
    repo = _repo(tmp_path)
    writer = repo.start(_meta())
    writer.finalize()
    with pytest.raises(CaptureError):
        repo.start(_meta())


# ------------------------------------------------------------- read_capture


def test_read_capture_rejects_missing_file(tmp_path):
    with pytest.raises(CaptureError):
        read_capture(tmp_path / "nope.npz")


def test_read_capture_rejects_wrong_keys(tmp_path):
    path = tmp_path / "wrong.npz"
    np.savez(path, meta="{}")
    with pytest.raises(CaptureError) as info:
        read_capture(path)
    assert "键集合" in str(info.value)


def test_read_capture_rejects_bad_meta_json(tmp_path):
    path = tmp_path / "badmeta.npz"
    np.savez(path, meta="not json", current_ua=np.zeros(1, np.float32),
             logic=np.zeros(1, np.uint8))
    with pytest.raises(CaptureError):
        read_capture(path)


def test_read_capture_rejects_missing_meta_fields(tmp_path):
    path = tmp_path / "missing.npz"
    np.savez(path, meta=json.dumps({"capture_id": "x"}),  # far from complete
             current_ua=np.zeros(1, np.float32), logic=np.zeros(1, np.uint8))
    with pytest.raises(CaptureError):
        read_capture(path)


def test_read_capture_rejects_wrong_dtypes(tmp_path):
    path = tmp_path / "dtypes.npz"
    np.savez(path, meta=json.dumps(_meta().to_dict()),
             current_ua=np.zeros(2, np.float64),  # must be float32
             logic=np.zeros(2, np.uint8))
    with pytest.raises(CaptureError):
        read_capture(path)
