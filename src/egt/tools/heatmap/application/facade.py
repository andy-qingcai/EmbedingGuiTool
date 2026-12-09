"""The one application-layer facade the heatmap presentation layer may talk to.

Widgets depend on :class:`HeatmapApi` (a protocol) and receive an implementation by
injection - in production ``HeatmapService``, in GUI tests a fake. The display
therefore never touches threads, the serial tool or files, and the service
never touches Qt.

Threading contract
------------------
* One ``heatmap-worker`` thread owns the frame pipeline (the decoder), the
  ingest queue and the authoritative :class:`~egt.tools.heatmap.domain.frame_store.FrameStore`.
  Nothing else touches them, so they need no locks; reads from other threads
  take a frame out under the runtime's lock - a reference to immutable bytes,
  with the layout that split it - and decode it outside.
* ``attach_serial`` / ``open_serial`` / ``load_file`` / ``detach`` /
  ``set_spec`` / ``clear`` are asynchronous requests: arguments and
  preconditions are checked synchronously (raising), the work happens on the
  worker, and the outcome arrives through the listener and the snapshot.
* Every listener callback runs on the *heatmap worker thread*. Callbacks must
  return quickly and must not touch widgets.
* ``snapshot`` / ``read_frame`` / ``list_serial_ports`` / ``is_endpoint_busy`` /
  ``shutdown`` block briefly and are safe from any thread.
* Every request above raises ``RuntimeError`` once the service is shut down;
  ``snapshot``, ``read_frame`` and the two port queries keep answering.
* Raw bytes arrive from the serial service on *its* worker threads, right inside
  that session's pipeline: the adapter only enqueues them into a bounded queue.
  A chunk that does not fit is dropped and counted (``dropped_chunks``): the
  stream has a hole there, the frames in between are lost, and the first frame
  after it says so (``after_gap``).

Frames
------
Frames are numbered from 0 for the current stream: since the source was
attached, the file loaded, the last ``clear`` or the last ``set_spec`` (which
re-splits the raw bytes still retained). The display is told which indices
arrived (``FrameNotice``) and fetches the frames it shows one by one.

The tool never owns a serial port: ``open_serial`` asks the serial service to
open a session and the heatmap reads it like any other. Nothing here acts on
hardware beyond that open - and the close of what it opened: the session is
closed at ``detach``, when another source replaces it, and at ``shutdown``.
"""

from __future__ import annotations

from collections.abc import Callable
from typing import Protocol, runtime_checkable

from egt.tools.heatmap.application.dtos import (
    FrameData,
    FrameNotice,
    HeatmapSnapshot,
    SourcePort,
)
from egt.tools.heatmap.domain.spec import FrameSpec

#: Key under which the composition root may publish the heatmap api in ToolHost.get_service.
SERVICE_KEY = "egt.heatmap.api"

Unsubscribe = Callable[[], None]


class HeatmapListener(Protocol):
    """Observer of the heatmap session. All methods are called on the heatmap worker thread."""

    def on_frames(self, notice: FrameNotice) -> None:
        """Frames were appended to the history: the newest indices and the oldest one held.

        Throttled to a few dozen per second, so one notice may stand for many
        frames. After a restart of the stream (``set_spec`` / ``clear`` / a new
        source) the snapshot says so before the first notice.
        """

    def on_snapshot(self, snapshot: HeatmapSnapshot) -> None:
        """Source, spec, error or the list of attachable sessions changed."""

    def on_stats(self, snapshot: HeatmapSnapshot) -> None:
        """Counters refreshed while frames arrive; throttled to about 4 Hz."""


@runtime_checkable
class HeatmapApi(Protocol):
    """Use cases of the heatmap context, as seen by the display."""

    # ---- sources ------------------------------------------------------------------
    def attach_serial(self, session_id: str) -> None:
        """Read an existing serial session (one from ``snapshot().sources``).

        Replaces the current source. Raises ``SourceNotFoundError`` for an
        unknown id. Only bytes that arrive from now on are seen - the stream
        may begin in the middle of a frame, which is why a header helps: the
        first bytes are skipped until a frame start is certain.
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
        malformed endpoint (or a label that is not text - checked before the
        port is touched), for a port another session holds, and when the
        session's capture files cannot be created (then no session is opened).
        """

    def load_file(self, path: str) -> None:
        """Read a whole file into the history (asynchronously; ``loading`` says when done).

        Replaces the current source. A file that is missing, unreadable or
        larger than the limit is reported through the snapshot's ``error``.
        More frames than the history holds are cut from the *front*: what is
        kept is the end of the file.
        """

    def detach(self) -> None:
        """Stop reading the current source; a session this tool opened is closed.

        Idempotent. The frames already in the history stay readable until the
        next source is attached or ``clear`` is called.
        """

    # ---- processing ---------------------------------------------------------------
    def set_spec(self, spec: FrameSpec) -> None:
        """Split the stream by another frame specification.

        Raises ``FrameSpecError`` synchronously for an unusable spec; the
        current frames are kept then. Otherwise the raw bytes still retained
        (a few MB at most) are split again at once and the stream restarts
        at frame 0 - so rows, columns, the header and the value type can be
        tried until the picture makes sense, without waiting for new data.
        """

    def clear(self) -> None:
        """Forget the frames of the current stream; the source stays attached."""

    # ---- observation --------------------------------------------------------------
    def snapshot(self) -> HeatmapSnapshot: ...

    def read_frame(self, index: int) -> FrameData | None:
        """Frame ``index`` of the stream, decoded.

        ``None`` when the history does not hold it: not arrived yet, evicted,
        or from before the stream restarted. Raises ``ValueError`` for a
        negative index or one that is not an integer. Blocks briefly; the decoding
        happens outside the worker's lock.
        """

    def list_serial_ports(self) -> list[SourcePort]:
        """Enumerate the serial ports (nothing is opened). Blocks briefly."""

    def is_endpoint_busy(self, endpoint: str) -> bool: ...

    def subscribe(self, listener: HeatmapListener) -> Unsubscribe: ...

    def shutdown(self, timeout_s: float = 3.0) -> None:
        """Stop the worker, close a session this tool opened, drop every listener.

        Idempotent; safe to call again. ``timeout_s`` bounds the wait for the
        worker; one that outlives it stays alive as a daemon thread. A close
        that fails here has no listener left to tell: it is logged for the
        workbench log and put into ``snapshot().error``.
        """
