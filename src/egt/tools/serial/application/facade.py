"""The one application-layer facade the presentation layer may talk to.

Widgets depend on :class:`SerialToolApi` (a protocol) and receive an
implementation by injection - in production ``SerialSessionService``, in GUI
tests a fake. Widgets therefore never touch transports, threads or files, and
the service never touches Qt: the display and the ingest/process stages are
separated by this interface alone.

Threading contract
------------------
* ``open_session`` / ``close_session`` / ``set_*`` are asynchronous requests:
  they return immediately and the outcome arrives through the listener.
* Every listener callback runs on a *session worker thread*. Callbacks must
  return quickly and must not touch widgets; the presentation bridges them to
  the GUI thread (bounded queue + timer or queued signals).
* ``sessions`` / ``session`` / ``list_ports`` / ``set_capture(True)`` / ``shutdown``
  block briefly and are safe to call from any thread.
"""

from __future__ import annotations

from collections.abc import Callable, Sequence
from typing import Protocol, runtime_checkable

from egt.tools.serial.application.dtos import CaptureInfo, PortInfo, SessionSnapshot
from egt.tools.serial.domain.config import SerialConfig
from egt.tools.serial.domain.stream import FramingMode, StreamRecord

#: Key under which the composition root publishes the serial api in ToolHost.get_service.
SERVICE_KEY = "egt.serial.api"

Unsubscribe = Callable[[], None]


class SessionListener(Protocol):
    """Observer of everything that happens to the service's sessions.

    All three methods are called on session worker threads. An exception in a
    listener is logged and does not affect the session or other listeners.
    """

    def on_records(self, session_id: str, records: Sequence[StreamRecord]) -> None:
        """Processed records, in stream order, already visible in ``session().stats``."""

    def on_session_changed(self, snapshot: SessionSnapshot) -> None:
        """State, error, framing, encoding or capture changed (a CLOSED snapshot means removed)."""

    def on_stats(self, snapshot: SessionSnapshot) -> None:
        """Rate/counter refresh while data flows; throttled to about twice a second."""


@runtime_checkable
class SerialToolApi(Protocol):
    """Use cases of the serial-tool context, as seen by the display."""

    # ---- ingestion endpoints -------------------------------------------------
    def list_ports(self) -> list[PortInfo]:
        """Enumerate openable endpoints. Blocks for up to a few seconds; raises PortScanError."""

    # ---- session lifecycle ---------------------------------------------------
    def open_session(self, config: SerialConfig, *, capture: bool = False) -> str:
        """Start opening a session and return its id immediately (state OPENING).

        Raises ``ConfigError`` for an invalid config, ``PortInUseError`` when another
        session already owns this (non-virtual) endpoint, ``CaptureError`` when
        ``capture`` is requested but the files cannot be created (the session is
        then not created at all). Transport failures arrive asynchronously as
        an ERROR snapshot.
        """

    def close_session(self, session_id: str) -> None:
        """Ask a session to close. Unknown ids raise ``SessionNotFoundError``."""

    def close_all(self) -> None:
        """Ask every session to close (used when the tool is deactivated)."""

    # ---- sending -------------------------------------------------------------
    def send(self, session_id: str, payload: bytes) -> int:
        """Queue ``payload`` for writing; returns the accepted byte count.

        Raises ``SessionNotFoundError`` for unknown ids and ``SessionNotOpenError``
        when the session is not OPEN. Write failures arrive asynchronously. So
        does a send that found the session gone when its turn came: those bytes
        are not written and a NOTICE in the record stream says so - "accepted"
        is never left to read as "sent".
        """

    # ---- queries -------------------------------------------------------------
    def is_endpoint_busy(self, endpoint: str) -> bool:
        """Whether an active session already owns this endpoint."""

    def sessions(self) -> list[SessionSnapshot]:
        """Snapshots of all active sessions, in creation order."""

    def session(self, session_id: str) -> SessionSnapshot | None:
        """Latest snapshot of one session, or ``None``."""

    # ---- processing options (applied by the session's worker thread) ----------
    def set_framing(self, session_id: str, mode: FramingMode) -> None: ...

    def set_encoding(self, session_id: str, encoding: str) -> None:
        """Change text decoding for subsequent records.

        Raises ``ConfigError`` for unknown codecs.
        """

    def set_capture(self, session_id: str, enabled: bool) -> CaptureInfo | None:
        """Start (returns the new :class:`CaptureInfo`, raises ``CaptureError``)
        or stop (returns ``None``)."""

    # ---- observation ---------------------------------------------------------
    def subscribe(self, listener: SessionListener) -> Unsubscribe:
        """Register a listener; returns the unsubscriber. Callbacks run on worker threads."""

    def shutdown(self, timeout_s: float = 3.0) -> None:
        """Close all sessions and wait up to ``timeout_s`` for the workers. Idempotent."""
