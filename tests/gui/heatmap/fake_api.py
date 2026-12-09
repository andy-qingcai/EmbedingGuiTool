"""In-memory ``HeatmapApi`` for GUI tests - no threads of its own.

Listeners are invoked synchronously on the *caller's* thread, exactly like the
real service: calling ``feed`` from a ``threading.Thread`` exercises the same
cross-thread path the bridge must survive. Knobs per test:

* ``sources`` / ``ports`` / ``busy``: what ``snapshot().sources``,
  ``list_serial_ports`` and ``is_endpoint_busy`` answer.
* ``open_error`` / ``list_ports_error`` / ``detach_error`` / ``load_error`` /
  ``set_spec_error`` / ``read_frame_error``: exceptions the named request
  raises. A device port in ``busy`` is refused before ``open_error`` is looked
  at - the serial service refuses a held port.
* ``with_serial`` / ``with_file``: ``False`` behaves like a service built
  without that source.

The guards mirror the real service's sync checks exactly - a fake more
permissive than the service lets view code pass its tests along paths the
service refuses; ``test_fake_parity.py`` drives both and compares. A session
this fake opened is closed when it is replaced, detached or shut down, and
only alive sessions are listed or attachable, as the service does.

The frames go through the real :class:`FramePipeline` (single owner, no
locks), so ``read_frame`` decodes what the real worker would decode.

Recording: ``requests`` (facade calls, in order), ``opened`` and ``closed``.
"""

from __future__ import annotations

import threading
import time
from dataclasses import replace

from egt.tools.heatmap.application import messages
from egt.tools.heatmap.application.dtos import (
    FrameData,
    FrameNotice,
    HeatmapSnapshot,
    SourceInfo,
    SourceKind,
    SourcePort,
)
from egt.tools.heatmap.application.facade import HeatmapListener, Unsubscribe
from egt.tools.heatmap.application.pipeline import FramePipeline
from egt.tools.heatmap.application.ports import SourceError
from egt.tools.heatmap.domain.cells import cell_range, decode_cells
from egt.tools.heatmap.domain.errors import SourceNotFoundError
from egt.tools.heatmap.domain.frame_decoder import build_frame_decoder
from egt.tools.heatmap.domain.frame_store import MAX_FRAMES, MAX_STORE_BYTES
from egt.tools.heatmap.domain.spec import FrameSpec, is_count
from egt.tools.serial.domain.config import SerialConfig
from egt.tools.serial.domain.errors import ConfigError

_FIXED_TS_NS = 1_700_000_000_123_000_000  # a stable wall-clock instant for assertions
#: One frame of a 2 x 2 grid of uint8, no header.
QUAD = b"\x01\x02\x03\x04"
SPEC_QUAD = FrameSpec(rows=2, cols=2, cell_format="B")
#: One frame of the default spec: 8 x 8 uint8, no header.
FRAME64 = bytes(range(64))


def serial_info(
    source_id: str, name: str = "", *, is_open: bool = True, error: str | None = None
) -> SourceInfo:
    """A serial session as the adapter lists it."""
    return SourceInfo(
        source_id=source_id,
        kind=SourceKind.SERIAL,
        display_name=name or source_id,
        is_open=is_open,
        error=error,
    )


def file_info(path: str) -> SourceInfo:
    """A file source as the worker announces one."""
    return SourceInfo(
        source_id=f"file:{path}",
        kind=SourceKind.FILE,
        display_name=path,
        is_open=True,
    )


def wait_until(predicate, timeout_s: float = 3.0) -> None:  # noqa: ANN001 - test helper
    """Poll ``predicate`` every 5 ms; fail loudly after ``timeout_s``."""
    end = time.monotonic() + timeout_s
    while time.monotonic() < end:
        if predicate():
            return
        time.sleep(0.005)
    raise AssertionError("condition not met within timeout")


class FakeHeatmapApi:
    """``HeatmapService`` stand-in: the same requests, the same refusals, no worker."""

    def __init__(
        self,
        *,
        with_serial: bool = True,
        with_file: bool = True,
        max_frames: int = MAX_FRAMES,
        max_bytes: int = MAX_STORE_BYTES,
        file_contents: dict[str, bytes] | None = None,
    ) -> None:
        self.with_serial = with_serial
        self.with_file = with_file
        #: What a path holds, for tests that want a load to produce frames
        #: (the fake has no file system; an unknown path loads nothing).
        self.file_contents: dict[str, bytes] = dict(file_contents or {})
        self.sources: list[SourceInfo] = []
        self.ports: list[SourcePort] = []
        self.busy: set[str] = set()
        self.open_error: Exception | None = None
        self.list_ports_error: Exception | None = None
        self.detach_error: Exception | None = None
        self.load_error: Exception | None = None
        self.set_spec_error: Exception | None = None
        self.read_frame_error: Exception | None = None
        self.snapshot_error: Exception | None = None
        self.requests: list[str] = []
        self.opened: list[tuple[str, int, str | None]] = []
        self.closed: list[str] = []
        self.source: SourceInfo | None = None
        self.owned = False
        self.pipeline = FramePipeline(FrameSpec(), max_frames=max_frames, max_bytes=max_bytes)
        self.loading = False
        self.error: str | None = None
        self.dropped_chunks = 0
        self.shutdown_calls = 0
        self._listeners: list[HeatmapListener] = []
        self._revision = 0
        #: Device endpoint -> the source id holding it (virtual ones are shareable).
        self._held_endpoints: dict[str, str] = {}
        #: The newest total the fake has sent a notice for (a notice is only sent
        #: when frames actually grew, as the worker does).
        self._noticed_total = 0
        self._lock = threading.RLock()
        self._next_id = 0

    # ---- test steering ------------------------------------------------------------

    def seed(
        self,
        *,
        source: SourceInfo | None | object = ...,
        owned: bool | None = None,
        spec: FrameSpec | None = None,
        error: str | None | object = ...,
        loading: bool | None = None,
        sources: list[SourceInfo] | None = None,
        dropped_chunks: int | None = None,
    ) -> HeatmapSnapshot:
        """Force state and publish it (a left-out field keeps its value)."""
        with self._lock:
            if source is not ...:
                self.source = source  # type: ignore[assignment]
            if owned is not None:
                self.owned = owned
            if spec is not None:
                self.pipeline.rebuild(spec)  # what the worker does for a new spec
                self._noticed_total = 0
            if error is not ...:
                self.error = error  # type: ignore[assignment]
            if loading is not None:
                self.loading = loading
            if sources is not None:
                self.sources = list(sources)
            if dropped_chunks is not None:
                self.dropped_chunks = dropped_chunks
        return self._publish("on_snapshot")

    def feed(
        self,
        data: bytes,
        *,
        timestamp_ns: int = _FIXED_TS_NS,
        gap: bool = False,
        notify: bool = True,
    ) -> int:
        """Hand ``data`` to the pipeline like the worker does; returns the frames it made.

        ``gap=True`` first drops a chunk (the ingest queue was full): the stream
        has a hole, the next frame says so. ``notify=False`` stores the frames
        without an event, as if the display never heard of them.
        """
        with self._lock:
            if gap:
                self.pipeline.note_drop()
                self.dropped_chunks += 1
                self.error = messages.chunks_dropped(self.dropped_chunks)
            added = self.pipeline.feed(data, timestamp_ns=timestamp_ns)
        if notify:
            self._emit_frames()
        return len(added)

    def finish_loading(self, error: str | None = None) -> HeatmapSnapshot:
        """End a ``load_file``: ``loading`` goes off, optionally with a failure."""
        with self._lock:
            self.loading = False
            self.error = error
        return self._publish("on_snapshot")

    def lose_source(self, error: str | None = None) -> HeatmapSnapshot:
        """The current session closed elsewhere (``error=None``) or failed (``error`` says why).

        A session that merely closed gets the service's own sentence: the pane
        shows a source's failure from the snapshot's error, never from nothing.
        """
        with self._lock:
            if self.source is not None:
                if error is None:
                    error = messages.source_closed(self.source.display_name)
                self._mark_closed(self.source.source_id)
                self.source = replace(self.source, is_open=False, error=error)
            self.error = error
        return self._publish("on_snapshot")

    def emit_stats(self) -> HeatmapSnapshot:
        return self._publish("on_stats")

    # ---- HeatmapApi -------------------------------------------------------------------

    def attach_serial(self, session_id: str) -> None:
        self.requests.append("attach_serial")
        self._require_running()
        if not self.with_serial or not isinstance(session_id, str) or not session_id:
            raise SourceNotFoundError(messages.source_not_found(session_id))
        info = next((item for item in self._alive_sessions() if item.source_id == session_id), None)
        if info is None:
            raise SourceNotFoundError(messages.source_not_found(session_id))
        with self._lock:
            released = self._release_owned(session_id)
            self.owned = self.owned and released is None  # our own session stays ours
            self.source = info
            self.error = None
            self.loading = False  # a switch ends a load in progress, as the worker
            self.dropped_chunks = 0
            self.pipeline.start_over()
            self._noticed_total = 0
        self._publish("on_snapshot")

    def open_serial(
        self, endpoint: str, *, baudrate: int = 115200, label: str | None = None
    ) -> str:
        self.requests.append("open_serial")
        self._require_running()
        if not self.with_serial:
            raise SourceError(messages.serial_source_unavailable())
        if not isinstance(endpoint, str):
            raise SourceError(messages.serial_endpoint_not_text(endpoint))
        if not endpoint.strip():
            raise SourceError(messages.serial_endpoint_required())
        if label is not None and not isinstance(label, str):
            raise SourceError(messages.serial_label_not_text(label))
        try:  # the serial tool's own rules, as the real adapter applies them
            config = SerialConfig(endpoint=endpoint, baudrate=baudrate, label=label)
        except ConfigError as exc:
            raise SourceError(messages.serial_endpoint_invalid(endpoint, str(exc))) from exc
        if not config.is_virtual and (endpoint in self.busy or endpoint in self._held_endpoints):
            # A device port has one owner - the serial service's rule, which the
            # real adapter reports as a SourceError. Virtual ones may be shared.
            raise SourceError(messages.serial_port_busy(endpoint))
        if self.open_error is not None:
            raise self.open_error
        with self._lock:
            self._next_id += 1
            source_id = f"s{self._next_id}"
            info = SourceInfo(
                source_id,
                SourceKind.SERIAL,
                (label or "").strip() or endpoint.strip(),
                is_open=True,  # alive from the request on, as the service claims it
            )
            self._release_owned(source_id)
            self.sources.append(info)
            self.source = info
            self.owned = True
            self.error = None
            self.loading = False  # a switch ends a load in progress, as the worker
            self.dropped_chunks = 0
            self.pipeline.start_over()
            self._noticed_total = 0
            if not config.is_virtual:
                self._held_endpoints[config.endpoint] = source_id
            self.opened.append((config.endpoint, config.baudrate, config.label))
        self._publish("on_snapshot")
        return source_id

    def load_file(self, path: str) -> None:
        self.requests.append("load_file")
        self._require_running()
        if not self.with_file:
            raise SourceError(messages.file_source_unavailable())
        if not isinstance(path, str):
            raise SourceError(messages.file_path_not_text(path))
        if not path.strip():
            raise SourceError(messages.file_path_required())
        if self.load_error is not None:
            raise self.load_error
        with self._lock:
            self._release_owned(f"file:{path}")
            self.source = file_info(path)
            self.owned = False
            self.error = None
            self.dropped_chunks = 0
            self.pipeline.start_over()
            self._noticed_total = 0
            data = self.file_contents.get(path)
            if data is None:
                self.loading = True  # a path whose content this fake does not know
            else:
                self.loading = False
                if data:
                    self.pipeline.feed(data, timestamp_ns=_FIXED_TS_NS)
                self.pipeline.finish()
        self._publish("on_snapshot")
        self._emit_frames()

    def detach(self) -> None:
        self.requests.append("detach")
        self._require_running()
        if self.detach_error is not None:
            raise self.detach_error
        with self._lock:
            self._release_owned(None)
            self.source = None
            self.owned = False
            self.loading = False
            self.error = None  # the frames stay readable
        self._publish("on_snapshot")

    def set_spec(self, spec: FrameSpec) -> None:
        self.requests.append("set_spec")
        self._require_running()
        if not isinstance(spec, FrameSpec):
            raise TypeError(f"spec must be a FrameSpec, got {spec!r}")
        build_frame_decoder(spec)  # raises FrameSpecError and leaves the state alone
        if self.set_spec_error is not None:
            raise self.set_spec_error
        with self._lock:
            self.pipeline.rebuild(spec)
            self.error = None
            self._noticed_total = 0
        self._publish("on_snapshot")

    def clear(self) -> None:
        self.requests.append("clear")
        self._require_running()
        with self._lock:
            self.pipeline.clear()
            self.error = None
            self.dropped_chunks = 0
            self._noticed_total = 0
        self._publish("on_snapshot")

    def snapshot(self) -> HeatmapSnapshot:
        if self.snapshot_error is not None:
            raise self.snapshot_error
        with self._lock:
            store = self.pipeline.store
            stats = self.pipeline.stats
            latest = store.latest
            return HeatmapSnapshot(
                revision=self._revision,
                source=self.source,
                owned=self.owned,
                spec=self.pipeline.spec,
                total=store.total,
                first_index=store.first_index,
                retained=store.count,
                dropped_frames=store.dropped_frames,
                latest_timestamp_ns=latest.timestamp_ns if latest is not None else None,
                gaps=stats.gaps,
                skipped_bytes=stats.skipped_bytes,
                retained_dropped_bytes=stats.retained_dropped_bytes,
                dropped_chunks=self.dropped_chunks,
                sources=tuple(self._alive_sessions()),
                loading=self.loading,
                error=self.error,
            )

    def read_frame(self, index: int) -> FrameData | None:
        self.requests.append("read_frame")
        if self.read_frame_error is not None:
            raise self.read_frame_error
        if not is_count(index) or index < 0:
            raise ValueError(f"a frame index must be a non-negative int, got {index!r}")
        with self._lock:
            stored = self.pipeline.store.frame(index)
            if stored is None:
                return None
            cells = decode_cells(stored.data, self.pipeline.layout)
        low, high = cell_range(cells) or (None, None)
        return FrameData(
            index=stored.index,
            timestamp_ns=stored.timestamp_ns,
            rows=self.pipeline.layout.rows,
            cols=self.pipeline.layout.cols,
            cells=cells,
            minimum=low,
            maximum=high,
            after_gap=stored.after_gap,
        )

    def list_serial_ports(self) -> list[SourcePort]:
        self.requests.append("list_serial_ports")
        if not self.with_serial:
            return []
        if self.list_ports_error is not None:
            raise self.list_ports_error
        return list(self.ports)

    def is_endpoint_busy(self, endpoint: str) -> bool:
        self.requests.append("is_endpoint_busy")
        if not self.with_serial:
            return False
        return endpoint in self.busy

    def subscribe(self, listener: HeatmapListener) -> Unsubscribe:
        self.requests.append("subscribe")
        with self._lock:
            if self.shutdown_calls:
                return lambda: None  # shut down: nobody is told anything any more
            self._listeners.append(listener)

        def _unsubscribe() -> None:
            with self._lock:
                if listener in self._listeners:
                    self._listeners.remove(listener)

        return _unsubscribe

    def shutdown(self, timeout_s: float = 3.0) -> None:
        self.requests.append("shutdown")
        with self._lock:
            first = not self.shutdown_calls
            self.shutdown_calls += 1
            if first:
                self._release_owned(None)
                self._listeners.clear()

    def listener_count(self) -> int:
        with self._lock:
            return len(self._listeners)

    # ---- internals ---------------------------------------------------------------------

    def _alive_sessions(self) -> list[SourceInfo]:
        """Alive sessions only, as the service offers them (the adapter filters)."""
        return [info for info in self.sources if info.is_open]

    def _release_owned(self, next_source_id: str | None) -> str | None:
        """Close the session this fake opened when ``next_source_id`` replaces it.

        Mirrors the service: the id is handed over exactly once, and
        re-attaching the tool's own session keeps it owned. Returns the id
        that was closed, if any.
        """
        if not self.owned or self.source is None:
            return None
        if self.source.source_id == next_source_id:
            return None
        closed = self.source.source_id
        self.closed.append(closed)
        self._mark_closed(closed)
        self._forget_endpoint(closed)
        return closed

    def _forget_endpoint(self, source_id: str) -> None:
        """A closed session no longer holds its device port."""
        for endpoint, holder in list(self._held_endpoints.items()):
            if holder == source_id:
                del self._held_endpoints[endpoint]

    def _mark_closed(self, source_id: str) -> None:
        """A closed session is no longer alive: not listed, not attachable."""
        self.sources = [
            replace(info, is_open=False) if info.source_id == source_id else info
            for info in self.sources
        ]

    def _require_running(self) -> None:
        if self.shutdown_calls:
            raise RuntimeError(messages.service_closed())

    def _emit_frames(self) -> None:
        """A frame notice, then the counters - the order the worker dispatches them.

        Nothing grew, nothing is said: the worker only notices frames it appended.
        """
        with self._lock:
            store = self.pipeline.store
            if store.total <= self._noticed_total:
                return
            self._noticed_total = store.total
            notice = FrameNotice(
                first_index=store.first_index, latest=store.total - 1, total=store.total
            )
            listeners = tuple(self._listeners)
        for listener in listeners:
            listener.on_frames(notice)
        self._publish("on_stats")

    def _publish(self, method: str) -> HeatmapSnapshot:
        with self._lock:
            self._revision += 1
            snapshot = self.snapshot()
            listeners = tuple(self._listeners)
        for listener in listeners:
            getattr(listener, method)(snapshot)
        return snapshot
