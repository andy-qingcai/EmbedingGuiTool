"""The serial tool's application facade: one service, many concurrent sessions.

Implements :class:`SerialToolApi`. Threading model:

* ``open_session`` validates and reserves synchronously (occupancy, capture
  files), publishes the OPENING snapshot, starts the worker and returns the id
  at once; the transport *open* happens on the worker.
* Everything a session owns (transport, aggregate, pipeline, capture sink) is
  touched only by its worker thread; the service only reads cheap attributes
  of them (GIL-atomic) when assembling snapshots under its own lock.
* The service lock guards the session table + snapshot cache. The one piece
  of I/O under it is the creation of a new session's capture files in
  ``open_session`` (bounded: a directory, two files and their headers), kept
  there so that a failed open leaves no half-registered session; turning
  capture on for an existing session creates its files outside the lock, and
  listeners are always dispatched after it is released.
"""

from __future__ import annotations

import logging
import os
import re
import secrets
import threading
import time
from dataclasses import dataclass

from egt.shared.clock import Clock, SystemClock
from egt.tools.serial.application.dtos import CaptureInfo, PortInfo, SessionSnapshot
from egt.tools.serial.application.facade import SerialToolApi, SessionListener, Unsubscribe
from egt.tools.serial.application.pipeline import canonical_encoding
from egt.tools.serial.application.ports import (
    CaptureError,
    CaptureSink,
    CaptureStore,
    PortScanError,
    PortScanner,
    Transport,
    TransportFactory,
)
from egt.tools.serial.application.runtime import DEFAULT_FRAMING, RunnerHooks, SessionRunner
from egt.tools.serial.domain.config import SerialConfig
from egt.tools.serial.domain.errors import (
    ConfigError,
    PortInUseError,
    SessionNotFoundError,
    SessionNotOpenError,
)
from egt.tools.serial.domain.rates import RateMeter
from egt.tools.serial.domain.session import SerialSession, SessionState
from egt.tools.serial.domain.stream import FramingMode, StreamRecord

_LOG = logging.getLogger(__name__)

#: Single-send payload cap (bounded handling: one command can never balloon).
MAX_SEND_BYTES = 1024 * 1024
_SCHEME = re.compile(r"^[A-Za-z][A-Za-z0-9+.-]*://")


@dataclass(slots=True)
class _Entry:
    """Per-session service bookkeeping (created under the service lock)."""

    session: SerialSession
    runner: SessionRunner
    rx_meter: RateMeter
    tx_meter: RateMeter
    revision: int = 0


class SerialSessionService(SerialToolApi):
    """Owns the session table, listener fan-out and snapshot publication."""

    def __init__(
        self,
        transport_factory: TransportFactory,
        capture_store: CaptureStore | None,
        clock: Clock | None = None,
        *,
        port_scanner: PortScanner | None = None,
        stats_interval_s: float = 0.5,
        idle_flush_s: float = 0.1,
    ) -> None:
        if isinstance(stats_interval_s, bool) or not isinstance(stats_interval_s, (int, float)):
            raise ValueError(f"stats_interval_s must be a number, got {stats_interval_s!r}")
        if stats_interval_s <= 0:
            raise ValueError(f"stats_interval_s must be positive, got {stats_interval_s!r}")
        bad_idle = isinstance(idle_flush_s, bool) or not isinstance(idle_flush_s, (int, float))
        if bad_idle or idle_flush_s < 0:
            raise ValueError(f"idle_flush_s must be a non-negative number, got {idle_flush_s!r}")
        self._transport_factory = transport_factory
        self._capture_store = capture_store
        self._port_scanner = port_scanner
        self._clock = clock if clock is not None else SystemClock()
        self._stats_interval_s = float(stats_interval_s)
        self._idle_flush_s = float(idle_flush_s)
        self._lock = threading.RLock()
        self._entries: dict[str, _Entry] = {}  # insertion order = creation order
        self._snapshots: dict[str, SessionSnapshot] = {}
        self._listeners: list[SessionListener] = []
        self._shut_down = False

    # ---- ingestion endpoints -----------------------------------------------

    def list_ports(self) -> list[PortInfo]:
        if self._port_scanner is None:
            return []
        try:
            return list(self._port_scanner.list_ports())
        except PortScanError:
            raise
        except Exception as exc:
            raise PortScanError(f"端口枚举失败：{exc}") from exc

    # ---- session lifecycle ---------------------------------------------------

    def open_session(self, config: SerialConfig, *, capture: bool = False) -> str:
        with self._lock:
            if self._shut_down:
                raise RuntimeError("服务已关闭，无法再打开会话")
            self._check_endpoint_free(config)
            # Build the transport synchronously; create() failures leave no session.
            transport = self._transport_factory.create(config)
            session_id = self._new_session_id()
            sink = None
            if capture:
                sink = self._create_sink_or_unavailable(session_id, config.display_name)
            session = SerialSession(session_id, config)
            session.mark_opening()
            entry = self._build_entry(session, transport)
            self._entries[session_id] = entry
            opening = self._snapshot_locked(entry)
        # Dispatch OPENING on this thread; the runner is not started yet, so it
        # cannot outrun the listeners, and dispatch happens outside the lock.
        self._dispatch_changed(opening)
        if sink is not None:
            entry.runner.enqueue_set_capture(sink)
        entry.runner.start()
        return session_id

    def close_session(self, session_id: str) -> None:
        entry = self._entry_or_raise(session_id)
        entry.runner.enqueue_close()

    def close_all(self) -> None:
        with self._lock:
            entries = list(self._entries.values())
        for entry in entries:
            entry.runner.enqueue_close()

    # ---- sending ---------------------------------------------------------------

    def send(self, session_id: str, payload: bytes) -> int:
        data = bytes(payload)
        if len(data) > MAX_SEND_BYTES:
            raise ConfigError(f"发送载荷超过单次上限 {MAX_SEND_BYTES} 字节")
        with self._lock:
            entry = self._entry_or_raise(session_id)
            if entry.session.state is not SessionState.OPEN:
                raise SessionNotOpenError(f"会话 {session_id} 未处于打开状态，无法发送")
        entry.runner.enqueue_send(data)
        return len(data)

    # ---- queries -----------------------------------------------------------------

    def is_endpoint_busy(self, endpoint: str) -> bool:
        endpoint = str(endpoint)
        if _SCHEME.match(endpoint):  # virtual endpoints are shareable by design
            return False
        key = os.path.normcase(endpoint)
        with self._lock:
            for entry in self._entries.values():
                config = entry.session.config
                if not config.is_virtual and config.endpoint_key == key:
                    return True
        return False

    def sessions(self) -> list[SessionSnapshot]:
        with self._lock:
            return [self._snapshots[entry.session.session_id] for entry in self._entries.values()]

    def session(self, session_id: str) -> SessionSnapshot | None:
        with self._lock:
            return self._snapshots.get(session_id)

    # ---- processing options ------------------------------------------------------

    def set_framing(self, session_id: str, mode: FramingMode) -> None:
        entry = self._entry_or_raise(session_id)
        entry.runner.enqueue_set_framing(mode)  # unknown values raise here, synchronously

    def set_encoding(self, session_id: str, encoding: str) -> None:
        entry = self._entry_or_raise(session_id)
        canonical_encoding(encoding)  # validate synchronously: unknown codecs raise ConfigError
        entry.runner.enqueue_set_encoding(encoding)

    def set_capture(self, session_id: str, enabled: bool) -> CaptureInfo | None:
        sink: CaptureSink | None = None
        if enabled:
            entry = self._entry_or_raise(session_id)
            # File creation stays on the caller thread (brief, bounded) so a
            # failure surfaces synchronously as CaptureError, as contracted.
            # It is disk I/O, so it happens outside the service lock: that lock
            # guards the session table and the snapshot cache, nothing else -
            # while one session's files are being made, every other session's
            # snapshots keep flowing.
            label = entry.session.config.display_name
            sink = self._create_sink_or_unavailable(session_id, label)
            with self._lock:
                gone = self._entries.get(session_id) is not entry
            if gone:
                # The session closed meanwhile: these files belong to nobody.
                self._close_sink_quietly(sink, session_id)
                raise SessionNotFoundError(f"会话不存在或已关闭：{session_id}")
        else:
            entry = self._entry_or_raise(session_id)
        entry.runner.enqueue_set_capture(sink)
        return sink.info if sink is not None else None

    # ---- observation -----------------------------------------------------------

    def subscribe(self, listener: SessionListener) -> Unsubscribe:
        with self._lock:
            self._listeners.append(listener)

        def _unsubscribe() -> None:
            with self._lock:
                try:
                    self._listeners.remove(listener)
                except ValueError:
                    pass  # already removed: unsubscribing twice is not an error

        return _unsubscribe

    def shutdown(self, timeout_s: float = 3.0) -> None:
        with self._lock:
            self._shut_down = True
            entries = list(self._entries.values())
        for entry in entries:
            entry.runner.enqueue_close()
        deadline = time.monotonic() + max(timeout_s, 0.0)
        for entry in entries:
            entry.runner.join(max(deadline - time.monotonic(), 0.0))
        # Sessions whose threads failed to finish in time stay listed (honesty
        # over fake success); they are daemon threads and die with the process.

    # ---- internals -------------------------------------------------------------

    def _check_endpoint_free(self, config: SerialConfig) -> None:
        if config.is_virtual:
            return
        for entry in self._entries.values():
            if entry.session.config.endpoint_key == config.endpoint_key:
                owner = entry.session.session_id
                raise PortInUseError(f"端点 {config.endpoint} 已被会话 {owner} 占用")

    def _new_session_id(self) -> str:
        while True:
            session_id = secrets.token_hex(4)  # 8 hex characters
            if session_id not in self._entries:
                return session_id

    def _create_sink_or_unavailable(self, session_id: str, label: str) -> CaptureSink:
        if self._capture_store is None:
            raise CaptureError("落盘不可用：未配置存储后端")
        return self._capture_store.create(session_id, label)

    @staticmethod
    def _close_sink_quietly(sink: CaptureSink, session_id: str) -> None:
        """Close a sink that never reached its (meanwhile closed) session's worker."""
        try:
            sink.close()
        except Exception:
            _LOG.exception("orphaned capture sink close failed (session %s)", session_id)

    def _build_entry(self, session: SerialSession, transport: Transport) -> _Entry:
        rx_meter = RateMeter()
        tx_meter = RateMeter()
        # The hooks resolve the entry late: hooks fire only from the runner's
        # thread, which starts after this function has returned the entry.
        holder: list[_Entry] = []
        hooks = RunnerHooks(
            publish_records=lambda records: self._dispatch_records(session.session_id, records),
            publish_state=lambda: self._publish_state(holder[0]),
            publish_stats=lambda: self._publish_stats(holder[0]),
        )
        runner = SessionRunner(
            session,
            transport,
            self._clock,
            hooks,
            rx_meter,
            tx_meter,
            stats_interval_s=self._stats_interval_s,
            idle_flush_s=self._idle_flush_s,
            framing=DEFAULT_FRAMING,
        )
        entry = _Entry(session=session, runner=runner, rx_meter=rx_meter, tx_meter=tx_meter)
        holder.append(entry)
        return entry

    def _entry_or_raise(self, session_id: str) -> _Entry:
        with self._lock:
            entry = self._entries.get(session_id)
        if entry is None:
            raise SessionNotFoundError(f"会话不存在或已关闭：{session_id}")
        return entry

    # -- snapshot assembly (the lock guards table + cache, never I/O) -------------

    def _snapshot_locked(self, entry: _Entry) -> SessionSnapshot:
        session = entry.session
        runner = entry.runner
        entry.revision += 1
        now_mono = self._clock.monotonic_ns()
        stats = session.stats.snapshot(
            entry.rx_meter.rate_bps(now_mono), entry.tx_meter.rate_bps(now_mono)
        )
        snapshot = SessionSnapshot(
            session_id=session.session_id,
            revision=entry.revision,
            config=session.config,
            state=session.state,
            framing=runner.framing,
            encoding=runner.encoding,
            stats=stats,
            error=runner.current_error(),
            capture=runner.capture_info,
        )
        if snapshot.state is SessionState.CLOSED:
            self._entries.pop(session.session_id, None)
            self._snapshots.pop(session.session_id, None)
        else:
            self._snapshots[session.session_id] = snapshot
        return snapshot

    def _publish_state(self, entry: _Entry) -> None:
        with self._lock:
            if self._entries.get(entry.session.session_id) is not entry:
                return  # already removed (e.g. after shutdown); drop the stale callback
            snapshot = self._snapshot_locked(entry)
        self._dispatch_changed(snapshot)

    def _publish_stats(self, entry: _Entry) -> None:
        with self._lock:
            if self._entries.get(entry.session.session_id) is not entry:
                return
            snapshot = self._snapshot_locked(entry)
        self._dispatch_stats(snapshot)

    # -- listener fan-out (outside the lock; one bad listener never spreads) ------

    def _dispatch_records(self, session_id: str, records: list[StreamRecord]) -> None:
        with self._lock:
            listeners = tuple(self._listeners)
        for listener in listeners:
            try:
                listener.on_records(session_id, records)
            except Exception:
                _LOG.exception("listener on_records failed (session %s)", session_id)

    def _dispatch_changed(self, snapshot: SessionSnapshot) -> None:
        with self._lock:
            listeners = tuple(self._listeners)
        for listener in listeners:
            try:
                listener.on_session_changed(snapshot)
            except Exception:
                _LOG.exception(
                    "listener on_session_changed failed (session %s)", snapshot.session_id
                )

    def _dispatch_stats(self, snapshot: SessionSnapshot) -> None:
        with self._lock:
            listeners = tuple(self._listeners)
        for listener in listeners:
            try:
                listener.on_stats(snapshot)
            except Exception:
                _LOG.exception("listener on_stats failed (session %s)", snapshot.session_id)
