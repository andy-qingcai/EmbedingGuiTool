"""A stand-in for the facade the serial tool publishes (``SerialToolApi``).

A tool that reads serial sessions through that facade (today: the plot tool's
``SerialFacadeSource``) is tested against this instead of a real
``SerialSessionService``. Nothing is opened or enumerated: ``open_session`` only
registers a session, and a test plays the service by calling the listener
callbacks that in production arrive on the session worker threads.
"""

from __future__ import annotations

from dataclasses import replace

from egt.tools.serial.application.dtos import PortInfo, SessionSnapshot
from egt.tools.serial.application.facade import SessionListener
from egt.tools.serial.domain.config import SerialConfig
from egt.tools.serial.domain.errors import PortInUseError, SessionNotFoundError
from egt.tools.serial.domain.session import SessionState, SessionStatsSnapshot
from egt.tools.serial.domain.stream import Direction, FramingMode, RecordKind, StreamRecord

DEFAULT_ENDPOINT = "/dev/cu.usbserial-1420"
DEFAULT_SESSION_ID = "sess-1"

#: Sessions in these states still hold their port (the service keeps them until closed).
_HOLDING_STATES = frozenset(
    {SessionState.OPENING, SessionState.OPEN, SessionState.CLOSING, SessionState.ERROR}
)


def make_snapshot(**overrides: object) -> SessionSnapshot:
    """An open session snapshot; every field can be overridden."""
    base = SessionSnapshot(
        session_id=DEFAULT_SESSION_ID,
        revision=1,
        config=SerialConfig(endpoint=DEFAULT_ENDPOINT),
        state=SessionState.OPEN,
        framing=FramingMode.CHUNK,
        encoding="utf-8",
        stats=SessionStatsSnapshot(),
    )
    return replace(base, **overrides)  # type: ignore[arg-type]


def make_record(
    *,
    seq: int = 1,
    session_id: str = DEFAULT_SESSION_ID,
    direction: Direction = Direction.RX,
    kind: RecordKind = RecordKind.DATA,
    data: bytes = b"12.5 3\n",
    timestamp_ns: int = 1_000,
) -> StreamRecord:
    """One inbound data record as a session's worker hands it to its listeners."""
    return StreamRecord(
        seq=seq,
        session_id=session_id,
        direction=direction,
        timestamp_ns=timestamp_ns,
        kind=kind,
        data=data,
        text="",
    )


class FakeSerialApi:
    """The slice of ``SerialToolApi`` a consumer may use, plus emit helpers."""

    def __init__(self) -> None:
        self.snapshots: list[SessionSnapshot] = []
        self.ports: list[PortInfo] = []
        self.busy: set[str] = set()
        self.open_calls: list[SerialConfig] = []
        self.open_capture: list[bool] = []  # the ``capture`` flag of each call
        self.close_calls: list[str] = []
        self.open_error: Exception | None = None
        self.capture_error: Exception | None = None  # raised when capture is requested
        self.scan_error: Exception | None = None
        self._listeners: list[SessionListener] = []
        self._next_id = 0

    # ---- the SerialToolApi surface a consumer may use --------------------------

    def sessions(self) -> list[SessionSnapshot]:
        return list(self.snapshots)

    def list_ports(self) -> list[PortInfo]:
        if self.scan_error is not None:
            raise self.scan_error
        return list(self.ports)

    def open_session(self, config: SerialConfig, *, capture: bool = False) -> str:
        self.open_calls.append(config)
        self.open_capture.append(capture)
        if self.open_error is not None:
            raise self.open_error
        if capture and self.capture_error is not None:
            raise self.capture_error  # as the service does: no session is created
        if not config.is_virtual and (
            config.endpoint in self.busy
            or any(
                snapshot.config.endpoint_key == config.endpoint_key
                and snapshot.state in _HOLDING_STATES
                for snapshot in self.snapshots
            )
        ):
            raise PortInUseError(f"端点 {config.endpoint} 已被另一个会话占用")  # one owner per port
        self._next_id += 1
        snapshot = self.add_session(f"sess-{self._next_id}", config=config)
        self.emit_session_changed(snapshot)
        return snapshot.session_id

    def close_session(self, session_id: str) -> None:
        self.close_calls.append(session_id)
        for index, snapshot in enumerate(self.snapshots):
            if snapshot.session_id == session_id:
                closed = replace(snapshot, state=SessionState.CLOSED)
                self.snapshots[index] = closed
                self.emit_session_changed(closed)
                return
        raise SessionNotFoundError(session_id)

    def is_endpoint_busy(self, endpoint: str) -> bool:
        return endpoint in self.busy

    def subscribe(self, listener: SessionListener):
        self._listeners.append(listener)

        def unsubscribe() -> None:
            if listener in self._listeners:
                self._listeners.remove(listener)

        return unsubscribe

    # ---- test-side steering ------------------------------------------------------

    def add_session(
        self,
        session_id: str,
        *,
        config: SerialConfig | None = None,
        state: SessionState = SessionState.OPEN,
        encoding: str = "utf-8",
        framing: FramingMode = FramingMode.LINE,
    ) -> SessionSnapshot:
        """Register a session the way the service holds one, without announcing it.

        Framing defaults to the serial tool's default (whole lines).
        """
        snapshot = make_snapshot(
            session_id=session_id,
            config=config if config is not None else SerialConfig(endpoint=DEFAULT_ENDPOINT),
            state=state,
            encoding=encoding,
            framing=framing,
        )
        self.snapshots.append(snapshot)
        return snapshot

    def emit_records(self, session_id: str, records: list[StreamRecord]) -> None:
        for listener in list(self._listeners):
            listener.on_records(session_id, records)

    def emit_session_changed(self, snapshot: SessionSnapshot) -> None:
        for listener in list(self._listeners):
            listener.on_session_changed(snapshot)

    def emit_stats(self, snapshot: SessionSnapshot) -> None:
        for listener in list(self._listeners):
            listener.on_stats(snapshot)
