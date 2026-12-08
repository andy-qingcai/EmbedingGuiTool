"""Per-session worker runtime: one thread that owns everything for its session.

Ownership model - the runner *exclusively* owns the transport, the session
aggregate, the pipeline (framer + decoder) and the capture sink. No other
thread touches them, so none of them need locks. Commands enter through a
queue; results flow out through service-injected hooks (the runner never sees
listeners). The transport is *opened* on the worker thread because ``open()``
may block for seconds and must never stall the GUI thread.

Failure model - every exception is caught inside the loop and converted into a
session event; the thread never dies silently. Read/write/device failures put
the session into ERROR (transport closed, thread alive, waiting for commands,
e.g. ``close``). Capture write failures are *not* session errors: capture is
stopped, the session stays OPEN.
"""

from __future__ import annotations

import logging
import queue
import threading
from collections.abc import Callable
from dataclasses import dataclass

from egt.shared.clock import Clock
from egt.tools.serial.application.dtos import CaptureInfo, SessionErrorInfo, SessionErrorKind
from egt.tools.serial.application.messages import (
    capture_failed,
    capture_started,
    capture_stopped,
    closed,
    device_lost,
    framing_changed,
    internal_error,
    open_failed,
    open_ok,
    read_failed,
    send_dropped,
    write_failed,
)
from egt.tools.serial.application.pipeline import StreamPipeline
from egt.tools.serial.application.ports import (
    CaptureSink,
    Transport,
    TransportError,
    TransportErrorKind,
)
from egt.tools.serial.domain.rates import RateMeter
from egt.tools.serial.domain.session import SerialSession, SessionState
from egt.tools.serial.domain.stream import DataChunk, Direction, FramingMode, StreamRecord

_LOG = logging.getLogger(__name__)

#: Read size handed to ``transport.read`` per poll.
MAX_READ_BYTES = 65536
#: Command poll interval while the session is not OPEN (no busy spin in ERROR).
ERROR_POLL_S = 0.2
#: Session state when no explicit framing was chosen: serial consoles speak lines.
DEFAULT_FRAMING = FramingMode.LINE


# -- commands (caller thread -> worker thread, via queue) ---------------------


@dataclass(frozen=True, slots=True)
class _Send:
    payload: bytes


@dataclass(frozen=True, slots=True)
class _SetFraming:
    mode: FramingMode


@dataclass(frozen=True, slots=True)
class _SetEncoding:
    encoding: str


@dataclass(frozen=True, slots=True)
class _SetCapture:
    sink: CaptureSink | None  # None = stop capture


@dataclass(frozen=True, slots=True)
class _Close:
    pass


@dataclass(frozen=True, slots=True)
class RunnerHooks:
    """Outbound callbacks, injected by the service (called on the worker thread)."""

    publish_records: Callable[[list[StreamRecord]], None]
    publish_state: Callable[[], None]
    publish_stats: Callable[[], None]


def _map_error_kind(kind: TransportErrorKind, phase: str) -> SessionErrorKind:
    """Transport failure kind mapped per failing phase (open/read/write)."""
    if kind in (TransportErrorKind.OPEN_FAILED, TransportErrorKind.UNSUPPORTED):
        return SessionErrorKind.OPEN_FAILED
    if kind is TransportErrorKind.DEVICE_LOST:
        return SessionErrorKind.DEVICE_LOST
    if kind is TransportErrorKind.READ_FAILED:
        return SessionErrorKind.READ_FAILED
    if kind is TransportErrorKind.WRITE_FAILED:
        return SessionErrorKind.WRITE_FAILED
    # TIMEOUT: a bounded call gave up - only writes block in practice.
    return {
        "open": SessionErrorKind.OPEN_FAILED,
        "read": SessionErrorKind.READ_FAILED,
        "write": SessionErrorKind.WRITE_FAILED,
    }[phase]


class SessionRunner:
    """One session's worker thread and its exclusively owned state."""

    def __init__(
        self,
        session: SerialSession,
        transport: Transport,
        clock: Clock,
        hooks: RunnerHooks,
        rx_meter: RateMeter,
        tx_meter: RateMeter,
        *,
        stats_interval_s: float = 0.5,
        idle_flush_s: float = 0.1,
        framing: FramingMode = DEFAULT_FRAMING,
    ) -> None:
        self._session = session
        self._transport = transport
        self._clock = clock
        self._hooks = hooks
        self._rx_meter = rx_meter
        self._tx_meter = tx_meter
        self._stats_interval_ns = int(stats_interval_s * 1_000_000_000)
        self._idle_flush_ns = int(idle_flush_s * 1_000_000_000)
        self._pipeline = StreamPipeline(session.session_id, framing, session.config.encoding)
        self._commands: queue.Queue[object] = queue.Queue()
        self._thread: threading.Thread | None = None
        self._capture: CaptureSink | None = None
        self._capture_info: CaptureInfo | None = None
        self._soft_error: SessionErrorInfo | None = None  # non-fatal (capture), shown until cleared
        self._last_rx_mono = clock.monotonic_ns()
        self._last_stats_mono = clock.monotonic_ns()
        self._data_since_stats = False
        self._parked = False  # an unexpected bug stopped the read loop; keep serving commands

    # -- service-facing surface (safe from any thread; queue-only) ----------

    @property
    def thread(self) -> threading.Thread | None:
        return self._thread

    @property
    def framing(self) -> FramingMode:
        return self._pipeline.framing

    @property
    def encoding(self) -> str:
        return self._pipeline.encoding

    @property
    def capture_info(self) -> CaptureInfo | None:
        return self._capture_info

    def current_error(self) -> SessionErrorInfo | None:
        """Hard failure from the aggregate, else the latest soft (capture) failure."""
        failure = self._session.failure
        if failure is not None:
            return SessionErrorInfo(SessionErrorKind(failure.kind), failure.message, failure.at_ns)
        return self._soft_error

    def enqueue_send(self, payload: bytes) -> None:
        self._commands.put(_Send(payload))

    def enqueue_set_framing(self, mode: FramingMode) -> None:
        self._commands.put(_SetFraming(FramingMode(mode)))

    def enqueue_set_encoding(self, encoding: str) -> None:
        self._commands.put(_SetEncoding(encoding))

    def enqueue_set_capture(self, sink: CaptureSink | None) -> None:
        self._commands.put(_SetCapture(sink))

    def enqueue_close(self) -> None:
        self._commands.put(_Close())

    def start(self) -> None:
        """Spawn the worker thread (named ``serial-<session_id>``, daemon)."""
        self._thread = threading.Thread(
            target=self._run, name=f"serial-{self._session.session_id}", daemon=True
        )
        self._thread.start()

    def join(self, timeout_s: float) -> None:
        if self._thread is not None:
            self._thread.join(timeout_s)

    # -- worker thread (from here on: this object is single-threaded) -------

    def _run(self) -> None:
        self._open_transport()
        while True:
            try:
                if self._step():
                    return
            except Exception:
                _LOG.exception("session %s: unexpected worker failure", self._session.session_id)
                self._park_after_bug()

    def _step(self) -> bool:
        """One loop iteration; True when the runner should exit (after closing)."""
        if self._parked or self._session.state is not SessionState.OPEN:
            if self._command_step(block=True):
                self._close_flow()
                return True
            return False
        return self._open_step()

    def _open_step(self) -> bool:
        if self._command_step(block=False):
            self._close_flow()
            return True
        self._read_once()
        self._idle_flush_step()
        self._stats_step()
        return False

    def _command_step(self, *, block: bool) -> bool:
        """Process queued commands; waits for the first one when ``block``. True = close."""
        while True:
            try:
                if block:
                    command = self._commands.get(timeout=ERROR_POLL_S)
                    block = False  # first wait blocks; drain the rest without waiting
                else:
                    command = self._commands.get_nowait()
            except queue.Empty:
                return False
            if isinstance(command, _Close):
                return True
            try:
                self._handle_command(command)
            except Exception:
                _LOG.exception("session %s: command %r failed", self._session.session_id, command)
                self._notice_internal()

    # -- open / data path ---------------------------------------------------

    def _open_transport(self) -> None:
        endpoint = self._session.config.endpoint
        try:
            self._transport.open()
        except TransportError as exc:
            self._fail(_map_error_kind(exc.kind, "open"), open_failed(endpoint, exc.message))
            return
        except Exception as exc:  # adapter bug surfaced as an open failure, never a crash
            _LOG.exception("session %s: transport.open crashed", self._session.session_id)
            self._fail(
                SessionErrorKind.OPEN_FAILED,
                open_failed(endpoint, internal_error(str(exc))),
            )
            return
        now = self._clock.now_ns()
        self._session.mark_opened(now)
        notice = self._pipeline.make_notice(open_ok(endpoint, self._session.config.describe()), now)
        self._emit_records([notice])
        self._hooks.publish_state()

    def _read_once(self) -> None:
        try:
            data = self._transport.read(self._session.config.read_timeout, MAX_READ_BYTES)
        except TransportError as exc:
            if exc.kind is TransportErrorKind.DEVICE_LOST:
                message = device_lost(exc.message)
            else:
                message = read_failed(exc.message)
            self._fail(_map_error_kind(exc.kind, "read"), message)
            return
        except Exception as exc:
            _LOG.exception("session %s: transport.read crashed", self._session.session_id)
            self._fail(SessionErrorKind.INTERNAL, read_failed(internal_error(str(exc))))
            return
        if not data:
            return
        now = self._clock.now_ns()
        chunk = DataChunk(self._session.session_id, Direction.RX, now, data)
        records = self._pipeline.feed(chunk)
        self._session.record_rx_chunk()
        self._session.record_rx(len(data), len(records), now)
        self._rx_meter.add(len(data), self._clock.monotonic_ns())
        self._last_rx_mono = self._clock.monotonic_ns()
        self._data_since_stats = True
        self._emit_chunk(chunk, records)

    def _idle_flush_step(self) -> None:
        """Line mode: push out a partial line once the stream has been idle a while."""
        if self._pipeline.pending_bytes == 0:
            return
        now_mono = self._clock.monotonic_ns()
        if now_mono - self._last_rx_mono <= self._idle_flush_ns:
            return
        records = self._pipeline.flush()
        self._last_rx_mono = now_mono
        if records:
            self._data_since_stats = True
            self._emit_records(records)

    def _stats_step(self) -> None:
        if not self._data_since_stats:
            return
        now_mono = self._clock.monotonic_ns()
        if now_mono - self._last_stats_mono < self._stats_interval_ns:
            return
        self._last_stats_mono = now_mono
        self._data_since_stats = False
        self._hooks.publish_stats()

    def _send(self, command: _Send) -> None:
        if self._session.state is not SessionState.OPEN:
            # The service validated when the caller asked; the session changed
            # before the worker got here. The caller was already told the bytes
            # were accepted, so dropping them is said out loud - in the stream
            # and in the capture, where whoever reads it back will look.
            notice = self._pipeline.make_notice(
                send_dropped(len(command.payload)), self._clock.now_ns()
            )
            self._emit_records([notice])
            return
        try:
            self._transport.write(command.payload)
        except TransportError as exc:
            self._fail(_map_error_kind(exc.kind, "write"), write_failed(exc.message))
            return
        except Exception as exc:
            _LOG.exception("session %s: transport.write crashed", self._session.session_id)
            self._fail(SessionErrorKind.INTERNAL, write_failed(internal_error(str(exc))))
            return
        now = self._clock.now_ns()
        chunk = DataChunk(self._session.session_id, Direction.TX, now, command.payload)
        records = self._pipeline.feed(chunk)
        self._session.record_tx_chunk()
        self._session.record_tx(len(command.payload), len(records), now)
        self._tx_meter.add(len(command.payload), self._clock.monotonic_ns())
        self._data_since_stats = True
        self._emit_chunk(chunk, records)

    # -- commands -----------------------------------------------------------

    def _handle_command(self, command: object) -> None:
        if isinstance(command, _Send):
            self._send(command)
        elif isinstance(command, _SetFraming):
            drained = self._pipeline.set_framing(command.mode)
            notice = self._pipeline.make_notice(
                framing_changed(command.mode.value), self._clock.now_ns()
            )
            self._emit_records([*drained, notice])
            self._hooks.publish_state()
        elif isinstance(command, _SetEncoding):
            self._pipeline.set_encoding(command.encoding)  # service validated already
            self._hooks.publish_state()
        elif isinstance(command, _SetCapture):
            self._set_capture(command.sink)
        else:
            raise AssertionError(f"unknown command: {command!r}")

    def _set_capture(self, sink: CaptureSink | None) -> None:
        now = self._clock.now_ns()
        if sink is not None:
            self._capture = sink
            self._capture_info = sink.info
            self._soft_error = None  # a fresh capture clears an old CAPTURE_FAILED badge
            path = str(self._capture_info.raw_path) if self._capture_info else ""
            notice = self._pipeline.make_notice(capture_started(path), now)
        else:
            self._stop_capture_quietly()
            notice = self._pipeline.make_notice(capture_stopped(), now)
        self._emit_records([notice])
        self._hooks.publish_state()

    # -- capture ------------------------------------------------------------

    def _emit_chunk(self, chunk: DataChunk, records: list[StreamRecord]) -> None:
        if self._capture is not None and chunk.data:
            try:
                self._capture.write_chunk(chunk)
                self._capture_info = self._capture.info
            except Exception as exc:
                self._capture_failed(exc)
        self._emit_records(records)

    def _emit_records(self, records: list[StreamRecord]) -> None:
        if not records:
            return
        if self._capture is not None:
            try:
                for record in records:
                    self._capture.write_record(record)
                self._capture_info = self._capture.info
            except Exception as exc:
                self._capture_failed(exc)
        self._hooks.publish_records(records)

    def _capture_failed(self, exc: Exception) -> None:
        """Stop capture, keep the session OPEN, surface CAPTURE_FAILED on snapshots."""
        _LOG.warning("session %s: capture failed: %s", self._session.session_id, exc)
        sink = self._capture
        self._capture = None
        self._capture_info = None
        reason = str(exc) or exc.__class__.__name__
        self._soft_error = SessionErrorInfo(
            SessionErrorKind.CAPTURE_FAILED, reason, self._clock.now_ns()
        )
        if sink is not None:
            try:
                sink.close()
            except Exception:
                _LOG.exception("session %s: capture sink close failed", self._session.session_id)
        notice = self._pipeline.make_notice(capture_failed(reason), self._clock.now_ns())
        self._hooks.publish_records([notice])
        self._hooks.publish_state()

    def _stop_capture_quietly(self) -> None:
        sink, self._capture, self._capture_info = self._capture, None, None
        if sink is not None:
            try:
                sink.close()
            except Exception:
                _LOG.exception("session %s: capture sink close failed", self._session.session_id)

    # -- failure / close ----------------------------------------------------

    def _fail(self, kind: SessionErrorKind, message: str) -> None:
        """Transport-level failure: ERROR state, transport closed, thread stays alive."""
        if self._session.state not in (SessionState.OPENING, SessionState.OPEN):
            return  # already in ERROR; the first failure is the one that counts
        now = self._clock.now_ns()
        self._session.mark_failure(kind.value, message, now)
        self._close_transport_quietly()
        notice = self._pipeline.make_notice(message, now)
        self._emit_records([notice])
        self._hooks.publish_state()

    def _close_flow(self) -> None:
        session = self._session
        try:
            session.mark_closing()
            self._hooks.publish_state()
            try:
                drained = self._pipeline.flush()  # no buffered byte is lost on close
            except Exception:
                _LOG.exception("session %s: final flush failed", session.session_id)
                drained = []
            notice = self._pipeline.make_notice(
                closed(session.config.endpoint), self._clock.now_ns()
            )
            self._emit_records([*drained, notice])
            self._close_transport_quietly()
            self._stop_capture_quietly()
            session.mark_closed()
            self._hooks.publish_state()
        except Exception:
            _LOG.exception("session %s: close flow failed", session.session_id)

    def _close_transport_quietly(self) -> None:
        try:
            self._transport.close()
        except Exception:
            _LOG.exception("session %s: transport close failed", self._session.session_id)

    def _notice_internal(self) -> None:
        """Publish an internal-error notice without changing session state."""
        try:
            notice = self._pipeline.make_notice(
                internal_error("命令处理异常"), self._clock.now_ns()
            )
            self._emit_records([notice])
        except Exception:
            _LOG.exception(
                "session %s: failed to publish internal-error notice", self._session.session_id
            )

    def _park_after_bug(self) -> None:
        """Stop the read loop after an unexpected bug; keep serving commands."""
        self._parked = True
        try:
            if self._session.state in (SessionState.OPENING, SessionState.OPEN):
                self._fail(SessionErrorKind.INTERNAL, internal_error("工作线程异常，已停止读取"))
            else:
                self._notice_internal()
        except Exception:
            _LOG.exception("session %s: parking after bug failed", self._session.session_id)
