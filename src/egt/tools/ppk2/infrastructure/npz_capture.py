"""npz capture persistence: the only place PPK2 data touches numpy.

Two files per capture, under ``<workspace>/sessions/ppk2_<YYYYmmdd_HHMMSS>/``
(the run directory convention from :func:`egt.shared.paths.run_sessions_dir`):

* ``<capture_id>.ppk2spool`` - crash-safe intermediate: a raw concatenation of
  fixed-length records, one record per sample::

      offset  size  field        numpy dtype
      0       4     current_ua   little-endian float32 (NaN = lost sample)
      4       1     logic        uint8 (bit 0 = logic input 0)

  Every :meth:`~egt.tools.ppk2.application.ports.CaptureWriter.append` writes
  and flushes immediately: a crash loses at most the batch being written.
* ``<capture_id>.npz`` - the finalised capture, **byte-compatible with the
  verified ``ppk2_mcp`` format** so its offline analysis reads EGT captures
  and vice versa. Exactly three keys: ``meta`` (JSON string of
  ``CaptureMeta.to_dict()``, with ``path`` filled in), ``current_ua``
  (float32) and ``logic`` (uint8).

numpy is imported here and nowhere else in the context (layering test).
"""

from __future__ import annotations

import errno
import json
import logging
import os
import re
from datetime import datetime
from pathlib import Path

import numpy as np

from egt.shared.clock import Clock, SystemClock
from egt.shared.paths import run_sessions_dir
from egt.tools.ppk2.application.dtos import SampleBatch
from egt.tools.ppk2.application.ports import CaptureError
from egt.tools.ppk2.domain.model import SAMPLE_RATE_HZ, CaptureMeta

_LOG = logging.getLogger(__name__)

SPOOL_SUFFIX = ".ppk2spool"

#: Fixed-length spool record: float32 current + uint8 logic, little-endian.
SPOOL_DTYPE = np.dtype([("current_ua", "<f4"), ("logic", "u1")])
SPOOL_ITEM_SIZE = SPOOL_DTYPE.itemsize  # 5

#: The exact key set of the shared npz format (ppk2_mcp compatible).
NPZ_KEYS = frozenset({"meta", "current_ua", "logic"})

#: Same id rule as the MCP: filesystem-safe single path component.
_ID_RE = re.compile(r"^[A-Za-z0-9_][A-Za-z0-9._-]*$")

_META_FIELDS = frozenset(CaptureMeta.__dataclass_fields__)


def validate_capture_id(capture_id: str) -> None:
    """Raise :class:`CaptureError` unless ``capture_id`` is a safe path stem."""
    if not isinstance(capture_id, str) or not _ID_RE.fullmatch(capture_id) or ".." in capture_id:
        raise CaptureError(f"非法采集 ID：{capture_id!r}")


def read_capture(path: Path) -> tuple[CaptureMeta, np.ndarray, np.ndarray]:
    """Load a finalised capture and validate the shared format.

    Returns ``(meta, current_ua float32, logic uint8)``; any deviation (bad
    keys, corrupt JSON, wrong dtypes, unreadable file) raises CaptureError.
    """
    path = Path(path)
    try:
        with np.load(path, allow_pickle=False) as archive:
            keys = set(archive.files)
            if keys != NPZ_KEYS:
                raise CaptureError(
                    f"npz 键集合不符（{path}）：期望 {sorted(NPZ_KEYS)}，实际 {sorted(keys)}"
                )
            currents = np.asarray(archive["current_ua"])
            logic = np.asarray(archive["logic"])
            meta_raw = str(archive["meta"])
    except CaptureError:
        raise
    except (OSError, ValueError, KeyError, TypeError) as exc:
        raise CaptureError(f"读取采集失败（{path}）：{exc}") from exc
    if currents.dtype != np.float32:
        raise CaptureError(f"npz 的 current_ua 应为 float32（{path}）：{currents.dtype}")
    if logic.dtype != np.uint8:
        raise CaptureError(f"npz 的 logic 应为 uint8（{path}）：{logic.dtype}")
    try:
        meta = CaptureMeta(**json.loads(meta_raw))
    except (json.JSONDecodeError, TypeError, ValueError) as exc:
        raise CaptureError(f"npz 的 meta 不是合法的 CaptureMeta JSON（{path}）：{exc}") from exc
    return meta, currents, logic


class NpzCaptureWriter:
    """One capture being written: spool first, npz on :meth:`finalize`.

    ``meta`` is refreshed on every access from the live spool counters:
    ``n_samples`` always equals the number of records actually on disk and
    ``duration_s`` is ``n_samples / SAMPLE_RATE_HZ`` (the nominal sample axis,
    as in ppk2_mcp). The application passes the remaining metadata (measured
    ``sample_rate``, mode, vdd, missed samples, ...) via :meth:`update_meta`
    before finalizing; values for ``n_samples``/``duration_s`` are recomputed
    from the spool (the bytes on disk are the single source of truth).
    """

    def __init__(
        self,
        spool_path: Path,
        npz_path: Path,
        handle: object,
        meta_dict: dict,
    ) -> None:
        self._spool_path = spool_path
        self._npz_path = npz_path
        self._handle = handle  # binary file object of the spool
        self._meta_dict = meta_dict  # mutable CaptureMeta field dict
        self._n_samples = 0
        self._finalized = False
        self._aborted = False

    # ------------------------------------------------------------ views

    @property
    def capture_id(self) -> str:
        return str(self._meta_dict["capture_id"])

    @property
    def spool_path(self) -> Path:
        return self._spool_path

    @property
    def npz_path(self) -> Path:
        return self._npz_path

    @property
    def n_samples(self) -> int:
        return self._n_samples

    @property
    def meta(self) -> CaptureMeta:
        """Metadata known so far, counts refreshed from the spool."""
        return CaptureMeta(**self._refreshed_dict())

    def update_meta(self, **fields) -> None:
        """Store CaptureMeta field updates (applied on the next ``meta`` access)."""
        unknown = set(fields) - _META_FIELDS
        if unknown:
            raise ValueError(
                f"update_meta 收到未知字段：{sorted(unknown)}，"
                f"合法字段：{sorted(_META_FIELDS)}"
            )
        self._meta_dict.update(fields)

    # ----------------------------------------------------------- writing

    def append(self, batch: SampleBatch) -> None:
        """Persist one batch immediately; a crash loses at most this batch."""
        self._require_open("写入样本")
        n = len(batch.current_ua)
        if len(batch.logic) != n:
            raise CaptureError(
                f"样本批不一致：{len(batch.logic)} 逻辑字节 vs {n} 电流值"
            )
        if n == 0:
            return
        records = np.empty(n, dtype=SPOOL_DTYPE)
        records["current_ua"] = np.frombuffer(batch.current_ua, dtype="<f4")
        records["logic"] = np.frombuffer(bytes(batch.logic), dtype="u1")
        try:
            self._handle.write(records.tobytes())
            self._handle.flush()
        except OSError as exc:
            raise CaptureError(f"写入中转文件失败（{self._spool_path}）：{exc}") from exc
        self._n_samples += n

    def finalize(self) -> Path:
        """Convert the spool into the shared npz; returns the npz path.

        The spool is deleted on success and **kept** on any failure (the
        capture stays recoverable); every failure raises CaptureError.
        """
        self._require_open("完结采集")
        try:
            self._handle.flush()
        except OSError as exc:
            raise CaptureError(f"刷新中转文件失败（{self._spool_path}）：{exc}") from exc
        try:
            spool_size = self._spool_path.stat().st_size
        except OSError as exc:
            raise CaptureError(f"读取中转文件大小失败（{self._spool_path}）：{exc}") from exc
        if spool_size % SPOOL_ITEM_SIZE != 0:
            raise CaptureError(
                f"中转文件损坏：{self._spool_path} 大小 {spool_size} 不是 "
                f"{SPOOL_ITEM_SIZE} 字节记录的整数倍；已保留原文件"
            )
        try:
            records = np.fromfile(self._spool_path, dtype=SPOOL_DTYPE)
        except OSError as exc:
            raise CaptureError(f"读取中转文件失败（{self._spool_path}）：{exc}") from exc
        target = self._npz_path
        if target.exists():
            raise CaptureError(f"目标 npz 已存在，拒绝覆盖（{target}）；已保留中转文件")
        meta_dict = self._refreshed_dict()
        meta_dict["path"] = str(target)
        try:
            tmp_path = target.with_name(target.name + ".tmp")
            with open(tmp_path, "wb") as tmp:
                np.savez_compressed(
                    tmp,
                    meta=json.dumps(meta_dict),
                    current_ua=np.asarray(records["current_ua"], dtype=np.float32),
                    logic=np.asarray(records["logic"], dtype=np.uint8),
                )
            self._promote(tmp_path, target)
        except CaptureError:
            self._unlink_quietly(target.with_name(target.name + ".tmp"))
            raise
        except OSError as exc:
            self._unlink_quietly(target.with_name(target.name + ".tmp"))
            raise CaptureError(f"写出 npz 失败（{target}）：{exc}") from exc
        self._close_handle()
        try:
            self._spool_path.unlink(missing_ok=True)
        except OSError as exc:
            _LOG.warning("删除中转文件 %s 失败（npz 已完成）：%s", self._spool_path, exc)
        self._finalized = True
        return target

    def abort(self) -> None:
        """Give up: close the spool but keep the file (partial data recoverable)."""
        if self._finalized:
            raise CaptureError("采集已完结，不能再 abort")
        if self._aborted:
            return
        self._aborted = True
        self._close_handle()
        _LOG.info("采集 %s 已放弃，中转文件保留：%s", self.capture_id, self._spool_path)

    # --------------------------------------------------------- internals

    def _refreshed_dict(self) -> dict:
        d = dict(self._meta_dict)
        d["n_samples"] = self._n_samples
        # The sample axis is the device's fixed 10 us tick (a lost sample is a
        # NaN placeholder on that axis), so the duration is the nominal one -
        # the same definition as in ppk2_mcp, which reads these files. The
        # *measured* rate lives in ``sample_rate``; dividing by it instead
        # would silently change what ``duration_s`` means to every reader.
        d["duration_s"] = round(self._n_samples / SAMPLE_RATE_HZ, 6)
        return d

    @staticmethod
    def _promote(tmp_path: Path, target: Path) -> None:
        """Move the finished npz into place without ever clobbering a file."""
        busy = CaptureError(f"目标 npz 已被并发创建，拒绝覆盖（{target}）；已保留中转文件")
        try:
            # Hard-link first: it fails with EEXIST when the target appeared
            # in the meantime, so a finished capture is never overwritten.
            os.link(tmp_path, target)
        except OSError as exc:
            if exc.errno == errno.EEXIST:
                raise busy from exc
            # Filesystem without hard links: last-look rename.
            if target.exists():
                raise busy from exc
            tmp_path.replace(target)
            return
        tmp_path.unlink(missing_ok=True)

    def _require_open(self, action: str) -> None:
        if self._finalized:
            raise CaptureError(f"{action}失败：采集已完结（{self._spool_path}）")
        if self._aborted:
            raise CaptureError(f"{action}失败：采集已放弃（{self._spool_path}）")

    def _close_handle(self) -> None:
        if self._handle is not None:
            try:
                self._handle.close()
            except OSError as exc:  # pragma: no cover - close failures are rare
                _LOG.warning("关闭中转文件 %s 失败：%s", self._spool_path, exc)
            self._handle = None

    @staticmethod
    def _unlink_quietly(path: Path) -> None:
        try:
            path.unlink(missing_ok=True)
        except OSError:  # pragma: no cover - cleanup best effort
            pass


class NpzCaptureRepository:
    """Creates captures under ``<base_dir>/ppk2_<timestamp>/`` (one dir per run).

    ``base_dir`` is ``<workspace>/sessions`` like the serial tool's store; the
    run directory name comes from :func:`run_sessions_dir` (tool ``"ppk2"``).
    Existing files are never overwritten - ``start`` fails loudly instead.
    """

    def __init__(self, base_dir: Path, clock: Clock | None = None) -> None:
        self._base_dir = Path(base_dir)
        self._clock: Clock = clock if clock is not None else SystemClock()
        self._run_dir: Path | None = None

    @property
    def run_dir(self) -> Path | None:
        """The run directory (``None`` before the first ``start``)."""
        return self._run_dir

    def start(self, meta: CaptureMeta) -> NpzCaptureWriter:
        """Start a capture: create the spool, return the writer."""
        validate_capture_id(meta.capture_id)
        run_dir = self._ensure_run_dir()
        spool_path = run_dir / f"{meta.capture_id}{SPOOL_SUFFIX}"
        npz_path = run_dir / f"{meta.capture_id}.npz"
        for path in (spool_path, npz_path):
            if path.exists():
                raise CaptureError(f"采集文件已存在，拒绝覆盖：{path}")
        try:
            handle = open(spool_path, "xb")  # exclusive create: never clobber
        except OSError as exc:
            raise CaptureError(f"创建中转文件失败（{spool_path}）：{exc}") from exc
        return NpzCaptureWriter(spool_path, npz_path, handle, dict(meta.to_dict()))

    # --------------------------------------------------------- internals

    def _ensure_run_dir(self) -> Path:
        if self._run_dir is None:
            now = datetime.fromtimestamp(self._clock.now_ns() / 1_000_000_000)
            run_dir = run_sessions_dir(self._base_dir.parent, "ppk2", now)
            try:
                run_dir.mkdir(parents=True, exist_ok=True)
            except OSError as exc:
                raise CaptureError(f"创建采集目录失败（{run_dir}）：{exc}") from exc
            self._run_dir = run_dir
        return self._run_dir
