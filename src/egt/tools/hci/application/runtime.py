"""The HCI-log worker: one ``hci-worker`` thread that owns the parsed log.

Ownership model: the worker parses the file, keeps the
:class:`~egt.tools.hci.domain.btsnoop.BtsnoopLog` and the current filter. A
non-reentrant condition lock guards the command queue, the worker's state and
the published snapshot; other threads take it only to post a command or to
read the snapshot. Listeners are never called while it is held (a listener may
call ``snapshot()`` or ``record()``), and a long parse or filter runs *outside*
it - only the short publish steps take the lock.

The command queue is bounded by construction: a newer load supersedes a queued
one and a newer filter supersedes a queued filter, so the queue holds at most
one of each plus the running command. A load that is still reading notices a
newer one (or a shutdown) through the parse progress callback and gives up.

Rows are selected on the worker, where the log lives: the display receives the
first ``max_rows`` matches and the total count, never the whole log.
"""

from __future__ import annotations

import logging
import threading
from collections import deque
from collections.abc import Callable
from dataclasses import dataclass
from pathlib import Path

from egt.shared.clock import Clock, SystemClock
from egt.tools.hci.application import messages
from egt.tools.hci.application.dtos import (
    MAX_ROWS,
    HciDetail,
    HciFilter,
    HciRow,
    HciSnapshot,
    HciState,
)
from egt.tools.hci.application.ports import HciFileError, HciFilePort
from egt.tools.hci.domain.btsnoop import BtsnoopFormatError, BtsnoopLog, parse_btsnoop
from egt.tools.hci.domain.hci import decode_packet, direction_of, kind_of

_LOG = logging.getLogger(__name__)

#: How many commands the queue may hold (one load, one filter, plus slack).
_QUEUE_CAPACITY = 8
#: A detail view shows at most this many payload bytes; a corrupt record can be 1 MiB.
_DETAIL_HEX_BYTES = 1 << 16


@dataclass(frozen=True, slots=True)
class _Load:
    path: str


@dataclass(frozen=True, slots=True)
class _SetFilter:
    filter: HciFilter


class _Cancelled(Exception):
    """The running load/filter is superseded or the worker is stopping."""


def _is_count(value: object) -> bool:
    return isinstance(value, int) and not isinstance(value, bool)


def _hex_all(data: memoryview) -> str:
    """Spaced lowercase hex; a corrupt megabyte record does not become a 3 MB window."""
    shown = data[:_DETAIL_HEX_BYTES]
    text = " ".join(f"{byte:02x}" for byte in bytes(shown))
    if len(data) > len(shown):
        text += (
            f" …（只显示前 {len(shown)} 字节，共 {len(data)} 字节）"
        )
    return text


class HciRuntime:
    """The worker thread plus the state only it may mutate."""

    def __init__(
        self,
        *,
        file_port: HciFilePort,
        clock: Clock | None = None,
        max_file_bytes: int = 64 << 20,
        max_rows: int = MAX_ROWS,
        progress_interval_s: float = 0.25,
        progress_every: int = 2000,
    ) -> None:
        self._file_port = file_port
        self._clock = clock if clock is not None else SystemClock()
        self._max_file_bytes = max(int(max_file_bytes), 1)
        self._max_rows = max(int(max_rows), 1)
        self._progress_interval_ns = int(max(progress_interval_s, 0.0) * 1_000_000_000)
        self._progress_every = max(int(progress_every), 1)
        self._cond = threading.Condition(threading.Lock())
        self._pending: deque[object] = deque()
        self._listeners: list[object] = []
        self._stop = False
        # worker-owned data
        self._log: BtsnoopLog | None = None
        self._generation = 0
        # published state (guarded by the lock, mutated on the worker)
        self._state = HciState.IDLE
        self._path: str | None = None
        self._file_size = 0
        self._error: str | None = None
        self._filter = HciFilter()
        self._rows: tuple[HciRow, ...] = ()
        self._matches = 0
        self._rows_truncated = False
        self._querying = False
        self._progress_records = 0
        self._progress_bytes = 0
        self._revision = 0
        self._last_progress_ns = 0
        self._thread = threading.Thread(target=self._run, name="hci-worker", daemon=True)
        self._thread.start()

    # ---- caller-thread surface -------------------------------------------------------

    def post_load(self, path: str) -> None:
        """Read ``path`` next; a queued load that has not started is replaced."""
        self._post(_Load(path), _Load)

    def post_filter(self, filter: HciFilter) -> None:
        """Apply ``filter`` next; a queued filter that has not started is replaced."""
        self._post(_SetFilter(filter), _SetFilter)

    def _post(self, item: object, replaced: type) -> None:
        with self._cond:
            if self._stop:
                return
            if len(self._pending) >= _QUEUE_CAPACITY:
                # One of each kind can be queued; reaching this means something
                # posted faster than the worker runs. Drop the oldest filter (it
                # is superseded anyway), otherwise refuse - never grow silently.
                for index, queued in enumerate(self._pending):
                    if isinstance(queued, _SetFilter):
                        del self._pending[index]
                        break
                else:
                    _LOG.warning("hci worker: command queue is full, dropping one request")
                    return
            self._pending = deque(
                queued for queued in self._pending if not isinstance(queued, replaced)
            )
            self._pending.append(item)
            self._cond.notify_all()

    def snapshot(self) -> HciSnapshot:
        """The state right now, built under the lock (O(1))."""
        with self._cond:
            return self._build_snapshot_locked()

    def record(self, index: int) -> HciDetail | None:
        """Record ``index`` decoded; ``None`` when no log holds it."""
        if not _is_count(index) or index < 0:
            raise ValueError(f"a record index must be a non-negative int, got {index!r}")
        with self._cond:
            log = self._log
        if log is None:
            return None
        try:
            record = log.record(index)
        except IndexError:
            return None
        decoded = decode_packet(record.payload)
        row = HciRow(
            index=index,
            timestamp_us=record.timestamp_us,
            unix_timestamp_us=record.unix_timestamp_us,
            direction=direction_of(record.sent).value,
            kind=decoded.kind.value,
            length=record.included_length,
            summary=decoded.summary,
        )
        fields = (
            *decoded.fields,
            ("原始长度", f"{record.original_length} 字节"),
            ("包含长度", f"{record.included_length} 字节"),
            (
                "标志",
                f"0x{record.flags:02x}（{'发送' if record.sent else '接收'}，"
                f"{'命令/事件' if record.command_or_event else '数据'}）",
            ),
            ("累计丢包", str(record.cumulative_drops)),
            ("时间戳", f"{record.timestamp_us} µs（自公元 0 年）"),
        )
        return HciDetail(row=row, fields=fields, hex=_hex_all(record.payload))

    def add_listener(self, listener: object) -> Callable[[], None]:
        """Deliver the worker's events to ``listener``; returns the unsubscriber."""

        def _unsubscribe() -> None:
            with self._cond:
                try:
                    self._listeners.remove(listener)
                except ValueError:
                    pass  # already gone: unsubscribing twice is not an error

        with self._cond:
            self._listeners.append(listener)
        return _unsubscribe

    def drop_listeners(self) -> None:
        with self._cond:
            self._listeners.clear()

    def stop(self, timeout_s: float) -> bool:
        """Ask the worker to exit and join it; True when it ended in time."""
        with self._cond:
            self._stop = True
            self._cond.notify_all()
        self._thread.join(max(timeout_s, 0.0))
        return not self._thread.is_alive()

    # ---- worker -----------------------------------------------------------------------

    def _run(self) -> None:
        while True:
            with self._cond:
                while not self._pending and not self._stop:
                    self._cond.wait()
                if self._stop:
                    return
                item = self._pending.popleft()
            try:
                self._handle(item)
            except _Cancelled:
                continue
            except Exception as exc:  # noqa: BLE001 - a bug must not kill the worker
                _LOG.exception("hci worker: unexpected failure")
                self._contain_bug(exc)

    def _handle(self, item: object) -> None:
        if isinstance(item, _Load):
            self._apply_load(item)
        elif isinstance(item, _SetFilter):
            self._apply_filter(item)
        else:  # pragma: no cover - defensive
            raise AssertionError(f"unknown queue item: {item!r}")

    def _apply_load(self, item: _Load) -> None:
        with self._cond:
            if self._stop:
                return
            self._generation += 1
            generation = self._generation
            self._state = HciState.LOADING
            self._path = item.path
            self._file_size = 0
            self._log = None
            self._error = None
            self._rows = ()
            self._matches = 0
            self._rows_truncated = False
            self._querying = False
            self._progress_records = 0
            self._progress_bytes = 0
            self._last_progress_ns = self._clock.monotonic_ns()
            snapshot = self._publish_locked()
        self._dispatch("on_snapshot", snapshot)

        path = Path(item.path)
        try:
            size = self._file_port.size(path)
            with self._cond:
                if self._stop or self._generation != generation:
                    raise _Cancelled
                self._file_size = size
                snapshot = self._publish_locked()
            self._dispatch("on_snapshot", snapshot)
            if size == 0:
                raise HciFileError(messages.file_empty(item.path))
            if size > self._max_file_bytes:
                raise HciFileError(
                    messages.file_too_large(item.path, size, self._max_file_bytes)
                )
            data = self._file_port.read(path, max_bytes=self._max_file_bytes)
            with self._cond:
                if self._stop or self._generation != generation:
                    raise _Cancelled
                if any(isinstance(queued, _Load) for queued in self._pending):
                    raise _Cancelled

            def progress(records_seen: int, byte_offset: int) -> None:
                self._parse_progress(generation, records_seen, byte_offset)

            log = parse_btsnoop(
                data, progress=progress, progress_every=self._progress_every
            )
        except _Cancelled:
            return
        except (HciFileError, BtsnoopFormatError, OSError) as exc:
            self._fail(item.path, generation, str(exc))
            return
        except Exception as exc:  # noqa: BLE001 - a bad file must not kill the worker
            _LOG.exception("hci worker: reading %s failed", item.path)
            self._fail(item.path, generation, messages.worker_failed(repr(exc)))
            return

        with self._cond:
            if self._stop or self._generation != generation:
                return
            filter_now = self._filter
        rows, matches, truncated = self._select(log, filter_now, generation)

        with self._cond:
            if self._stop or self._generation != generation:
                return
            self._log = log
            self._state = HciState.READY
            self._error = log.error
            self._rows = rows
            self._matches = matches
            self._rows_truncated = truncated
            self._querying = False
            self._progress_records = len(log)
            self._progress_bytes = self._file_size
            snapshot = self._publish_locked()
        self._dispatch("on_snapshot", snapshot)

    def _parse_progress(self, generation: int, records_seen: int, byte_offset: int) -> None:
        with self._cond:
            if self._stop or self._generation != generation:
                raise _Cancelled
            self._progress_records = records_seen
            self._progress_bytes = byte_offset
            now = self._clock.monotonic_ns()
            due = now - self._last_progress_ns >= self._progress_interval_ns
            if due:
                self._last_progress_ns = now
                snapshot = self._publish_locked()
            else:
                snapshot = None
            superseded = any(isinstance(queued, _Load) for queued in self._pending)
        if superseded:
            raise _Cancelled
        if snapshot is not None:
            self._dispatch("on_progress", snapshot)

    def _apply_filter(self, item: _SetFilter) -> None:
        with self._cond:
            if self._stop:
                return
            self._filter = item.filter
            log = self._log
            if log is None:
                snapshot = self._publish_locked()
                querying = False
            else:
                self._querying = True
                snapshot = self._publish_locked()
                querying = True
        self._dispatch("on_snapshot", snapshot)
        if not querying:
            return
        with self._cond:
            generation = self._generation
        rows, matches, truncated = self._select(log, item.filter, generation)
        with self._cond:
            if self._stop or self._generation != generation:
                return
            if self._filter != item.filter:
                return  # a newer filter is queued and will publish its own result
            self._rows = rows
            self._matches = matches
            self._rows_truncated = truncated
            self._querying = False
            snapshot = self._publish_locked()
        self._dispatch("on_snapshot", snapshot)

    def _select(
        self, log: BtsnoopLog, filter: HciFilter, generation: int
    ) -> tuple[tuple[HciRow, ...], int, bool]:
        """The first ``max_rows`` matches plus the number of all matches."""
        rows: list[HciRow] = []
        matches = 0
        text = filter.text.lower()
        for index in range(len(log)):
            if index % 4096 == 0:
                with self._cond:
                    if self._stop or self._generation != generation:
                        raise _Cancelled
            if filter.directions:
                sent = log.sent(index)
                if (direction_of(sent).value) not in filter.directions:
                    continue
            kind = kind_of(log.packet_type(index)).value
            if filter.kinds and kind not in filter.kinds:
                continue
            record = None
            decoded = None
            if text:
                record = log.record(index)
                decoded = decode_packet(record.payload)
                needle_parts = [decoded.summary]
                if decoded.address is not None:
                    needle_parts.append(decoded.address)
                if decoded.opcode is not None:
                    needle_parts.append(f"0x{decoded.opcode:04x}")
                if decoded.event_code is not None:
                    needle_parts.append(f"0x{decoded.event_code:02x}")
                if decoded.subevent is not None:
                    needle_parts.append(f"0x{decoded.subevent:02x}")
                if text not in " ".join(needle_parts).lower():
                    continue
            matches += 1
            if len(rows) >= self._max_rows:
                continue
            if record is None:
                record = log.record(index)
            if decoded is None:
                decoded = decode_packet(record.payload)
            rows.append(
                HciRow(
                    index=index,
                    timestamp_us=record.timestamp_us,
                    unix_timestamp_us=record.unix_timestamp_us,
                    direction=direction_of(record.sent).value,
                    kind=kind,
                    length=record.included_length,
                    summary=decoded.summary,
                )
            )
        return tuple(rows), matches, matches > len(rows)

    def _fail(self, path: str, generation: int, text: str) -> None:
        with self._cond:
            if self._stop or self._generation != generation:
                return
            self._state = HciState.ERROR
            self._path = path
            self._error = text
            self._log = None
            self._rows = ()
            self._matches = 0
            self._rows_truncated = False
            self._querying = False
            snapshot = self._publish_locked()
        self._dispatch("on_snapshot", snapshot)

    def _contain_bug(self, exc: Exception) -> None:
        with self._cond:
            self._error = messages.worker_failed(repr(exc))
            self._state = HciState.ERROR
            self._querying = False
            snapshot = self._publish_locked()
        self._dispatch("on_snapshot", snapshot)

    # ---- snapshot ---------------------------------------------------------------------

    def _publish_locked(self) -> HciSnapshot:
        self._revision += 1
        return self._build_snapshot_locked()

    def _build_snapshot_locked(self) -> HciSnapshot:
        snapshot = HciSnapshot(
            revision=self._revision,
            state=self._state,
            path=self._path,
            file_size=self._file_size,
            header=self._log.header if self._log is not None else None,
            total=len(self._log) if self._log is not None else 0,
            commands=self._log.stats.commands if self._log is not None else 0,
            events=self._log.stats.events if self._log is not None else 0,
            acl=self._log.stats.acl if self._log is not None else 0,
            sco=self._log.stats.sco if self._log is not None else 0,
            iso=self._log.stats.iso if self._log is not None else 0,
            unknown=self._log.stats.unknown if self._log is not None else 0,
            drops=self._log.stats.drops if self._log is not None else 0,
            first_timestamp_us=(
                self._log.stats.first_timestamp_us if self._log is not None else None
            ),
            last_timestamp_us=(
                self._log.stats.last_timestamp_us if self._log is not None else None
            ),
            error=self._error,
            truncated=self._log.truncated if self._log is not None else False,
            filter=self._filter,
            matches=self._matches,
            rows=self._rows,
            rows_truncated=self._rows_truncated,
            querying=self._querying,
            progress_records=self._progress_records,
            progress_bytes=self._progress_bytes,
            loading=self._state is HciState.LOADING,
        )
        return snapshot

    # ---- dispatch ---------------------------------------------------------------------

    def _dispatch(self, name: str, payload: object) -> None:
        """Call ``listener.<name>(payload)`` on every listener, outside the lock."""
        with self._cond:
            listeners = tuple(self._listeners)
        for listener in listeners:
            method = getattr(listener, name, None)
            if method is None:
                continue
            try:
                method(payload)
            except Exception:  # noqa: BLE001 - one bad listener must not stop the rest
                _LOG.exception("hci worker: listener %s failed", name)
