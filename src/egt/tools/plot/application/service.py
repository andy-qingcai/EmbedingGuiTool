"""The plot application facade: synchronous checks, command posting, shutdown.

Implements :class:`~egt.tools.plot.application.facade.PlotApi`. Threading model
(same shape as the other tools):

* One ``plot-worker`` thread (inside :class:`PlotRuntime`) owns the pipeline,
  the ingest queue and the authoritative store. The service checks arguments
  and preconditions synchronously (raising), posts the work to the worker, and
  the outcome arrives through the listener and the snapshot.
* ``open_serial`` asks the serial source to open the port **on the caller's
  thread** so the source id is returned at once, then claims it under the
  runtime's lock - records arriving before the worker handles the switch are
  accepted. The session opened this way belongs to the tool: it is closed at
  ``detach``, when another source replaces it, and at ``shutdown``.
* ``shutdown`` stops the worker, unsubscribes from the serial source, closes a
  session this tool opened (the composition root calls this before the serial
  tool shuts down) and drops every listener. It is idempotent; the service is
  not restartable afterwards.
"""

from __future__ import annotations

import codecs
import logging
import threading

from egt.shared.clock import Clock
from egt.tools.plot.application import messages
from egt.tools.plot.application.dtos import (
    PlotSnapshot,
    RowBatch,
    SourceInfo,
    SourceKind,
    SourcePort,
)
from egt.tools.plot.application.facade import PlotListener, Unsubscribe
from egt.tools.plot.application.pipeline import RETAINED_BYTES
from egt.tools.plot.application.ports import (
    FileSourcePort,
    SerialSourcePort,
    SourceError,
)
from egt.tools.plot.application.runtime import PlotRuntime
from egt.tools.plot.domain.errors import SourceNotFoundError
from egt.tools.plot.domain.frame_decoder import build_frame_decoder
from egt.tools.plot.domain.parsing import build_line_parser
from egt.tools.plot.domain.spec import ParserSpec

_LOG = logging.getLogger(__name__)


class PlotService:
    """Owns the worker runtime, the synchronous checks and the shutdown path."""

    def __init__(
        self,
        *,
        serial_source: SerialSourcePort | None = None,
        file_source: FileSourcePort | None = None,
        clock: Clock | None = None,
        max_rows: int = 200_000,
        retained_bytes: int = RETAINED_BYTES,
        ingest_capacity: int = 256,
        max_file_bytes: int = 32 << 20,
        batch_interval_s: float = 0.04,
        batch_rows: int = 5000,
        stats_interval_s: float = 0.25,
        idle_flush_s: float = 0.15,
    ) -> None:
        if serial_source is None and file_source is None:
            raise ValueError("PlotService needs at least one source: serial_source or file_source")
        self._serial_source = serial_source
        self._file_source = file_source
        self._lock = threading.Lock()
        self._shut_down = False
        self._serial_unsubscribe: Unsubscribe | None = None
        self._runtime = PlotRuntime(
            serial_source=serial_source,
            file_source=file_source,
            clock=clock,
            max_rows=max_rows,
            retained_bytes=retained_bytes,
            ingest_capacity=ingest_capacity,
            max_file_bytes=max_file_bytes,
            batch_interval_s=batch_interval_s,
            batch_rows=batch_rows,
            stats_interval_s=stats_interval_s,
            idle_flush_s=idle_flush_s,
        )
        if serial_source is not None:
            self._serial_unsubscribe = serial_source.subscribe(self._runtime)
            self._runtime.refresh_sources()

    # ---- sources ------------------------------------------------------------------

    def attach_serial(self, session_id: str) -> None:
        """Read an existing serial session; raises for an unknown id."""
        self._require_running()
        serial = self._serial_source
        if serial is None or not isinstance(session_id, str) or not session_id:
            raise SourceNotFoundError(messages.source_not_found(session_id))
        info = next((item for item in serial.sessions() if item.source_id == session_id), None)
        if info is None:
            raise SourceNotFoundError(messages.source_not_found(session_id))
        self._runtime.claim_source(session_id, info, owned=False)

    def open_serial(
        self, endpoint: str, *, baudrate: int = 115200, label: str | None = None
    ) -> str:
        """Ask the serial service to open ``endpoint``; returns the source id at once."""
        self._require_running()
        serial = self._serial_source
        if serial is None:
            raise SourceError(messages.serial_source_unavailable())
        if not isinstance(endpoint, str):
            raise SourceError(messages.serial_endpoint_not_text(endpoint))
        if not endpoint.strip():
            raise SourceError(messages.serial_endpoint_required())
        source_id = serial.open(endpoint, baudrate=baudrate, label=label)
        # Alive from the request on, as the adapter reports an opening session:
        # a failure to open is announced with its reason and ends this.
        info = SourceInfo(
            source_id=source_id,
            kind=SourceKind.SERIAL,
            display_name=(label or "").strip() or endpoint.strip(),
            is_open=True,
        )
        # The id is current from now on, before the worker even sees the switch.
        # A session we asked to open starts its bytes from the beginning.
        self._runtime.claim_source(source_id, info, owned=True, stream_complete=True)
        return source_id

    def load_file(self, path: str, *, encoding: str = "utf-8") -> None:
        """Read a whole file into the plot (asynchronously; ``loading`` says when done)."""
        self._require_running()
        if self._file_source is None:
            raise SourceError(messages.file_source_unavailable())
        if not isinstance(path, str):
            raise SourceError(messages.file_path_not_text(path))
        if not path.strip():
            raise SourceError(messages.file_path_required())
        try:
            codecs.lookup(encoding)
        except LookupError as exc:
            raise SourceError(messages.encoding_unknown(encoding)) from exc
        self._runtime.post_load(path, encoding)

    def detach(self) -> None:
        """Stop reading the current source; a session this tool opened is closed."""
        self._require_running()
        self._runtime.post_detach()

    # ---- processing ---------------------------------------------------------------

    def set_parser(self, spec: ParserSpec) -> None:
        """Parse by another specification; unusable specs raise, the rows stay."""
        self._require_running()
        if not isinstance(spec, ParserSpec):
            raise TypeError(f"spec must be a ParserSpec, got {spec!r}")
        if spec.is_binary:
            build_frame_decoder(spec)
        else:
            build_line_parser(spec)
        self._runtime.post_set_parser(spec)

    def clear(self) -> None:
        """Forget the rows of the current source; the source stays attached."""
        self._require_running()
        self._runtime.post_clear()

    # ---- observation --------------------------------------------------------------

    def snapshot(self) -> PlotSnapshot:
        """The latest published snapshot (works after shutdown as well)."""
        return self._runtime.snapshot()

    def read_rows(self, start_index: int, end_index: int) -> RowBatch | None:
        """Copy rows ``[start, end)``, at most ``READ_CHUNK_ROWS`` per call."""
        return self._runtime.read_rows(start_index, end_index)

    def list_serial_ports(self) -> list[SourcePort]:
        """Enumerate the serial ports (nothing is opened); ``[]`` without a serial source."""
        if self._serial_source is None:
            return []
        return list(self._serial_source.list_ports())

    def is_endpoint_busy(self, endpoint: str) -> bool:
        """Whether a session already holds ``endpoint``; ``False`` without a serial source."""
        if self._serial_source is None:
            return False
        return self._serial_source.is_endpoint_busy(endpoint)

    def subscribe(self, listener: PlotListener) -> Unsubscribe:
        """Deliver the worker's events to ``listener``; a no-op after shutdown."""
        unsubscribe = self._runtime.add_listener(listener)
        with self._lock:
            if not self._shut_down:
                return unsubscribe
        # shutdown won the race: undo the registration (it dropped every listener).
        unsubscribe()
        return lambda: None

    def shutdown(self, timeout_s: float = 3.0) -> None:
        """Stop the worker, close a session this tool opened, drop every listener.

        Idempotent. A worker that outlives ``timeout_s`` stays alive as a
        daemon thread and is reported in the log.
        """
        with self._lock:
            first_call = not self._shut_down
            self._shut_down = True
        if not first_call:
            return
        ended = self._runtime.stop(timeout_s)
        unsubscribe = self._serial_unsubscribe
        self._serial_unsubscribe = None
        if unsubscribe is not None:
            try:
                unsubscribe()
            except Exception:
                _LOG.exception("plot service: unsubscribing from the serial source failed")
        # The worker closes a session it released itself; what it left behind
        # (it was stopped first) is closed here, on the caller's thread.
        for released in self._runtime.take_releases():
            if self._serial_source is None:
                break
            try:
                self._serial_source.close(released.source_id)
            except Exception as exc:  # noqa: BLE001 - nothing is listening any more
                # No listener is left and the pane is usually gone: the sentence
                # goes to the workbench log, and to the snapshot for whoever reads it.
                failure = messages.owned_session_close_failed(released.display_name, str(exc))
                _LOG.error("%s", failure, exc_info=True)
                self._runtime.note_failure(failure)
        self._runtime.drop_listeners()
        if not ended:
            _LOG.warning(messages.worker_busy(timeout_s))

    # ---- guards ------------------------------------------------------------------

    def _require_running(self) -> None:
        with self._lock:
            if self._shut_down:
                raise RuntimeError(messages.service_closed())
