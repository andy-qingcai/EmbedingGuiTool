"""The one application-layer facade the RTT presentation layer may talk to.

Widgets depend on :class:`RttApi` (a protocol) and receive an implementation by
injection - in production ``RttService``, in GUI tests a fake. The display
therefore never touches threads, sockets or the GDB protocol.

Threading contract
------------------
* One ``rtt-worker`` thread owns the GDB session and the RTT control block it
  found. Nothing else reads or writes the socket.
* ``connect`` / ``scan`` / ``start_streaming`` / ``stop_streaming`` / ``write``
  are asynchronous requests: arguments and preconditions are checked
  synchronously (raising), the work happens on the worker, and the outcome
  arrives through the listener and the snapshot. ``disconnect`` is synchronous
  (it waits briefly for the socket to close) because the user asked for it and
  the pane must not be left believing a connection is gone when it is not.
* Every listener callback runs on the *rtt-worker thread*. Callbacks must
  return quickly, must not touch widgets and must not make a blocking request
  (``disconnect`` / ``shutdown``) - the worker is the thread that would have to
  answer it.
* ``snapshot`` / ``subscribe`` / ``shutdown`` are safe from any thread.
* Every request above raises ``RuntimeError`` once the service is shut down;
  ``snapshot`` and ``subscribe`` keep answering (the latter with a no-op
  unsubscriber).

Nothing here acts on a debug probe: the tool only opens a TCP connection to a
GDB Server the user is already running, and only when the user asks for it.
"""

from __future__ import annotations

from collections.abc import Callable
from typing import Protocol, runtime_checkable

from egt.tools.rtt.application.dtos import RttDataEvent, RttLogEvent, RttSnapshot

#: Key under which a composition root may publish the RTT api in ToolHost.get_service.
SERVICE_KEY = "egt.rtt.api"

#: J-Link GDB Server's default listen address.
DEFAULT_HOST = "127.0.0.1"
DEFAULT_PORT = 2331

#: Cortex-M SRAM typically starts here; the control block is somewhere in it.
DEFAULT_SCAN_START = 0x20000000
DEFAULT_SCAN_SIZE = 0x20000

#: A scan reads the whole range over GDB; keep a mistaken input bounded.
MAX_SCAN_BYTES = 4 << 20

#: How much one up channel may hand over per poll (the rest waits for the next).
READ_CHUNK_BYTES = 4096

Unsubscribe = Callable[[], None]


class RttListener(Protocol):
    """Observer of the RTT session. All methods are called on the rtt-worker thread."""

    def on_data(self, event: RttDataEvent) -> None:
        """Bytes read from one up channel; already consumed on the target."""

    def on_snapshot(self, snapshot: RttSnapshot) -> None:
        """State, channels, the control block or the last error changed."""

    def on_stats(self, snapshot: RttSnapshot) -> None:
        """Counters refreshed while data arrives; throttled to a few hertz."""

    def on_log(self, event: RttLogEvent) -> None:
        """A human-readable line about what the worker just did or failed to do."""


@runtime_checkable
class RttApi(Protocol):
    """Use cases of the RTT context, as seen by the display."""

    # ---- connection ---------------------------------------------------------------
    def connect(self, host: str = DEFAULT_HOST, port: int = DEFAULT_PORT) -> None:
        """Connect to a GDB Server asynchronously.

        Raises ``ValueError`` for a blank host or a port outside 1..65535.
        A server that cannot be reached, refuses the handshake or closes during
        it is reported through ``snapshot().error`` (state ``ERROR``); nothing
        reconnects by itself.
        """

    def disconnect(self) -> None:
        """Stop streaming and close the GDB session, waiting briefly for the worker.

        Idempotent. Raises ``RuntimeError`` after shutdown and ``RttError`` when
        the worker does not close the socket within a few seconds.
        """

    # ---- control block ------------------------------------------------------------
    def scan(self, start: int = DEFAULT_SCAN_START, size: int = DEFAULT_SCAN_SIZE) -> None:
        """Scan target memory for the RTT control block, asynchronously.

        ``start`` is an absolute address, ``size`` at most ``MAX_SCAN_BYTES``.
        A missing signature, an unparsable block or an unreadable range is
        reported through ``snapshot().error``; the session stays open for a
        retry with another range. Streaming stops when a scan starts.
        Raises ``RttNotConnectedError`` without a session.
        """

    def start_streaming(self) -> None:
        """Poll the up buffers until ``stop_streaming`` / ``disconnect``.

        Raises ``RttNotConnectedError`` without a session and
        ``RttNotScannedError`` before a control block was found.
        """

    def stop_streaming(self) -> None:
        """Stop polling; the session and the channel list stay."""

    # ---- down buffer --------------------------------------------------------------
    def write(self, channel: int, data: bytes) -> None:
        """Queue a write into down channel ``channel``; as much as fits is written.

        Raises ``ValueError`` for a non-bytes payload, empty data or a negative
        channel, ``RttNotConnectedError`` / ``RttNotScannedError`` in the wrong
        state, ``RttChannelError`` for an index the control block does not have.
        A short write is reported in ``snapshot().error`` and as a log line.
        """

    # ---- observation --------------------------------------------------------------
    def snapshot(self) -> RttSnapshot: ...

    def subscribe(self, listener: RttListener) -> Unsubscribe: ...

    def shutdown(self, timeout_s: float = 3.0) -> None:
        """Stop the worker thread, close the session, drop every listener.

        Idempotent and safe to call again. A worker that outlives ``timeout_s``
        stays alive as a daemon thread and is logged; the socket is closed from
        the caller in that case.
        """
