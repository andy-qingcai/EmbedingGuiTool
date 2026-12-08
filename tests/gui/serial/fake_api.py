"""In-memory ``SerialToolApi`` for GUI tests - no transports, no threads of its own.

Listeners are invoked synchronously on the *caller's* thread, exactly like the
real service: calling ``emit_records`` from a ``threading.Thread`` exercises the
same cross-thread path the bridge must survive. Configurable knobs per test:

* ``open_behavior``: ``"open"`` (async -> OPEN immediately), ``"opening"``
  (stays OPENING until you ``emit_snapshot``), ``"error"`` (async ERROR snapshot).
* ``fail_next_open``: exception ``open_session`` raises synchronously.
* ``send_error`` / ``fail_set_framing`` / ``fail_set_encoding`` /
  ``fail_set_capture``: one-shot failures of the corresponding facade call.
* ``echo_send``: whether ``send`` also emits a TX record (default, like the
  real processing stage does).
"""

from __future__ import annotations

import os
import re
import threading
import time
from dataclasses import replace
from pathlib import Path

from egt.shared.codecs import safe_decode
from egt.tools.serial.application.dtos import (
    CaptureInfo,
    PortInfo,
    SessionErrorInfo,
    SessionErrorKind,
    SessionSnapshot,
)
from egt.tools.serial.application.facade import SessionListener, Unsubscribe
from egt.tools.serial.domain.config import SerialConfig
from egt.tools.serial.domain.errors import (
    PortInUseError,
    SessionNotFoundError,
    SessionNotOpenError,
)
from egt.tools.serial.domain.session import SessionState, SessionStatsSnapshot
from egt.tools.serial.domain.stream import Direction, FramingMode, RecordKind, StreamRecord


def make_config(
    endpoint: str = "/dev/ttyFAKE0",
    *,
    label: str | None = None,
    encoding: str = "utf-8",
    baudrate: int = 115200,
) -> SerialConfig:
    """A valid config for tests."""
    return SerialConfig(endpoint=endpoint, label=label, encoding=encoding, baudrate=baudrate)


def make_record(
    session_id: str = "s1",
    *,
    direction: Direction = Direction.RX,
    kind: RecordKind = RecordKind.DATA,
    data: bytes = b"hello",
    text: str | None = None,
    seq: int | None = None,
    timestamp_ns: int | None = None,
) -> StreamRecord:
    """A record; ``text`` defaults to the decoded ``data`` (like the processing stage)."""
    return StreamRecord(
        seq=seq if seq is not None else next(_SEQ_COUNTER),
        session_id=session_id,
        direction=direction,
        timestamp_ns=timestamp_ns if timestamp_ns is not None else _FIXED_TS_NS,
        kind=kind,
        data=data,
        text=text
        if text is not None
        else ("" if kind is RecordKind.NOTICE else safe_decode(data, "utf-8")),
    )


_SEQ_COUNTER = iter(range(1, 10**9))
_FIXED_TS_NS = 1_700_000_000_123_000_000  # a stable wall-clock instant for assertions
#: Same shape as the service's private scheme test: "scheme://..." is a virtual endpoint.
_SCHEME = re.compile(r"^[A-Za-z][A-Za-z0-9+.-]*://")


def make_snapshot(
    session_id: str = "s1",
    *,
    state: SessionState = SessionState.OPEN,
    config: SerialConfig | None = None,
    framing: FramingMode = FramingMode.CHUNK,
    encoding: str | None = None,
    stats: SessionStatsSnapshot | None = None,
    error: SessionErrorInfo | None = None,
    capture: CaptureInfo | None = None,
    revision: int = 1,
) -> SessionSnapshot:
    """A valid snapshot; ``encoding`` defaults to the config's encoding."""
    resolved_config = config or make_config()
    return SessionSnapshot(
        session_id=session_id,
        revision=revision,
        config=resolved_config,
        state=state,
        framing=framing,
        encoding=encoding if encoding is not None else resolved_config.encoding,
        stats=stats or SessionStatsSnapshot(),
        error=error,
        capture=capture,
    )


class FakeSerialApi:
    """Full in-memory implementation of the facade protocol."""

    def __init__(self, *, echo_send: bool = True) -> None:
        self._lock = threading.RLock()
        self._snapshots: dict[str, SessionSnapshot] = {}
        self._listeners: list[SessionListener] = []
        self._seq: dict[str, int] = {}
        self._next_id = 1
        self._creation_order: list[str] = []

        # knobs
        self.open_behavior = "open"  # "open" | "opening" | "error"
        self.fail_next_open: Exception | None = None
        self.send_error: Exception | None = None
        self.fail_set_framing: Exception | None = None
        self.fail_set_encoding: Exception | None = None
        self.fail_set_capture: Exception | None = None
        self.echo_send = echo_send

        # observations
        self.sent: list[tuple[str, bytes]] = []
        self.closed_ids: list[str] = []
        self.framing_changes: list[tuple[str, FramingMode]] = []
        self.encoding_changes: list[tuple[str, str]] = []
        self.capture_changes: list[tuple[str, bool]] = []

        # list_ports knobs
        self.ports: list[PortInfo] = []
        self.list_ports_error: Exception | None = None
        self.list_ports_delay_s: float = 0.0

    # ---- ingestion ------------------------------------------------------------

    def list_ports(self) -> list[PortInfo]:
        if self.list_ports_delay_s:
            time.sleep(self.list_ports_delay_s)
        if self.list_ports_error is not None:
            raise self.list_ports_error
        return list(self.ports)

    # ---- session lifecycle ------------------------------------------------------

    def open_session(self, config: SerialConfig, *, capture: bool = False) -> str:
        with self._lock:
            if self.fail_next_open is not None:
                exc = self.fail_next_open
                self.fail_next_open = None
                raise exc
            if not config.is_virtual:
                key = config.endpoint_key
                for snapshot in self._snapshots.values():
                    if snapshot.state.is_active and snapshot.config.endpoint_key == key:
                        raise PortInUseError(f"endpoint {config.endpoint} is already in use")
            session_id = f"s{self._next_id}"
            self._next_id += 1
            stats = SessionStatsSnapshot(opened_at_ns=time.time_ns())
            capture_info: CaptureInfo | None = None
            if capture:
                capture_info = CaptureInfo(
                    raw_path=Path(f"/tmp/egt-fake/{session_id}.bin"),
                    text_path=Path(f"/tmp/egt-fake/{session_id}.log"),
                    started_at_ns=time.time_ns(),
                )
            snapshot = make_snapshot(
                session_id,
                state=SessionState.OPENING,
                config=config,
                encoding=config.encoding,
                stats=stats,
                capture=capture_info,
            )
            self._snapshots[session_id] = snapshot
            self._creation_order.append(session_id)
            self._seq[session_id] = 0
            self._notify_session(snapshot)
        if self.open_behavior == "open":
            self._transition(session_id, SessionState.OPEN)
        elif self.open_behavior == "error":
            self._fail_session(session_id, "无法打开端口（模拟）")
        return session_id

    def close_session(self, session_id: str) -> None:
        with self._lock:
            snapshot = self._snapshots.get(session_id)
            if snapshot is None:
                raise SessionNotFoundError(f"unknown session: {session_id}")
            closed = replace(
                snapshot,
                revision=snapshot.revision + 1,
                state=SessionState.CLOSED,
                capture=None,
            )
            del self._snapshots[session_id]
            self.closed_ids.append(session_id)
            self._notify_session(closed)

    def close_all(self) -> None:
        for session_id in list(self._snapshots):
            self.close_session(session_id)

    def shutdown(self, timeout_s: float = 3.0) -> None:
        self.close_all()

    # ---- sending ------------------------------------------------------------------

    def send(self, session_id: str, payload: bytes) -> int:
        with self._lock:
            snapshot = self._snapshots.get(session_id)
            if snapshot is None:
                raise SessionNotFoundError(f"unknown session: {session_id}")
            if not snapshot.state.can_send:
                raise SessionNotOpenError(f"session {session_id} is not OPEN")
            if self.send_error is not None:
                exc = self.send_error
                self.send_error = None
                raise exc
            self.sent.append((session_id, bytes(payload)))
            if self.echo_send and payload:
                record = make_record(
                    session_id,
                    direction=Direction.TX,
                    data=payload,
                    seq=self._next_seq(session_id),
                )
                listeners = list(self._listeners)
            else:
                listeners = []
        for listener in listeners:
            listener.on_records(session_id, [record])
        return len(payload)

    # ---- queries ---------------------------------------------------------------------

    def is_endpoint_busy(self, endpoint: str) -> bool:
        """The service's rule exactly (``tests/gui/serial/test_fake_parity.py`` pins it):
        virtual endpoints are shareable by design, device names are compared with
        the platform's own case rules (``os.path.normcase``)."""
        endpoint = str(endpoint)
        if _SCHEME.match(endpoint):
            return False
        key = os.path.normcase(endpoint)
        with self._lock:
            for snapshot in self._snapshots.values():
                config = snapshot.config
                if not config.is_virtual and config.endpoint_key == key:
                    return True
        return False

    def sessions(self) -> list[SessionSnapshot]:
        with self._lock:
            return [self._snapshots[sid] for sid in self._creation_order if sid in self._snapshots]

    def session(self, session_id: str) -> SessionSnapshot | None:
        with self._lock:
            return self._snapshots.get(session_id)

    # ---- processing options -------------------------------------------------------------

    def set_framing(self, session_id: str, mode: FramingMode) -> None:
        with self._lock:
            snapshot = self._require(session_id)
            if self.fail_set_framing is not None:
                exc = self.fail_set_framing
                self.fail_set_framing = None
                raise exc
            self.framing_changes.append((session_id, mode))
            self._store(replace(snapshot, revision=snapshot.revision + 1, framing=mode))
        self._notify_current(session_id)

    def set_encoding(self, session_id: str, encoding: str) -> None:
        with self._lock:
            snapshot = self._require(session_id)
            if self.fail_set_encoding is not None:
                exc = self.fail_set_encoding
                self.fail_set_encoding = None
                raise exc
            self.encoding_changes.append((session_id, encoding))
            self._store(replace(snapshot, revision=snapshot.revision + 1, encoding=encoding))
        self._notify_current(session_id)

    def set_capture(self, session_id: str, enabled: bool) -> CaptureInfo | None:
        with self._lock:
            snapshot = self._require(session_id)
            if self.fail_set_capture is not None:
                exc = self.fail_set_capture
                self.fail_set_capture = None
                raise exc
            self.capture_changes.append((session_id, enabled))
            if enabled:
                info = CaptureInfo(
                    raw_path=Path(f"/tmp/egt-fake/{session_id}.bin"),
                    text_path=Path(f"/tmp/egt-fake/{session_id}.log"),
                    started_at_ns=time.time_ns(),
                )
                self._store(replace(snapshot, revision=snapshot.revision + 1, capture=info))
            else:
                info = None
                self._store(replace(snapshot, revision=snapshot.revision + 1, capture=None))
        self._notify_current(session_id)
        return info

    # ---- observation -----------------------------------------------------------------------

    def subscribe(self, listener: SessionListener) -> Unsubscribe:
        with self._lock:
            self._listeners.append(listener)

        def _unsubscribe() -> None:
            with self._lock:
                if listener in self._listeners:
                    self._listeners.remove(listener)

        return _unsubscribe

    # ---- test setup -----------------------------------------------------------

    def add_ready_session(
        self,
        session_id: str = "s1",
        *,
        state: SessionState = SessionState.OPEN,
        config: SerialConfig | None = None,
        encoding: str | None = None,
    ) -> SessionSnapshot:
        """Seed a session as if the service already opened it (no listener events)."""
        snapshot = make_snapshot(session_id, state=state, config=config, encoding=encoding)
        with self._lock:
            self._snapshots[session_id] = snapshot
            if session_id not in self._creation_order:
                self._creation_order.append(session_id)
            self._seq.setdefault(session_id, 0)
        return snapshot

    # ---- test drivers (call from any thread to simulate worker callbacks) -------------------

    def change_snapshot_unannounced(self, session_id: str, **changes) -> None:
        """Change a session's snapshot without notifying anyone.

        Models a change the service published whose event never reached the
        display: lost in the bridge's queue (see the bridge's overflow tests).
        """
        with self._lock:
            self._store(replace(self._snapshots[session_id], **changes))

    def remove_session_unannounced(self, session_id: str) -> None:
        """Remove a session without notifying anyone: its CLOSED snapshot was lost."""
        with self._lock:
            self._snapshots.pop(session_id, None)

    def emit_records(self, session_id: str, records: list[StreamRecord]) -> None:
        for listener in self._snapshot_of_listeners():
            listener.on_records(session_id, records)

    def emit_snapshot(self, snapshot: SessionSnapshot) -> None:
        with self._lock:
            if snapshot.session_id in self._snapshots:
                self._store(snapshot)
        for listener in self._snapshot_of_listeners():
            listener.on_session_changed(snapshot)

    def emit_stats(self, session_id: str, stats: SessionStatsSnapshot) -> None:
        with self._lock:
            snapshot = self._snapshots.get(session_id)
            if snapshot is not None:
                snapshot = replace(snapshot, revision=snapshot.revision + 1, stats=stats)
                self._store(snapshot)
        if snapshot is not None:
            for listener in self._snapshot_of_listeners():
                listener.on_stats(snapshot)

    def listener_count(self) -> int:
        with self._lock:
            return len(self._listeners)

    # ---- internals -----------------------------------------------------------------------------

    def _require(self, session_id: str) -> SessionSnapshot:
        snapshot = self._snapshots.get(session_id)
        if snapshot is None:
            raise SessionNotFoundError(f"unknown session: {session_id}")
        return snapshot

    def _store(self, snapshot: SessionSnapshot) -> None:
        self._snapshots[snapshot.session_id] = snapshot

    def _snapshot_of_listeners(self) -> list[SessionListener]:
        with self._lock:
            return list(self._listeners)

    def _next_seq(self, session_id: str) -> int:
        value = self._seq.get(session_id, 0) + 1
        self._seq[session_id] = value
        return value

    def _transition(self, session_id: str, state: SessionState) -> None:
        with self._lock:
            snapshot = self._snapshots.get(session_id)
            if snapshot is None:
                return
            updated = replace(snapshot, revision=snapshot.revision + 1, state=state)
            self._store(updated)
        self._notify_session(updated)

    def _fail_session(self, session_id: str, message: str) -> None:
        with self._lock:
            snapshot = self._snapshots.get(session_id)
            if snapshot is None:
                return
            error = SessionErrorInfo(
                kind=SessionErrorKind.OPEN_FAILED, message=message, at_ns=time.time_ns()
            )
            updated = replace(
                snapshot, revision=snapshot.revision + 1, state=SessionState.ERROR, error=error
            )
            self._store(updated)
        self._notify_session(updated)

    def _notify_session(self, snapshot: SessionSnapshot) -> None:
        for listener in self._snapshot_of_listeners():
            listener.on_session_changed(snapshot)

    def _notify_current(self, session_id: str) -> None:
        with self._lock:
            snapshot = self._snapshots.get(session_id)
        if snapshot is not None:
            self._notify_session(snapshot)
