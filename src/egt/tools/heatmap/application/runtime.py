"""The heatmap worker runtime: one ``heatmap-worker`` thread that owns the pipeline.

Ownership model - the worker *exclusively* owns the :class:`FramePipeline` and
its :class:`~egt.tools.heatmap.domain.frame_store.FrameStore`. One condition
lock guards the ingest queue, the worker's mutations and the published
snapshot cache; other threads hold it only to enqueue, to take one frame out
or to read state. Listeners are never called and ``serial_source`` is never
entered while the lock is held (a listener may call ``snapshot()`` /
``read_frame()``; a serial worker blocked inside this runtime's callback would
deadlock). The lock is deliberately NOT re-entrant
(``Condition(threading.Lock())``): were a callback to be invoked holding it,
the worker would deadlock at once - and there is a test that says so.

Ingest - the runtime *is* the ``RawSourceListener``: ``on_chunks`` runs on the
serial tool's worker threads and only enqueues (bounded queue; a chunk that
does not fit is dropped and counted, and a drop marker keeps the hole where it
was in the stream). Everything else - splitting, rebuilding, file loading,
events - happens on the heatmap worker.

Idle means blocked: the worker waits on the condition and wakes only for
commands, ingested chunks or a pending deadline (frame notices, statistics,
idle flush of a held-back frame). With nothing to do there are no deadlines,
so an idle worker performs no loop passes at all.

A session this tool opened (``owned``) is closed by the worker as soon as the
tool stops reading it: at ``detach``, and when another source replaces it.
"""

from __future__ import annotations

import logging
import threading
from collections import deque
from collections.abc import Callable, Sequence
from dataclasses import dataclass
from pathlib import Path

from egt.shared.clock import Clock, SystemClock
from egt.tools.heatmap.application import messages as _messages
from egt.tools.heatmap.application.dtos import (
    FrameNotice,
    HeatmapSnapshot,
    RawChunk,
    SourceInfo,
    SourceKind,
)
from egt.tools.heatmap.application.pipeline import RETAINED_BYTES, FramePipeline
from egt.tools.heatmap.application.ports import FileSourcePort, SerialSourcePort, SourceError
from egt.tools.heatmap.domain.errors import FrameSpecError
from egt.tools.heatmap.domain.frame_decoder import FrameLayout
from egt.tools.heatmap.domain.frame_store import MAX_FRAMES, MAX_STORE_BYTES, StoredFrame
from egt.tools.heatmap.domain.spec import FrameSpec, is_count

_LOG = logging.getLogger(__name__)


# -- queue items (caller threads -> worker thread) ---------------------------------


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
    """Adopt ``info`` as the current source (``None`` = detached): frames restart at 0."""

    info: SourceInfo | None
    owned: bool


@dataclass(frozen=True, slots=True)
class _Load:
    """Read a whole file as the new current source."""

    source_id: str
    path: str


@dataclass(frozen=True, slots=True)
class _SetSpec:
    spec: FrameSpec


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


#: Commands that end a file load: another source, a detach, a clear.
_STRUCTURAL_COMMANDS = (_Switch, _Load, _Detach, _Clear)

#: How many sessions' latest reported states are remembered. A session that
#: failed before it was claimed is still described by its last report; the
#: table is bounded because session ids are created without limit.
_MAX_REMEMBERED_INFOS = 256


def _info_error(info: SourceInfo | None) -> str | None:
    """What a source's own report says about its health (``None``: nothing wrong)."""
    if info is None:
        return None
    if info.error:
        return info.error
    if not info.is_open:
        return _messages.source_closed(info.display_name)
    return None


class HeatmapRuntime:
    """The heatmap worker thread plus the state only it may mutate."""

    def __init__(
        self,
        *,
        serial_source: SerialSourcePort | None = None,
        file_source: FileSourcePort | None = None,
        clock: Clock | None = None,
        max_frames: int = MAX_FRAMES,
        max_bytes: int = MAX_STORE_BYTES,
        retained_bytes: int = RETAINED_BYTES,
        ingest_capacity: int = 256,
        max_file_bytes: int = 64 << 20,
        notice_interval_s: float = 0.04,
        stats_interval_s: float = 0.25,
        idle_flush_s: float = 0.15,
    ) -> None:
        self._serial_source = serial_source
        self._file_source = file_source
        self._clock = clock if clock is not None else SystemClock()
        self._ingest_capacity = max(int(ingest_capacity), 1)
        self._max_file_bytes = max(int(max_file_bytes), 1)
        self._notice_interval_ns = int(notice_interval_s * 1_000_000_000)
        self._stats_interval_ns = int(stats_interval_s * 1_000_000_000)
        self._idle_flush_ns = int(idle_flush_s * 1_000_000_000)
        self._cond = threading.Condition(threading.Lock())
        self._pending: deque[object] = deque()  # commands + chunk items, FIFO
        self._queued_chunks = 0  # chunks currently in ``_pending``
        # on_source_changed, not yet applied: one entry per session (the newest
        # wins), so a long file load cannot grow it without bound.
        self._pending_infos: dict[str, SourceInfo] = {}
        # Every session's latest report, applied or not: a failure that arrived
        # before the session was claimed must survive the claim (bounded FIFO).
        self._latest_infos: dict[str, SourceInfo] = {}
        self._latest_order: deque[str] = deque()
        self._listeners: list[object] = []
        self._stop = False
        self._loops = 0
        # session state (guarded by the lock; the pipeline is worker-owned and
        # mutated only under the lock as well)
        self._pipeline = FramePipeline(
            FrameSpec(), max_frames=max_frames, max_bytes=max_bytes, retained_bytes=retained_bytes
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
        self._noticed_total = 0
        self._last_notice_ns = 0
        self._last_stats_ns = 0
        self._last_activity_ns = 0
        self._stats_dirty = False
        self._idle_flush_armed = False
        self._structural_dirty = False
        self._published_key: tuple[object, ...] | None = None
        self._snapshot = HeatmapSnapshot(revision=0)
        self._thread = threading.Thread(target=self._run, name="heatmap-worker", daemon=True)
        self._thread.start()

    # ---- caller-thread surface (any thread) ------------------------------------------

    def post(self, command: Callable[[], None]) -> None:
        """Run ``command()`` on the worker, in FIFO order; never blocks."""
        with self._cond:
            if self._stop:
                return
            self._pending.append(command)
            self._cond.notify_all()

    def claim_source(self, source_id: str, info: SourceInfo, *, owned: bool) -> None:
        """Adopt ``source_id`` right away (records of it are accepted from now on).

        The pipeline itself is reset by the worker when it processes the
        switch, which is queued here under the same lock - chunks enqueued
        after this call are therefore split after the reset.
        """
        with self._cond:
            if self._stop:
                return
            owned = owned or source_id == self._owned_id  # our own session stays ours
            # A report that arrived before this claim (an open that failed, a
            # session that closed) is newer than the caller's guess: use it.
            info = self._latest_infos.get(source_id, info)
            # Taken here, under the same lock as the bookkeeping below: the id
            # would already be gone when the worker handles the switch.
            self._release_locked(source_id)
            self._generation += 1
            self._source_id = source_id
            self._source_info = info
            self._owned = owned
            self._owned_id = source_id if owned else None
            self._error = _info_error(info)
            self._pending.append(_Switch(info, owned))
            self._cond.notify_all()

    def post_load(self, path: str) -> None:
        """Read a whole file as the new current source (on the worker)."""
        with self._cond:
            if self._stop:
                return
            self._pending.append(_Load(f"file:{path}", path))
            self._cond.notify_all()

    def post_detach(self) -> None:
        """Drop the current source; a session this tool opened is closed by the worker."""
        with self._cond:
            if self._stop:
                return
            self._pending.append(_Detach())
            self._cond.notify_all()

    def post_set_spec(self, spec: FrameSpec) -> None:
        """Split the retained bytes again with ``spec`` (on the worker)."""
        with self._cond:
            if self._stop:
                return
            self._pending.append(_SetSpec(spec))
            self._cond.notify_all()

    def post_clear(self) -> None:
        """Forget the frames of the current source (on the worker)."""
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

    def snapshot(self) -> HeatmapSnapshot:
        """The state right now, built under the lock (O(1)).

        ``revision`` is ``0`` before anything was published. This is not the
        last *published* snapshot: frame growth alone is no event (the stats
        are throttled), and a caller that lines its frame indices up with what
        the history holds must not get a state a quarter of a second old.
        Pulling publishes nothing - the revision is the one of the last event.
        """
        with self._cond:
            return self._build_snapshot_locked(publish=False)

    def read_frame(self, index: int) -> tuple[StoredFrame, FrameLayout] | tuple[None, None]:
        """Take frame ``index`` out of the store, together with the layout that split it.

        The layout travels with the frame so the caller never decodes a frame
        with a newer specification. ``None, None`` when the store does not hold
        the index (not arrived yet, evicted, or from before the stream
        restarted). The frame's bytes are immutable ``bytes``: no copy beyond
        the one the store already made.

        Raises ``ValueError`` for a negative index or one that is not an
        integer.
        """
        if not is_count(index) or index < 0:
            raise ValueError(f"a frame index must be a non-negative int, got {index!r}")
        with self._cond:
            stored = self._pipeline.store.frame(index)
            if stored is None:
                return None, None
            return stored, self._pipeline.layout

    def add_listener(self, listener: object) -> Callable[[], None]:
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

    # ---- RawSourceListener (serial tool's worker threads; enqueue and return) --------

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
                # The drop marker keeps its queue position: the stream has its hole there.
                # Drops that follow each other with nothing queued in between are one
                # hole, whether they came in one call (a batch) or one call each (the
                # serial adapter delivers record by record). A command between two
                # drops carries no bytes: it must not split one hole into two.
                merged = False
                for index in range(len(self._pending) - 1, -1, -1):
                    queued = self._pending[index]
                    if isinstance(queued, _Dropped):
                        if queued.source_id == current:
                            self._pending[index] = _Dropped(queued.count + dropped, current)
                            merged = True
                        break
                    if isinstance(queued, (_Chunks, _Switch, _Load, _Detach)):
                        break  # bytes or another source came in between
                if not merged:
                    self._pending.append(_Dropped(dropped, current))
            if fitted or dropped:
                self._cond.notify_all()

    def on_source_changed(self, info: SourceInfo) -> None:
        with self._cond:
            if self._stop:
                return
            self._pending_infos[info.source_id] = info
            self._remember_infos_locked((info,))
            self._cond.notify_all()

    def _remember_infos_locked(self, infos: Sequence[SourceInfo]) -> None:
        """Keep each session's latest report (the newest wins; the table is bounded)."""
        for info in infos:
            if info.source_id not in self._latest_infos:
                self._latest_order.append(info.source_id)
                while len(self._latest_order) > _MAX_REMEMBERED_INFOS:
                    oldest = self._latest_order.popleft()
                    self._latest_infos.pop(oldest, None)
            self._latest_infos[info.source_id] = info

    # ---- worker thread (from here on: this object is single-threaded) ----------------

    def _run(self) -> None:
        while True:
            try:
                if self._step():
                    return
            except Exception as exc:
                _LOG.exception("heatmap worker: unexpected failure in the main loop")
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
        if store.total > self._noticed_total:
            due.append(self._last_notice_ns + self._notice_interval_ns)
        if self._stats_dirty:
            due.append(self._last_stats_ns + self._stats_interval_ns)
        if self._idle_flush_armed:
            due.append(self._last_activity_ns + self._idle_flush_ns)
        if not due:
            return None
        return max((min(due) - now) / 1_000_000_000, 0.0)

    def _process(self, items: list[object]) -> None:
        for index, item in enumerate(items):
            with self._cond:
                if self._stop:
                    return
            if isinstance(item, _Load) and _has_structural_command(items[index + 1 :]):
                # The batch already holds the switch that replaces this load:
                # starting to read the file would only delay it.
                continue
            try:
                self._handle_item(item)
            except Exception as exc:
                _LOG.exception("heatmap worker: item %r failed", item)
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
        elif isinstance(item, _SetSpec):
            self._apply_set_spec(item)
        elif isinstance(item, _Clear):
            self._apply_clear()
        elif isinstance(item, _Refresh):
            self._refresh_sources()
        elif callable(item):
            item()
        else:  # pragma: no cover - defensive
            raise AssertionError(f"unknown queue item: {item!r}")

    # -- ingest ------------------------------------------------------------------------

    def _apply_chunks(self, chunks: tuple[RawChunk, ...]) -> None:
        if not chunks:
            return
        with self._cond:
            # Enqueued while its source was the current one. A load or a detach
            # queued ahead of it makes it the bytes of a source that is gone:
            # split all the same, they would land in the file's frames.
            if self._stop or self._source_id != chunks[0].source_id:
                return
        for chunk in chunks:
            with self._cond:
                if self._stop:
                    return
                added = self._pipeline.feed(chunk.data, timestamp_ns=chunk.timestamp_ns)
                if added:
                    self._stats_dirty = True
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

    # -- source switches -----------------------------------------------------------------

    def _apply_switch(self, item: _Switch) -> None:
        info = item.info
        with self._cond:
            if self._stop:
                return
            self._generation += 1
            source_id = info.source_id if info is not None else None
            # The session may have reported again after the switch was queued
            # (closed, failed): the latest report is the one to install.
            if source_id is not None:
                info = self._latest_infos.get(source_id, info)
            self._source_id = source_id
            self._source_info = info
            self._owned = item.owned
            self._owned_id = source_id if item.owned and source_id is not None else None
            self._error = _info_error(info)
            self._loading = False
            self._dropped_chunks = 0  # the counters belong to the stream that just ended
            self._pipeline.start_over()
            self._reset_event_bookkeeping_locked()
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
            # The stream ends here: the frame held for a look-ahead that will
            # never come is still a frame the tool received.
            if self._pipeline.finish():
                self._stats_dirty = True
            self._structural_dirty = True  # the frames stay readable
        self._drain_releases()
        self._flush_events()

    def _apply_load(self, item: _Load) -> None:
        file_source = self._file_source
        if file_source is None:  # the service guards this; defensive
            _LOG.warning("heatmap worker: load_file without a file source backend: %r", item.path)
            return
        path = Path(item.path)
        with self._cond:
            if self._stop:
                return
            self._error = None  # the new source starts clean - unless its own close fails
            self._release_locked(item.source_id)
        self._drain_releases()  # before the file is read: a load may take a while
        with self._cond:
            if self._stop:
                return
            self._generation += 1
            generation = self._generation
            self._source_id = item.source_id
            self._source_info = SourceInfo(item.source_id, SourceKind.FILE, item.path, is_open=True)
            self._owned = False
            # Not ``_error = None``: a close that failed above must reach the snapshot.
            self._loading = True
            self._dropped_chunks = 0  # the counters belong to the stream that just ended
            self._pipeline.start_over()
            self._reset_event_bookkeeping_locked()
            self._structural_dirty = True
            snapshot = self._build_snapshot_locked()
        self._dispatch("on_snapshot", snapshot)
        error: str | None = None
        try:
            size = file_source.size(path)  # BEFORE reading: a too large file is not read at all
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
                    # Read to the end: the decoder releases the frame it held
                    # back for a look-ahead that never comes.
                    with self._cond:
                        if self._generation == generation:
                            added = self._pipeline.finish()
                            if added:
                                self._stats_dirty = True
                    self._flush_events()
        except (SourceError, OSError, FrameSpecError) as exc:
            error = str(exc)
        with self._cond:
            if self._generation == generation and not self._stop:
                self._loading = False
                if error is not None:  # the load's own failure joins a close failure, if any
                    self._error = error if self._error is None else f"{error}；{self._error}"
                snapshot = self._build_snapshot_locked()
            else:
                snapshot = None  # a switch took over: it publishes its own state
        if snapshot is not None:
            self._dispatch("on_snapshot", snapshot)

    def _apply_set_spec(self, item: _SetSpec) -> None:
        with self._cond:
            if self._stop:
                return
            self._pipeline.rebuild(item.spec)
            self._reset_event_bookkeeping_locked()
            # The rebuild feeds the retained bytes again, so the new decoder is
            # holding the same look-ahead frame the stream was: without arming
            # the idle flush it would stay hidden until the next chunk arrived.
            self._idle_flush_armed = self._pipeline.holds_pending_output
            self._last_activity_ns = self._clock.monotonic_ns()
            self._error = None  # an action that worked: the last failure is history
            self._structural_dirty = True

    def _apply_clear(self) -> None:
        with self._cond:
            if self._stop:
                return
            self._pipeline.clear()
            self._reset_event_bookkeeping_locked()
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

    def _reset_event_bookkeeping_locked(self) -> None:
        """Frame numbering restarts at 0: notices, deadlines and stats follow."""
        self._noticed_total = 0
        self._last_notice_ns = 0
        self._stats_dirty = False
        self._idle_flush_armed = False

    # -- source info events ----------------------------------------------------------------

    def _apply_source_infos(self) -> None:
        with self._cond:
            infos = list(self._pending_infos.values())  # copy: clear() must not empty it
            self._pending_infos.clear()
            self._remember_infos_locked(infos)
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

    # -- timers and events -----------------------------------------------------------------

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
        """Publish what is due, in order: snapshot, then frame notices, then stats."""
        now = self._clock.monotonic_ns()
        snapshot = notice = stats = None
        with self._cond:
            if self._stop:
                return
            key = self._structural_key_locked()
            if self._structural_dirty or key != self._published_key:
                snapshot = self._build_snapshot_locked()
                self._published_key = key
                self._structural_dirty = False
            store = self._pipeline.store
            if store.total > self._noticed_total and (
                now - self._last_notice_ns >= self._notice_interval_ns
            ):
                notice = FrameNotice(
                    first_index=store.first_index, latest=store.total - 1, total=store.total
                )
                self._noticed_total = store.total
                self._last_notice_ns = now
            if self._stats_dirty and now - self._last_stats_ns >= self._stats_interval_ns:
                self._last_stats_ns = now
                self._stats_dirty = False
                stats = self._build_snapshot_locked()
        if snapshot is not None:
            self._dispatch("on_snapshot", snapshot)
        if notice is not None:
            self._dispatch("on_frames", notice)
        if stats is not None:
            self._dispatch("on_stats", stats)

    def _structural_key_locked(self) -> tuple[object, ...]:
        """What makes a snapshot structural (frame growth alone does not)."""
        return (
            self._source_info,
            self._owned,
            self._pipeline.spec,
            self._error,
            self._loading,
            self._sources,
        )

    def _build_snapshot_locked(self, *, publish: bool = True) -> HeatmapSnapshot:
        """Build the snapshot; ``publish`` makes it the current revision's published state."""
        store = self._pipeline.store
        stats = self._pipeline.stats
        latest = store.latest
        if publish:
            self._revision += 1
        self._snapshot = HeatmapSnapshot(
            revision=self._revision,
            source=self._source_info,
            owned=self._owned,
            spec=self._pipeline.spec,
            total=store.total,
            first_index=store.first_index,
            retained=store.count,
            dropped_frames=store.dropped_frames,
            latest_timestamp_ns=latest.timestamp_ns if latest is not None else None,
            gaps=stats.gaps,
            skipped_bytes=stats.skipped_bytes,
            retained_dropped_bytes=stats.retained_dropped_bytes,
            dropped_chunks=self._dropped_chunks,
            sources=self._sources,
            loading=self._loading,
            error=self._error,
        )
        return self._snapshot

    # -- dispatch and bug containment ------------------------------------------------------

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
                _LOG.exception("heatmap worker: listener %s failed", name)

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
                _LOG.exception("heatmap worker: resetting the pipeline state failed")
            snapshot = self._build_snapshot_locked()
        self._dispatch("on_snapshot", snapshot)


def _has_structural_command(pending: deque[object]) -> bool:
    """Whether a queued command starts another source (a running load stops for it)."""
    return any(isinstance(item, _STRUCTURAL_COMMANDS) for item in pending)
