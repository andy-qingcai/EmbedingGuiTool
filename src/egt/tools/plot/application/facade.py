"""The one application-layer facade the plot presentation layer may talk to.

Widgets depend on :class:`PlotApi` (a protocol) and receive an implementation by
injection - in production ``PlotService``, in GUI tests a fake. The display
therefore never touches threads, the serial tool or files, and the service
never touches Qt.

Threading contract
------------------
* One ``plot-worker`` thread owns the stream pipeline (parsers, decoders), the
  ingest queue and the authoritative :class:`SeriesStore`. Nothing else touches
  them, so they need no locks; reads from other threads copy under the
  runtime's lock, in bounded chunks.
* ``attach_serial`` / ``open_serial`` / ``load_file`` / ``detach`` /
  ``set_parser`` / ``clear`` are asynchronous requests: arguments and
  preconditions are checked synchronously (raising), the work happens on the
  worker, and the outcome arrives through the listener and the snapshot.
* Every listener callback runs on the *plot worker thread*. Callbacks must
  return quickly and must not touch widgets.
* ``snapshot`` / ``read_rows`` / ``list_serial_ports`` / ``is_endpoint_busy`` /
  ``shutdown`` block briefly and are safe from any thread.
* Every request above raises ``RuntimeError`` once the service is shut down;
  ``snapshot``, ``read_rows`` and the two port queries keep answering.
* Raw bytes arrive from the serial service on *its* worker threads, right inside
  that session's pipeline: the adapter only enqueues them into a bounded queue.
  A chunk that does not fit is dropped and counted (``dropped_chunks``); the
  curve is broken at that point rather than drawn across the hole.

Rows
----
Rows are numbered from 0 for the current source, from its attach, the last
``clear`` or the last ``set_parser`` (which rebuilds them from the retained raw
bytes). The display keeps its own copy, fed by ``RowBatch`` events; when its
bridge overflows it rebuilds that copy with ``read_rows``.

The tool never owns a serial port: ``open_serial`` asks the serial service to
open a session and the plot reads it like any other. Nothing here acts on
hardware beyond that open - and the close of what it opened: the session is
closed at ``detach``, when another source replaces it, and at ``shutdown``.
"""

from __future__ import annotations

from collections.abc import Callable
from typing import Protocol, runtime_checkable

from egt.tools.plot.application.dtos import PlotSnapshot, RowBatch, SourcePort
from egt.tools.plot.domain.spec import ParserSpec

#: Key under which the composition root may publish the plot api in ToolHost.get_service.
SERVICE_KEY = "egt.plot.api"

#: Most rows one :meth:`PlotApi.read_rows` call copies (keeps the lock hold short).
READ_CHUNK_ROWS = 20_000

Unsubscribe = Callable[[], None]


class PlotListener(Protocol):
    """Observer of the plot session. All methods are called on the plot worker thread."""

    def on_rows(self, batch: RowBatch) -> None:
        """Rows appended to the worker's store, in stream order.

        ``batch.start_index`` may jump past what the listener has seen: the
        skipped rows are gaps (the ingest queue dropped data), never values.
        After a rebuild (``set_parser`` / ``clear`` / a new source) the stream
        starts again at 0 and the snapshot says so before the first batch.
        """

    def on_snapshot(self, snapshot: PlotSnapshot) -> None:
        """Source, parser, error or the list of attachable sessions changed."""

    def on_stats(self, snapshot: PlotSnapshot) -> None:
        """Statistics refresh while rows arrive; throttled to about 4 Hz."""


@runtime_checkable
class PlotApi(Protocol):
    """Use cases of the plot context, as seen by the display."""

    # ---- sources ------------------------------------------------------------------
    def attach_serial(self, session_id: str) -> None:
        """Read an existing serial session (one from ``snapshot().sources``).

        Replaces the current source. Raises ``SourceNotFoundError`` for an
        unknown id. Only bytes that arrive from now on are seen - and a session
        that delivers raw chunks may be read from the middle of a line: what
        comes before its first line break is skipped, never parsed as a value.
        """

    def open_serial(
        self, endpoint: str, *, baudrate: int = 115200, label: str | None = None
    ) -> str:
        """Ask the serial service to open ``endpoint`` and read that session.

        Returns the source id at once; the port is opened asynchronously and a
        failure is reported through the snapshot's ``error``. The session is
        this tool's: ``detach``, the next source that replaces it and
        ``shutdown`` close it. It records to disk like every session of the
        serial tool. Replaces the current source. Raises ``SourceError`` for a
        malformed endpoint, for a port another session holds, and when the
        session's capture files cannot be created (then no session is opened).
        """

    def load_file(self, path: str, *, encoding: str = "utf-8") -> None:
        """Read a whole file into the plot (asynchronously; ``loading`` says when done).

        Replaces the current source. An unreadable or oversized file is
        reported through the snapshot's ``error``.
        """

    def detach(self) -> None:
        """Stop reading the current source; a session this tool opened is closed.

        Idempotent. The rows already produced stay readable until the next
        source is attached or ``clear`` is called.
        """

    # ---- processing ---------------------------------------------------------------
    def set_parser(self, spec: ParserSpec) -> None:
        """Parse by another specification, rebuilt from the raw bytes still retained.

        Raises ``ParserSpecError`` synchronously for an unusable spec; the
        current rows are kept then. Otherwise rows restart at 0 once the worker
        has re-parsed what it kept of the stream (a few MB at most).

        The specification runs on the worker for every line from now on. The
        built-in kinds take time proportional to the length of a line; a REGEX
        of the user's own that backtracks badly takes as long as it takes.
        """

    def clear(self) -> None:
        """Forget the rows of the current source; the source stays attached."""

    # ---- observation --------------------------------------------------------------
    def snapshot(self) -> PlotSnapshot: ...

    def read_rows(self, start_index: int, end_index: int) -> RowBatch | None:
        """Copy rows ``[start_index, end_index)`` from the worker's store.

        At most ``READ_CHUNK_ROWS`` rows per call, clipped to what is retained;
        ``None`` when nothing retained lies in the range. The caller loops to
        read more.
        """

    def list_serial_ports(self) -> list[SourcePort]:
        """Enumerate the serial ports (nothing is opened). Blocks briefly."""

    def is_endpoint_busy(self, endpoint: str) -> bool: ...

    def subscribe(self, listener: PlotListener) -> Unsubscribe: ...

    def shutdown(self, timeout_s: float = 3.0) -> None:
        """Stop the worker, close a session this tool opened, drop every listener.

        Idempotent; safe to call again. ``timeout_s`` bounds the wait for the
        worker; one that outlives it stays alive as a daemon thread. A close
        that fails here has no listener left to tell: it is logged for the
        workbench log and put into ``snapshot().error``.
        """
