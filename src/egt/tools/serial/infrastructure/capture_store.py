"""On-disk capture: the "sampling data always lands on disk" adapter.

Per run one directory ``<base_dir>/serial_<YYYYmmdd_HHMMSS>/`` (``base_dir``
is ``<workspace>/sessions``, the name comes from
:func:`egt.shared.paths.run_sessions_dir`). Per captured session two files:

* ``<label>_<session8>.bin`` - lossless byte log, format in ``binlog.py``;
* ``<label>_<session8>.log`` - one text line per record:
  ``[YYYY-mm-dd HH:MM:SS.mmm] RX <text>`` (NOTICE lines carry ``SYS``);
  CR/LF inside a record are escaped to the literal ``\\r`` / ``\\n`` so one
  record stays exactly one line.

Every ``write_chunk`` / ``write_record`` flushes immediately: a crash loses at
most the record being written, never an earlier one. All I/O failures raise
:class:`CaptureError` - nothing is swallowed.
"""

from __future__ import annotations

import logging
import re
from datetime import datetime
from pathlib import Path

from egt.shared.clock import Clock, SystemClock
from egt.shared.paths import run_sessions_dir
from egt.tools.serial.application.dtos import CaptureInfo
from egt.tools.serial.application.ports import CaptureError
from egt.tools.serial.domain.stream import DataChunk, Direction, StreamRecord
from egt.tools.serial.infrastructure import binlog

_LOG = logging.getLogger(__name__)

#: Direction byte for the lossless log, by domain direction.
_BINLOG_DIRECTION = {Direction.RX: binlog.DIR_RX, Direction.TX: binlog.DIR_TX}

_FALLBACK_LABEL = "capture"
_MAX_LABEL_LEN = 40

_UNSAFE_LABEL_CHARS = re.compile(r"[^\w.-]+", re.UNICODE)


def sanitize_label(label: str) -> str:
    """Make ``label`` safe as a filename stem (keeps word chars incl. CJK)."""
    cleaned = _UNSAFE_LABEL_CHARS.sub("_", label.strip())
    cleaned = cleaned.strip("._-")[:_MAX_LABEL_LEN]
    return cleaned or _FALLBACK_LABEL


def _from_ns(timestamp_ns: int) -> datetime:
    return datetime.fromtimestamp(timestamp_ns / 1_000_000_000)


def format_timestamp(timestamp_ns: int) -> str:
    """``YYYY-mm-dd HH:MM:SS.mmm`` in local time, from a nanosecond stamp."""
    dt = _from_ns(timestamp_ns)
    return f"{dt:%Y-%m-%d %H:%M:%S}.{dt.microsecond // 1000:03d}"


def escape_line_text(text: str) -> str:
    """Escape CR/LF to the literal ``\\r`` / ``\\n`` so records stay one line."""
    return text.replace("\r", "\\r").replace("\n", "\\n")


def _raise_capture(action: str, target: Path, exc: OSError) -> CaptureError:
    return CaptureError(f"{action}失败（{target}）：{exc}")


class FileCaptureSink:
    """One session's capture: a ``.bin`` lossless log plus a ``.log`` text log."""

    def __init__(self, raw_path: Path, text_path: Path, started_at_ns: int) -> None:
        self._raw_path = raw_path
        self._text_path = text_path
        self._started_at_ns = started_at_ns
        self._bytes_written = 0
        self._raw = None
        self._text = None
        try:
            self._raw = open(raw_path, "wb")
            binlog.write_header(self._raw)
            self._raw.flush()
            self._text = open(text_path, "w", encoding="utf-8", newline="\n")
        except OSError as exc:
            self._close_handles()
            raise _raise_capture("创建捕获文件", raw_path, exc) from exc
        self._closed = False

    @property
    def info(self) -> CaptureInfo:
        """Paths and live byte counter (fresh snapshot on every access)."""
        return CaptureInfo(
            raw_path=self._raw_path,
            text_path=self._text_path,
            started_at_ns=self._started_at_ns,
            bytes_written=self._bytes_written,
        )

    def write_chunk(self, chunk: DataChunk) -> None:
        """Append raw bytes to the lossless ``.bin`` log and flush.

        ``info.bytes_written`` counts payload bytes only: the file header and
        the per-entry framing are bookkeeping, not captured data.
        """
        self._require_open("写入原始数据")
        direction = _BINLOG_DIRECTION.get(chunk.direction)
        if direction is None:
            raise CaptureError(
                f"无法写入原始日志：方向 {chunk.direction.value} 不能落在 .bin（仅 RX/TX）"
            )
        try:
            binlog.append_entry(self._raw, direction, chunk.timestamp_ns, chunk.data)
            self._bytes_written += len(chunk.data)
            self._raw.flush()
        except OSError as exc:
            raise _raise_capture("写入原始日志", self._raw_path, exc) from exc

    def write_record(self, record: StreamRecord) -> None:
        """Append one text line to the ``.log`` file and flush."""
        self._require_open("写入文本日志")
        line = (
            f"[{format_timestamp(record.timestamp_ns)}] "
            f"{record.direction.value.upper()} {escape_line_text(record.text)}\n"
        )
        try:
            self._text.write(line)
            self._text.flush()
        except OSError as exc:
            raise _raise_capture("写入文本日志", self._text_path, exc) from exc

    def flush(self) -> None:
        """Flush both files to the OS."""
        self._require_open("刷新")
        try:
            self._raw.flush()
            self._text.flush()
        except OSError as exc:
            raise _raise_capture("刷新捕获文件", self._raw_path, exc) from exc

    def close(self) -> None:
        """Close both files. Idempotent; write attempts afterwards fail loudly."""
        if self._closed:
            return
        self._closed = True
        self._close_handles()

    # ---- internals -----------------------------------------------------------

    def _require_open(self, action: str) -> None:
        if self._closed:
            raise CaptureError(f"{action}失败：捕获已关闭（{self._raw_path}）")

    def _close_handles(self) -> None:
        errors: list[OSError] = []
        for handle in (self._raw, self._text):
            if handle is None:
                continue
            try:
                handle.close()
            except OSError as exc:  # pragma: no cover - close() failures are rare
                errors.append(exc)
        self._raw = None
        self._text = None
        if errors:
            raise _raise_capture("关闭捕获文件", self._raw_path, errors[0])


class FileCaptureStore:
    """Creates capture sinks under ``<base_dir>/serial_<timestamp>/``.

    The run directory is created lazily on the first ``create()`` and reused
    for every later capture of this store (one directory per run). File names
    never collide: a suffix ``_1``, ``_2`` ... is appended when needed, so
    existing files are never overwritten.
    """

    def __init__(self, base_dir: Path, clock: Clock | None = None) -> None:
        self._base_dir = Path(base_dir)
        self._clock: Clock = clock if clock is not None else SystemClock()
        self._run_dir: Path | None = None

    @property
    def run_dir(self) -> Path | None:
        """The lazily created run directory (``None`` before the first create)."""
        return self._run_dir

    def create(self, session_id: str, label: str) -> FileCaptureSink:
        """Create both capture files. Raises :class:`CaptureError` on failure."""
        run_dir = self._ensure_run_dir()
        stem = f"{sanitize_label(label)}_{session_id[:8]}"
        raw_path, text_path = self._free_paths(run_dir, stem)
        return FileCaptureSink(raw_path, text_path, started_at_ns=self._clock.now_ns())

    # ---- internals -----------------------------------------------------------

    def _ensure_run_dir(self) -> Path:
        if self._run_dir is None:
            now = _from_ns(self._clock.now_ns())
            run_dir = run_sessions_dir(self._base_dir.parent, "serial", now)
            try:
                run_dir.mkdir(parents=True, exist_ok=True)
            except OSError as exc:
                raise _raise_capture("创建捕获目录", run_dir, exc) from exc
            self._run_dir = run_dir
        return self._run_dir

    @staticmethod
    def _free_paths(run_dir: Path, stem: str) -> tuple[Path, Path]:
        """First ``<stem>[_n]`` pair whose neither file exists (never overwrite)."""
        raw_path = run_dir / f"{stem}.bin"
        text_path = run_dir / f"{stem}.log"
        index = 1
        while raw_path.exists() or text_path.exists():
            suffixed = f"{stem}_{index}"
            raw_path = run_dir / f"{suffixed}.bin"
            text_path = run_dir / f"{suffixed}.log"
            index += 1
        return raw_path, text_path
