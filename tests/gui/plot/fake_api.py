"""In-memory ``PlotApi`` for GUI tests - no threads of its own.

Listeners are invoked synchronously on the *caller's* thread, exactly like the
real service: calling ``push_values`` from a ``threading.Thread`` exercises the
same cross-thread path the bridge must survive. Knobs per test:

* ``sources`` / ``ports`` / ``busy``: what ``snapshot().sources``,
  ``list_serial_ports`` and ``is_endpoint_busy`` answer.
* ``open_error`` / ``list_ports_error``: exceptions ``open_serial`` /
  ``list_serial_ports`` raise. A device port in ``busy`` is refused before
  ``open_error`` is looked at - the serial service refuses a held port.
* ``with_serial``: ``False`` behaves like a service built without a serial
  source (no sessions, no ports).

The guards mirror the real service's sync checks exactly - a fake more
permissive than the service lets view code pass its tests along paths the
service refuses; ``test_fake_parity.py`` drives both and compares. A session
this fake opened is closed when it is replaced, detached or shut down, and
only alive sessions are listed or attachable, as the service does.

Recording: ``requests`` (facade calls, in order), ``opened`` and ``closed``.
"""

from __future__ import annotations

import codecs
import threading
import time
from array import array
from collections.abc import Mapping, Sequence
from dataclasses import replace
from pathlib import Path

from egt.tools.plot.application import messages
from egt.tools.plot.application.dtos import (
    ParseStats,
    PlotSnapshot,
    RawChunk,
    RowBatch,
    SeriesStats,
    SourceInfo,
    SourceKind,
    SourcePort,
)
from egt.tools.plot.application.facade import READ_CHUNK_ROWS, PlotListener, Unsubscribe
from egt.tools.plot.application.ports import SourceError
from egt.tools.plot.domain.errors import SourceNotFoundError
from egt.tools.plot.domain.frame_decoder import build_frame_decoder
from egt.tools.plot.domain.parsing import (
    build_line_parser,
    is_received_line,
    split_capture_prefix,
)
from egt.tools.plot.domain.spec import ParserSpec
from egt.tools.plot.domain.store import SeriesStore
from egt.tools.serial.domain.config import SerialConfig
from egt.tools.serial.domain.errors import ConfigError

_FIXED_TS_NS = 1_700_000_000_123_000_000  # a stable wall-clock instant for assertions


def make_batch(
    start_index: int,
    values: Mapping[str, Sequence[float]] | Sequence[float],
    *,
    timestamp_ns: int = _FIXED_TS_NS,
    step_ns: int = 1_000_000,
) -> RowBatch:
    """A valid RowBatch; a plain sequence becomes the series ``"ch1"``."""
    columns = {"ch1": values} if not isinstance(values, Mapping) else dict(values)
    names = tuple(columns)
    count = len(next(iter(columns.values()))) if columns else 0
    return RowBatch(
        start_index=int(start_index),
        series=names,
        timestamps=array("q", (timestamp_ns + index * step_ns for index in range(count))),
        values=tuple(array("d", column) for column in columns.values()),
    )


def make_snapshot(**overrides) -> PlotSnapshot:
    """A valid snapshot with test-friendly defaults."""
    return PlotSnapshot(revision=1, **overrides)


def make_chunk(source_id: str, data: bytes, timestamp_ns: int = _FIXED_TS_NS) -> RawChunk:
    """A RawChunk as the serial adapter hands it over."""
    return RawChunk(source_id=source_id, timestamp_ns=timestamp_ns, data=data)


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


def file_info(path: str, *, encoding: str = "utf-8") -> SourceInfo:
    return SourceInfo(
        source_id=f"file:{path}",
        kind=SourceKind.FILE,
        display_name=Path(path).name,
        is_open=True,
        encoding=encoding,
    )


def wait_until(predicate, timeout_s: float = 3.0) -> None:  # noqa: ANN001 - test helper
    """Poll ``predicate`` every 5 ms; fail loudly after ``timeout_s``."""
    end = time.monotonic() + timeout_s
    while time.monotonic() < end:
        if predicate():
            return
        time.sleep(0.005)
    raise AssertionError("condition not met within timeout")


def parse_lines(spec: ParserSpec, text: str) -> list[dict[str, float]]:
    """Whole text lines through the real domain parser (headers and junk skipped)."""
    parser = build_line_parser(spec)  # raises ParserSpecError for a bad or BINARY spec
    rows: list[dict[str, float]] = []
    for line in text.replace("\r\n", "\n").replace("\r", "\n").split("\n"):
        if not line.strip() or not is_received_line(line):
            continue
        _at, rest = split_capture_prefix(line)
        result = parser.parse(rest)
        if result.values:
            rows.append(dict(result.values))
    return rows


def parse_frames(spec: ParserSpec, data: bytes) -> list[dict[str, float]]:
    """Whole frames through the real domain decoder."""
    decoder = build_frame_decoder(spec)
    frames = decoder.feed(data) + decoder.finish()
    return [dict(zip(decoder.layout.names, frame, strict=True)) for frame in frames]


class FakePlotApi:
    """``PlotService`` stand-in: the same requests, the same refusals, no worker."""

    def __init__(self, *, with_serial: bool = True, max_rows: int = 200_000) -> None:
        self.with_serial = with_serial
        self.sources: list[SourceInfo] = []
        self.ports: list[SourcePort] = []
        self.busy: set[str] = set()
        self.open_error: Exception | None = None
        self.list_ports_error: Exception | None = None
        self.detach_error: Exception | None = None
        self.load_error: Exception | None = None
        self.read_rows_error: Exception | None = None
        self.set_parser_error: Exception | None = None
        self.requests: list[str] = []
        self.opened: list[tuple[str, int, str | None]] = []
        self.closed: list[str] = []
        self.source: SourceInfo | None = None
        self.owned = False
        self.parser = ParserSpec()
        self.loading = False
        self.error: str | None = None
        self.dropped_chunks = 0
        self._max_rows = max_rows
        self.store = SeriesStore(max_rows=max_rows)
        self.shutdown_calls = 0
        self._listeners: list[PlotListener] = []
        self._revision = 0
        self._lock = threading.RLock()
        self._next_id = 0

    # ---- test steering ------------------------------------------------------------

    def seed(
        self,
        *,
        source: SourceInfo | None | object = ...,
        owned: bool | None = None,
        parser: ParserSpec | None = None,
        error: str | None | object = ...,
        loading: bool | None = None,
        sources: Sequence[SourceInfo] | None = None,
        dropped_chunks: int | None = None,
    ) -> PlotSnapshot:
        """Force state and publish it (a left-out field keeps its value)."""
        with self._lock:
            if source is not ...:
                self.source = source  # type: ignore[assignment]
            if owned is not None:
                self.owned = owned
            if parser is not None:
                self.parser = parser
            if error is not ...:
                self.error = error  # type: ignore[assignment]
            if loading is not None:
                self.loading = loading
            if sources is not None:
                self.sources = list(sources)
            if dropped_chunks is not None:
                self.dropped_chunks = dropped_chunks
        return self._publish("on_snapshot")

    def push_rows(
        self,
        rows: Sequence[Mapping[str, float] | None],
        *,
        start_index: int | None = None,
        timestamp_ns: int = _FIXED_TS_NS,
        step_ns: int = 1_000_000,
        notify: bool = True,
    ) -> RowBatch | None:
        """Append rows (``None`` = a gap row) and emit ``on_rows`` like the worker.

        ``notify=False`` puts the rows in the store without an event, as if the
        display never received them.
        """
        with self._lock:
            start = self.store.end_index if start_index is None else start_index
            names = list(self.store.series)
            for row in rows:
                for name in row or ():
                    if name not in names:
                        names.append(name)
            count = len(rows)
            if not count:
                return None
            columns = {
                name: [
                    float("nan") if row is None or name not in row else row[name] for row in rows
                ]
                for name in names
            }
            timestamps = [timestamp_ns + index * step_ns for index in range(count)]
            self.store.extend(start, timestamps, columns)
            # Read back from the store, as the runtime does: a column the store
            # refused (past the curve cap) is not in the event either.
            first, stored, held = self.store.read(start, self.store.end_index)
            batch = RowBatch(
                first,
                tuple(name for name, _values in held),
                stored,
                tuple(values for _name, values in held),
            )
        if notify:
            for listener in tuple(self._listeners):
                listener.on_rows(batch)
        return batch

    def push_values(self, values, **keywords) -> RowBatch | None:  # noqa: ANN001 - test helper
        """``push_rows`` given columns: one sequence is ``ch1``, several are ``ch1..chN``."""
        if values and isinstance(values[0], (list, tuple)):
            names = [f"ch{index + 1}" for index in range(len(values))]
            rows = [dict(zip(names, row, strict=True)) for row in zip(*values, strict=True)]
        else:
            rows = [{"ch1": value} for value in values]
        return self.push_rows(rows, **keywords)

    def feed_text(self, text: str, **keywords) -> int:
        """Parse ``text`` with the current text spec and append the rows."""
        return self._push_parsed(parse_lines(self.parser, text), **keywords)

    def feed_frames(self, data: bytes, **keywords) -> int:
        """Decode ``data`` as frames of the current binary spec and append the rows."""
        return self._push_parsed(parse_frames(self.parser, data), **keywords)

    def finish_loading(self, error: str | None = None) -> PlotSnapshot:
        """End a ``load_file``: ``loading`` goes off, optionally with a failure."""
        with self._lock:
            self.loading = False
            self.error = error
        return self._publish("on_snapshot")

    def lose_source(self, error: str | None = None) -> PlotSnapshot:
        """The current session closed elsewhere (``error=None``) or failed (``error`` says why).

        A session that merely closed gets the service's own sentence: the panes
        show a source's failure from the snapshot's error, never from nothing.
        """
        with self._lock:
            if self.source is not None:
                if error is None:
                    error = messages.source_closed(self.source.display_name)
                self._mark_closed(self.source.source_id)
                self.source = replace(self.source, is_open=False, error=error)
            self.error = error
        return self._publish("on_snapshot")

    def emit_stats(self) -> PlotSnapshot:
        return self._publish("on_stats")

    # ---- PlotApi -------------------------------------------------------------------

    def attach_serial(self, session_id: str) -> None:
        self.requests.append("attach_serial")
        self._require_running()
        with self._lock:
            info = self._find_session(session_id)
        if info is None:
            raise SourceNotFoundError(messages.source_not_found(session_id))
        with self._lock:
            released = self._release_owned(info.source_id)
            self._forget_rows()
            self.source = info
            self.owned = self.owned and released is None  # our own session stays ours
            self.error = None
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
        try:  # the serial tool's own rules, as the real adapter applies them
            config = SerialConfig(endpoint=endpoint, baudrate=baudrate, label=label)
        except ConfigError as exc:
            raise SourceError(messages.serial_endpoint_invalid(endpoint, str(exc))) from exc
        if not config.is_virtual and endpoint.strip() in self.busy:
            # A device port has one owner - the serial service's rule, which the
            # real adapter reports as a SourceError. Virtual ones may be shared.
            raise SourceError(messages.serial_port_busy(endpoint))
        if self.open_error is not None:
            raise self.open_error
        with self._lock:
            self._next_id += 1
            source_id = f"s{self._next_id}"
            info = serial_info(source_id, ((label or "").strip() or endpoint.strip()))
            self._release_owned(source_id)
            self.sources.append(info)
            self._forget_rows()
            self.source = info
            self.owned = True
            self.error = None
            self.opened.append((endpoint.strip(), baudrate, label))
        self._publish("on_snapshot")
        return source_id

    def load_file(self, path: str, *, encoding: str = "utf-8") -> None:
        self.requests.append("load_file")
        self._require_running()
        if not isinstance(path, str):
            raise SourceError(messages.file_path_not_text(path))
        if not path.strip():
            raise SourceError(messages.file_path_required())
        try:
            codecs.lookup(encoding)
        except LookupError as exc:
            raise SourceError(messages.encoding_unknown(encoding)) from exc
        if self.load_error is not None:
            raise self.load_error
        with self._lock:
            self._release_owned(f"file:{path.strip()}")
            self._forget_rows()
            self.source = file_info(path.strip(), encoding=encoding)
            self.owned = False
            self.error = None
            self.loading = True
        self._publish("on_snapshot")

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
        self._publish("on_snapshot")

    def set_parser(self, spec: ParserSpec) -> None:
        self.requests.append("set_parser")
        self._require_running()
        if not isinstance(spec, ParserSpec):
            raise TypeError(f"spec must be a ParserSpec, got {spec!r}")
        spec.validated()  # both raise ParserSpecError and leave the state alone
        if spec.is_binary:
            build_frame_decoder(spec)
        else:
            build_line_parser(spec)
        if self.set_parser_error is not None:
            raise self.set_parser_error
        with self._lock:
            self.parser = spec
            self._forget_rows()
            self.error = None
        self._publish("on_snapshot")

    def clear(self) -> None:
        self.requests.append("clear")
        self._require_running()
        with self._lock:
            self._forget_rows()
            self.error = None
        self._publish("on_snapshot")

    def snapshot(self) -> PlotSnapshot:
        with self._lock:
            series = tuple(
                SeriesStats(
                    name=name,
                    count=stats.count,
                    minimum=stats.minimum,
                    maximum=stats.maximum,
                    last=stats.last,
                )
                for name in self.store.series
                for stats in (self.store.stats(name),)
            )
            return PlotSnapshot(
                revision=self._revision,
                source=self.source,
                owned=self.owned,
                parser=self.parser,
                series=series,
                rows=self.store.end_index,
                retained=self.store.row_count,
                dropped_rows=self.store.dropped_rows,
                undrawn_values=self.store.undrawn_values,
                parse=ParseStats(dropped_chunks=self.dropped_chunks),
                sources=tuple(info for info in self.sources if info.is_open),
                loading=self.loading,
                error=self.error,
            )

    def read_rows(self, start_index: int, end_index: int) -> RowBatch | None:
        self.requests.append("read_rows")
        if self.read_rows_error is not None:
            raise self.read_rows_error
        with self._lock:
            # Clipped to the retained rows first, to the chunk limit second -
            # the runtime's order. The other way round a range that starts
            # before the first retained row would come back short.
            start = max(start_index, self.store.first_index)
            end = min(end_index, self.store.end_index)
            if end <= start:
                return None
            first, timestamps, columns = self.store.read(start, min(end, start + READ_CHUNK_ROWS))
            return RowBatch(
                int(first),
                tuple(name for name, _values in columns),
                timestamps,
                tuple(values for _name, values in columns),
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
        return endpoint in self.busy

    def subscribe(self, listener: PlotListener) -> Unsubscribe:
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

    def _push_parsed(self, rows: list[dict[str, float]], **keywords) -> int:
        batch = self.push_rows(rows, **keywords)
        return 0 if batch is None else len(batch)

    def _forget_rows(self) -> None:
        self.store = SeriesStore(max_rows=self._max_rows)
        self.dropped_chunks = 0

    def _require_running(self) -> None:
        if self.shutdown_calls:
            raise RuntimeError(messages.service_closed())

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
        self.closed.append(self.source.source_id)
        self._mark_closed(self.source.source_id)
        return self.source.source_id

    def _mark_closed(self, source_id: str) -> None:
        """A closed session is no longer alive: not listed, not attachable."""
        self.sources = [
            replace(info, is_open=False) if info.source_id == source_id else info
            for info in self.sources
        ]

    def _find_session(self, session_id: object) -> SourceInfo | None:
        if not self.with_serial or not isinstance(session_id, str) or not session_id:
            return None
        for source in self.sources:  # alive sessions only, as the service offers them
            if source.source_id == session_id and source.is_open:
                return source
        return None

    def _publish(self, method: str) -> PlotSnapshot:
        with self._lock:
            self._revision += 1
            snapshot = self.snapshot()
            listeners = tuple(self._listeners)
        for listener in listeners:
            getattr(listener, method)(snapshot)
        return snapshot
