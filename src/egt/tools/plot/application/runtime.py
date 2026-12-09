"""The plot worker runtime: one ``plot-worker`` thread that owns the pipeline.

Ownership model - the worker *exclusively* owns the :class:`StreamPipeline`
and its :class:`SeriesStore`. One condition lock guards the ingest queue, the
worker's mutations and the published snapshot cache; other threads hold it
only to enqueue, to copy rows or to read state. Listeners are never called and
``serial_source`` is never entered while the lock is held (a listener may call
``snapshot()`` / ``read_rows()``; a serial worker blocked inside this
runtime's callback would deadlock).

Ingest - the runtime *is* the ``RawSourceListener``: ``on_chunks`` runs on the
serial tool's worker threads and only enqueues (bounded queue; a chunk that
does not fit is dropped and counted, and a drop marker keeps the curve broken
at the right place). Everything else - parsing, rebuilding, file loading,
events - happens on the plot worker.

Idle means blocked: the worker waits on the condition and wakes only for
commands, ingested chunks or a pending deadline (row batches, statistics,
binary idle flush). With nothing to do there are no deadlines, so an idle
worker performs no loop passes at all.

A session this tool opened (``owned``) is closed by the worker as soon as the
tool stops reading it: at ``detach``, and when another source replaces it.
"""

from __future__ import annotations

import logging
import threading
from collections import deque
from collections.abc import Callable, Sequence
from dataclasses import dataclass, replace
from pathlib import Path

from egt.shared.clock import Clock, SystemClock
from egt.tools.plot.application import messages as _messages
from egt.tools.plot.application.dtos import (
    PlotSnapshot,
    RawChunk,
    RowBatch,
    SeriesStats,
    SourceInfo,
    SourceKind,
)
from egt.tools.plot.application.facade import READ_CHUNK_ROWS, Unsubscribe
from egt.tools.plot.application.pipeline import RETAINED_BYTES, StreamPipeline
from egt.tools.plot.application.ports import (
    FileSourcePort,
    SerialSourcePort,
    SourceError,
)
from egt.tools.plot.domain.errors import ParserSpecError
from egt.tools.plot.domain.spec import ParserSpec

_LOG = logging.getLogger(__name__)


# -- queue items (caller threads -> worker thread) -----------------------------


@dataclass(frozen=True, slots=True)
class _Chunks:
    """Chunks of the current source, oldest first."""

    chunks: tuple[RawChunk, ...]


@dataclass(frozen=True, slots=True)
class _Dropped:
    """Chunks the ingest queue could not take: a hole in the stream at this position."""

    count: int
    source_id: str


@dataclass(frozen=True, slots=True)
class _Switch:
    """Adopt ``info`` as the current source (``None`` = detached): rows restart at 0."""

    info: SourceInfo | None
    owned: bool
    stream_complete: bool = False


@dataclass(frozen=True, slots=True)
class _Load:
    """Read a whole file as the new current source."""

    source_id: str
    path: str
    encoding: str


@dataclass(frozen=True, slots=True)
class _SetParser:
    spec: ParserSpec


@dataclass(frozen=True, slots=True)
class _Clear:
    pass


@dataclass(frozen=True, slots=True)
class _Detach:
    pass


@dataclass(frozen=True, slots=True)
class _Refresh:
    pass


@dataclass(frozen=True, slots=True)
class _Released:
    """An owned session that stopped being the current source: to close."""

    source_id: str
    display_name: str


#: Commands that start a different source: a file load stops when one is queued.
_STRUCTURAL_COMMANDS = (_Switch, _Load, _Detach)


class PlotRuntime:
    """The plot worker thread plus the state only it may mutate."""

    def __init__(
        self,
        *,
        serial_source: SerialSourcePort | None = None,
        file_source: FileSourcePort | None = None,
        max_rows: int = 200_000,
        retained_bytes: int = RETAINED_BYTES,
        ingest_capacity: int = 256,
        max_file_bytes: int = 32 << 20,
        batch_interval_s: float = 0.04,
        batch_rows: int = 5000,
        stats_interval_s: float = 0.25,
        idle_flush_s: float = 0.15,
        clock: Clock | None = None,
    ) -> None:
        self._serial_source = serial_source
        self._file_source = file_source
        self._clock = clock if clock is not None else SystemClock()
        self._ingest_capacity = max(int(ingest_capacity), 1)
        self._max_file_bytes = max(int(max_file_bytes), 1)
        self._batch_interval_ns = int(batch_interval_s * 1_000_000_000)
        self._batch_rows = max(int(batch_rows), 1)
        self._stats_interval_ns = int(stats_interval_s * 1_000_000_000)
        self._idle_flush_ns = int(idle_flush_s * 1_000_000_000)
        self._cond = threading.Condition(threading.Lock())
        self._pending: deque[object] = deque()  # commands + chunk items, FIFO
        self._queued_chunks = 0  # chunks currently in ``_pending``
        self._pending_infos: list[SourceInfo] = []  # on_source_changed, not yet applied
        self._listeners: list[object] = []
        self._stop = False
        self._loops = 0
        # session state (guarded by the lock; the pipeline is worker-owned and
        # mutated only under the lock as well)
        self._pipeline = StreamPipeline(
            ParserSpec(), max_rows=max_rows, retained_bytes=retained_bytes
        )
        self._generation = 0
        self._revision = 0
        self._source_id: str | None = None
        self._source_info: SourceInfo | None = None
        self._owned = False
        self._owned_id: str | None = None
        self._to_close: deque[_Released] = deque()  # owned sessions waiting for their close
        self._error: str | None = None
        self._loading = False
        self._sources: tuple[SourceInfo, ...] = ()
        self._dropped_chunks = 0
        # event bookkeeping (worker thread)
        self._batched_until = 0
        self._last_batch_ns = 0
        self._last_stats_ns = 0
        self._last_activity_ns = 0
        self._stats_dirty = False
        self._idle_flush_armed = False
        self._structural_dirty = False
        self._published_key: tuple[object, ...] | None = None
        self._capped_announced = False  # the store refused a series and it was said once
        self._snapshot = PlotSnapshot(revision=0)
        self._thread = threading.Thread(target=self._run, name="plot-worker", daemon=True)
        self._thread.start()

    # ---- caller-thread surface (any thread) -----------------------------------------

    def post(self, command: Callable[[], None]) -> None:
        """Run ``command()`` on the worker, in FIFO order; never blocks."""
        with self._cond:
            if self._stop:
                return
            self._pending.append(command)
            self._cond.notify_all()

    def claim_source(
        self, source_id: str, info: SourceInfo, *, owned: bool, stream_complete: bool = False
    ) -> None:
        """Adopt ``source_id`` right away (records of it are accepted from now on).

        ``stream_complete`` says the retained bytes will start at the beginning
        of the stream (a session this tool just asked to open) - otherwise a
        later textual rebuild trims the bytes before the first terminator, for
        a session that may already have been mid-line when we subscribed.

        The pipeline itself is reset by the worker when it processes the
        switch, which is queued here under the same lock - chunks enqueued
        after this call are therefore parsed after the reset.
        """
        with self._cond:
            if self._stop:
                return
            owned = owned or source_id == self._owned_id  # our own session stays ours
            # Taken here, under the same lock as the bookkeeping below: the id
            # would already be gone when the worker handles the switch.
            self._release_locked(source_id)
            self._generation += 1
            self._source_id = source_id
            self._source_info = info
            self._owned = owned
            self._owned_id = source_id if owned else None
            self._error = None
            self._pending.append(_Switch(info, owned, stream_complete))
            self._cond.notify_all()

    def post_load(self, path: str, encoding: str) -> None:
        """Read a whole file as the new current source (on the worker)."""
        with self._cond:
            if self._stop:
                return
            self._pending.append(_Load(f"file:{path}", path, encoding))
            self._cond.notify_all()

    def post_detach(self) -> None:
        """Drop the current source; a session this tool opened is closed by the worker."""
        with self._cond:
            if self._stop:
                return
            self._pending.append(_Detach())
            self._cond.notify_all()

    def post_set_parser(self, spec: ParserSpec) -> None:
        """Rebuild the rows from the retained bytes with ``spec`` (on the worker)."""
        with self._cond:
            if self._stop:
                return
            self._pending.append(_SetParser(spec))
            self._cond.notify_all()

    def post_clear(self) -> None:
        """Forget the rows of the current source (on the worker)."""
        with self._cond:
            if self._stop:
                return
            self._pending.append(_Clear())
            self._cond.notify_all()

    def refresh_sources(self) -> None:
        """Ask the serial source for its session list again (on the worker)."""
        with self._cond:
            if self._stop:
                return
            self._pending.append(_Refresh())
            self._cond.notify_all()

    def snapshot(self) -> PlotSnapshot:
        """The latest published snapshot (O(1)); ``revision=0`` before anything happened."""
        with self._cond:
            return self._snapshot

    def read_rows(self, start_index: int, end_index: int) -> RowBatch | None:
        """Copy rows ``[start, end)``, at most ``READ_CHUNK_ROWS``; ``None`` if nothing retained."""
        with self._cond:
            store = self._pipeline.store
            start = max(start_index, store.first_index)
            end = min(end_index, store.end_index)
            if end <= start:
                return None
            end = min(end, start + READ_CHUNK_ROWS)
            first, timestamps, columns = store.read(start, end)
        return RowBatch(
            first,
            tuple(name for name, _ in columns),
            timestamps,
            tuple(column for _, column in columns),
        )

    def add_listener(self, listener: object) -> Unsubscribe:
        """Start delivering events to ``listener``; returns the unsubscriber."""

        def _unsubscribe() -> None:
            with self._cond:
                try:
                    self._listeners.remove(listener)
                except ValueError:
                    pass  # already removed: unsubscribing twice is not an error

        with self._cond:
            self._listeners.append(listener)
        return _unsubscribe

    def drop_listeners(self) -> None:
        """Forget every listener (shutdown)."""
        with self._cond:
            self._listeners.clear()

    def stop(self, timeout_s: float) -> bool:
        """Ask the worker to exit and join it; True when it ended in time."""
        with self._cond:
            self._stop = True
            self._cond.notify_all()
        thread = self._thread
        if thread is None:  # pragma: no cover - the thread starts in the constructor
            return True
        thread.join(max(timeout_s, 0.0))
        return not thread.is_alive()

    def take_releases(self) -> list[_Released]:
        """The owned sessions still to be closed once the worker has stopped.

        Returns, and forgets, every session waiting for its close plus the one
        this tool opened and is still reading. Called by the owner's shutdown
        path: the worker is gone there, so the caller closes them itself.
        """
        with self._cond:
            pending = list(self._to_close)
            self._to_close.clear()
            if self._owned_id is not None:
                name = self._source_info.display_name if self._source_info is not None else None
                pending.append(_Released(self._owned_id, name or self._owned_id))
                self._owned_id = None
            return pending

    def note_failure(self, text: str) -> None:
        """Publish a failure found once the worker had stopped.

        The shutdown path closes a session this tool opened after the worker is
        gone, so no listener is left to hear of a close that fails: ``snapshot()``
        keeps answering, and that is where it goes.
        """
        with self._cond:
            self._error = text
            self._build_snapshot_locked()

    @property
    def loops(self) -> int:
        """Worker loop passes so far (diagnostic: an idle worker does not grow it)."""
        with self._cond:
            return self._loops

    # ---- RawSourceListener (serial tool's worker threads; enqueue and return) -------

    def on_chunks(self, chunks: Sequence[RawChunk]) -> None:
        with self._cond:
            if self._stop:
                return
            current = self._source_id
            fitted: list[RawChunk] = []
            dropped = 0
            for chunk in chunks:
                if chunk.source_id != current:
                    continue  # another source's bytes: ignored without counting
                if self._queued_chunks >= self._ingest_capacity:
                    dropped += 1
                    continue
                fitted.append(chunk)
                self._queued_chunks += 1
            if fitted:
                self._pending.append(_Chunks(tuple(fitted)))
            if dropped:
                # The drop marker keeps its queue position: the curve breaks there.
                self._pending.append(_Dropped(dropped, current))
            if fitted or dropped:
                self._cond.notify_all()

    def on_source_changed(self, info: SourceInfo) -> None:
        with self._cond:
            if self._stop:
                return
            self._pending_infos.append(info)
            self._cond.notify_all()

    # ---- worker thread (from here on: this object is single-threaded) ---------------

    def _run(self) -> None:
        while True:
            try:
                if self._step():
                    return
            except Exception as exc:
                _LOG.exception("plot worker: unexpected failure in the main loop")
                self._contain_bug(exc)

    def _step(self) -> bool:
        """One loop pass; True when the worker should exit."""
        with self._cond:
            self._loops += 1
            if self._stop:
                return True
            if not self._pending and not self._pending_infos:
                timeout = self._wait_timeout_locked()
                if timeout is None:
                    self._cond.wait()
                elif timeout > 0:
                    self._cond.wait(timeout)
            if self._stop:
                return True
            items = list(self._pending)
            self._pending.clear()
            self._queued_chunks = 0
        self._process(items)
        return False

    def _wait_timeout_locked(self) -> float | None:
        """Seconds until the nearest pending deadline; ``None`` = nothing pending."""
        now = self._clock.monotonic_ns()
        due: list[int] = []
        store = self._pipeline.store
        if store.end_index > self._batched_until:
            due.append(self._last_batch_ns + self._batch_interval_ns)
        if self._stats_dirty:
            due.append(self._last_stats_ns + self._stats_interval_ns)
        if self._idle_flush_armed:
            due.append(self._last_activity_ns + self._idle_flush_ns)
        if not due:
            return None
        return max((min(due) - now) / 1_000_000_000, 0.0)

    def _process(self, items: list[object]) -> None:
        for item in items:
            with self._cond:
                if self._stop:
                    return
            try:
                self._handle_item(item)
            except Exception as exc:
                _LOG.exception("plot worker: item %r failed", item)
                self._contain_bug(exc)
        self._drain_releases()
        self._apply_source_infos()
        self._timer_step()

    def _handle_item(self, item: object) -> None:
        if isinstance(item, _Chunks):
            self._apply_chunks(item.chunks)
        elif isinstance(item, _Dropped):
            self._apply_dropped(item)
        elif isinstance(item, _Switch):
            self._apply_switch(item)
        elif isinstance(item, _Detach):
            self._apply_detach()
        elif isinstance(item, _Load):
            self._apply_load(item)
        elif isinstance(item, _SetParser):
            self._apply_set_parser(item)
        elif isinstance(item, _Clear):
            self._apply_clear()
        elif isinstance(item, _Refresh):
            self._refresh_sources()
        elif callable(item):
            item()
        else:  # pragma: no cover - defensive
            raise AssertionError(f"unknown queue item: {item!r}")

    # -- ingest ------------------------------------------------------------------

    def _apply_chunks(self, chunks: tuple[RawChunk, ...]) -> None:
        if not chunks:
            return
        with self._cond:
            # Enqueued while its source was the current one. A load or a detach
            # queued ahead of it makes it the bytes of a source that is gone:
            # parsed all the same, they would land in the file's rows.
            if self._stop or self._source_id != chunks[0].source_id:
                return
        for chunk in chunks:
            with self._cond:
                if self._stop:
                    return
                added = self._pipeline.feed(chunk.data, timestamp_ns=chunk.timestamp_ns)
                if added:
                    self._stats_dirty = True
                if self._pipeline.spec.is_binary:
                    self._idle_flush_armed = self._pipeline.holds_pending_output
                self._last_activity_ns = self._clock.monotonic_ns()
        self._flush_events()

    def _apply_dropped(self, item: _Dropped) -> None:
        with self._cond:
            if self._stop or self._source_id != item.source_id:
                return  # a hole in a stream that is no longer read is no hole here
            self._pipeline.note_drop()
            self._dropped_chunks += item.count
            self._error = _messages.chunks_dropped(self._dropped_chunks)

    # -- source switches -----------------------------------------------------------

    def _apply_switch(self, item: _Switch) -> None:
        info = item.info
        with self._cond:
            if self._stop:
                return
            self._generation += 1
            self._source_id = info.source_id if info is not None else None
            self._source_info = info
            self._owned = item.owned
            self._owned_id = info.source_id if item.owned and info is not None else None
            self._error = None
            self._loading = False
            self._dropped_chunks = 0  # the counters belong to the stream that just ended
            self._pipeline.start_over()
            if self._starts_mid_line(info, item.stream_complete):
                self._pipeline.mark_stream_incomplete()
            self._reset_parse_bookkeeping_locked()
            if info is not None:
                self._apply_encoding_locked(info.encoding)
            self._structural_dirty = True
        self._drain_releases()
        self._flush_events()

    def _apply_detach(self) -> None:
        with self._cond:
            if self._stop:
                return
            self._generation += 1
            self._release_locked(None)
            self._source_id = None
            self._source_info = None
            self._owned = False
            self._error = None
            self._loading = False
            self._idle_flush_armed = False
            self._structural_dirty = True  # the rows stay readable
        self._drain_releases()
        self._flush_events()

    def _apply_load(self, item: _Load) -> None:
        file_source = self._file_source
        if file_source is None:  # the service guards this; defensive
            _LOG.warning("plot worker: load_file without a file source backend: %r", item.path)
            return
        path = Path(item.path)
        with self._cond:
            if self._stop:
                return
            self._release_locked(item.source_id)
        self._drain_releases()  # before the file is read: a load may take a while
        with self._cond:
            if self._stop:
                return
            self._generation += 1
            generation = self._generation
            self._source_id = item.source_id
            self._source_info = SourceInfo(
                item.source_id, SourceKind.FILE, item.path, is_open=True, encoding=item.encoding
            )
            self._owned = False
            self._error = None
            self._loading = True
            self._dropped_chunks = 0  # the counters belong to the stream that just ended
            self._pipeline.start_over()
            self._apply_encoding_locked(item.encoding)
            self._reset_parse_bookkeeping_locked()
            self._structural_dirty = True
            snapshot = self._build_snapshot_locked()
        self._dispatch("on_snapshot", snapshot)
        error: str | None = None
        try:
            size = file_source.size(path)
            if size == 0:
                error = _messages.file_empty(item.path)
            elif size > self._max_file_bytes:
                error = _messages.file_too_large(item.path, size, self._max_file_bytes)
            else:
                chunks = file_source.chunks(path, max_bytes=self._max_file_bytes)
                for data in chunks:
                    with self._cond:
                        if (
                            self._stop
                            or self._generation != generation
                            or _has_structural_command(self._pending)
                        ):
                            break
                        added = self._pipeline.feed(data, timestamp_ns=self._clock.now_ns())
                        if added:
                            self._stats_dirty = True
                    self._flush_events()
                else:
                    # Read to the end: the last line has no terminator behind it.
                    with self._cond:
                        if self._generation == generation:
                            added = self._pipeline.finish()
                            if added:
                                self._stats_dirty = True
                    self._flush_events()
        except (SourceError, OSError, ParserSpecError) as exc:
            error = str(exc)
        with self._cond:
            if self._generation == generation and not self._stop:
                self._loading = False
                if error is not None:
                    self._error = error
                snapshot = self._build_snapshot_locked()
            else:
                snapshot = None  # a switch took over: it publishes its own state
        if snapshot is not None:
            self._dispatch("on_snapshot", snapshot)

    def _apply_set_parser(self, item: _SetParser) -> None:
        with self._cond:
            if self._stop:
                return
            self._pipeline.rebuild(item.spec)
            self._reset_parse_bookkeeping_locked()
            self._structural_dirty = True

    def _apply_clear(self) -> None:
        with self._cond:
            if self._stop:
                return
            self._pipeline.clear()
            self._reset_parse_bookkeeping_locked()
            self._error = None
            self._dropped_chunks = 0
            self._structural_dirty = True

    def _release_locked(self, next_source_id: str | None) -> None:
        """Queue the owned session that ``next_source_id`` replaces (under the lock).

        Clearing it from the bookkeeping here is what keeps it from being
        handed over twice; :meth:`_drain_releases` or :meth:`take_releases`
        closes it exactly once.
        """
        owned = self._owned_id
        if owned is None or owned == next_source_id:
            return
        name = self._source_info.display_name if self._source_info is not None else owned
        self._owned_id = None
        self._to_close.append(_Released(owned, name))

    def _drain_releases(self) -> None:
        """Close every session released so far (worker thread, outside the lock).

        A close that fails is published in the snapshot: an action on hardware
        the user asked for must not fail into the log only.
        """
        with self._cond:
            pending = list(self._to_close)
            self._to_close.clear()
        failure: str | None = None
        for released in pending:
            failure = self._close_released(released) or failure
        if failure is not None:
            with self._cond:
                self._error = failure
                self._structural_dirty = True

    def _close_released(self, released: _Released) -> str | None:
        """Close a session this tool opened and no longer reads; the failure sentence, if any."""
        if self._serial_source is None:
            return None
        try:
            self._serial_source.close(released.source_id)
        except Exception as exc:  # noqa: BLE001 - reported through the snapshot
            failure = _messages.owned_session_close_failed(released.display_name, str(exc))
            # The sentence goes to the workbench log as well: the snapshot only
            # reaches a pane that is still listening, and a close that fails
            # after the pane went away has no other way to the user.
            _LOG.error("%s", failure, exc_info=True)
            return failure
        return None

    @staticmethod
    def _starts_mid_line(info: SourceInfo | None, stream_complete: bool) -> bool:
        """Whether the first bytes of the new source may be the tail of a line.

        Not for a session opened by this tool (its bytes start with the
        stream), nor for one that hands over whole lines, nor for a file.
        """
        if info is None or stream_complete or info.kind is not SourceKind.SERIAL:
            return False
        return not info.line_framed

    def _reset_parse_bookkeeping_locked(self) -> None:
        """Row numbering restarts at 0: batches, deadlines and the cap notice follow."""
        self._batched_until = 0
        self._last_batch_ns = 0
        self._stats_dirty = False
        self._idle_flush_armed = False
        self._capped_announced = False

    def _apply_encoding_locked(self, encoding: str) -> None:
        try:
            self._pipeline.encoding = encoding
        except ParserSpecError as exc:
            _LOG.warning("plot worker: source encoding rejected: %s", exc)

    # -- source info events ----------------------------------------------------------

    def _apply_source_infos(self) -> None:
        with self._cond:
            infos = list(self._pending_infos)  # a copy: clear() below must not empty it
            self._pending_infos.clear()
        for info in infos:
            with self._cond:
                if self._stop or self._source_id != info.source_id:
                    continue
                old = self._source_info
                if old == info:
                    continue
                if info.error:
                    error = info.error  # the adapter delivers a finished sentence
                elif not info.is_open:
                    error = _messages.source_closed(info.display_name)
                elif old is None or not old.is_open:
                    error = None  # the source is back: an earlier failure is stale
                else:
                    error = self._error
                self._error = error
                self._source_info = info
                if info.encoding != self._pipeline.encoding:
                    self._apply_encoding_locked(info.encoding)
                self._structural_dirty = True
        if infos:
            self._refresh_sources()

    def _refresh_sources(self) -> None:
        serial = self._serial_source
        if serial is None:
            return
        sessions = tuple(serial.sessions())  # outside the lock: may block briefly
        with self._cond:
            if self._stop:
                return
            self._sources = sessions
        self._flush_events()

    # -- timers and events -------------------------------------------------------------

    def _timer_step(self) -> None:
        now = self._clock.monotonic_ns()
        with self._cond:
            if self._stop:
                return
            if self._idle_flush_armed and now - self._last_activity_ns >= self._idle_flush_ns:
                added = self._pipeline.flush()
                self._idle_flush_armed = self._pipeline.holds_pending_output
                if added:
                    self._stats_dirty = True
        self._flush_events()

    def _flush_events(self) -> None:
        """Publish what is due, in order: snapshot, then rows, then stats."""
        now = self._clock.monotonic_ns()
        snapshot = batch = stats = None
        with self._cond:
            if self._stop:
                return
            self._announce_capped_locked()
            key = self._structural_key_locked()
            if self._structural_dirty or key != self._published_key:
                snapshot = self._build_snapshot_locked()
                self._published_key = key
                self._structural_dirty = False
            store = self._pipeline.store
            pending_rows = store.end_index - self._batched_until
            if pending_rows > 0 and (
                pending_rows >= self._batch_rows
                or now - self._last_batch_ns >= self._batch_interval_ns
            ):
                start = self._batched_until
                end = min(store.end_index, start + self._batch_rows)
                first, timestamps, columns = store.read(start, end)
                batch = RowBatch(
                    first,
                    tuple(name for name, _ in columns),
                    timestamps,
                    tuple(column for _, column in columns),
                )
                self._batched_until = end
                self._last_batch_ns = now
            if self._stats_dirty and now - self._last_stats_ns >= self._stats_interval_ns:
                self._last_stats_ns = now
                self._stats_dirty = False
                stats = self._build_snapshot_locked()
        if snapshot is not None:
            self._dispatch("on_snapshot", snapshot)
        if batch is not None:
            self._dispatch("on_rows", batch)
        if stats is not None:
            self._dispatch("on_stats", stats)

    def _announce_capped_locked(self) -> None:
        """Say it once when the store stopped taking series: what is not drawn must be said.

        The count stays visible in every snapshot (``undrawn_values``); the
        sentence yields to an error that is already on show.
        """
        store = self._pipeline.store
        if store.series_full and not self._capped_announced:
            self._capped_announced = True
            self._structural_dirty = True
            if self._error is None:
                self._error = _messages.series_capped(store.max_series, store.undrawn_values)

    def _structural_key_locked(self) -> tuple[object, ...]:
        """What makes a snapshot structural (row growth alone does not)."""
        store = self._pipeline.store
        return (
            self._source_info,
            self._owned,
            self._pipeline.spec,
            store.series,
            self._error,
            self._loading,
            self._sources,
        )

    def _build_snapshot_locked(self) -> PlotSnapshot:
        store = self._pipeline.store
        self._revision += 1
        series = tuple(
            SeriesStats(
                name,
                column_stats.count,
                column_stats.minimum,
                column_stats.maximum,
                column_stats.last,
            )
            for name in store.series
            for column_stats in (store.stats(name),)
        )
        parse = replace(self._pipeline.stats, dropped_chunks=self._dropped_chunks)
        self._snapshot = PlotSnapshot(
            revision=self._revision,
            source=self._source_info,
            owned=self._owned,
            parser=self._pipeline.spec,
            series=series,
            rows=store.end_index,
            retained=store.row_count,
            dropped_rows=store.dropped_rows,
            undrawn_values=store.undrawn_values,
            parse=parse,
            sources=self._sources,
            loading=self._loading,
            error=self._error,
        )
        return self._snapshot

    # -- dispatch and bug containment ---------------------------------------------------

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
            except Exception:
                _LOG.exception("plot worker: listener %s failed", name)

    def _contain_bug(self, exc: Exception) -> None:
        """An unexpected exception must not kill the worker: report, reset, go on."""
        with self._cond:
            name = self._source_info.display_name if self._source_info is not None else "?"
            self._error = _messages.source_failed(name, repr(exc))
            self._loading = False
            self._structural_dirty = True
            try:
                self._pipeline.reset_partial_state()
            except Exception:
                _LOG.exception("plot worker: resetting the pipeline state failed")
            snapshot = self._build_snapshot_locked()
        self._dispatch("on_snapshot", snapshot)


def _has_structural_command(pending: deque[object]) -> bool:
    """Whether a queued command starts another source (a running load stops for it)."""
    return any(isinstance(item, _STRUCTURAL_COMMANDS) for item in pending)
