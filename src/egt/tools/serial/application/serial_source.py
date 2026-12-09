"""Serial ingestion adapter: a ready-made byte source over the serial tool's facade.

This is the serial context's **published consumer kit**. A tool that wants to
read serial sessions does not write its own adapter (and must not touch
pyserial): it builds :class:`SerialFacadeSource` over the ``SerialToolApi`` the
composition root injects, and reads through the shared
:class:`~egt.shared.sources.ports.SerialSourcePort`. The serial tool keeps
ownership of every port, its capture-to-disk and its session lifecycle.

The adapter moves bytes and nothing else: it forwards RX data records as
:class:`~egt.shared.sources.model.RawChunk` (TX, tool notices and empty records
are filtered out) and maps the facade's ``SessionSnapshot`` to
:class:`~egt.shared.sources.model.SourceInfo`. What a frame or a line is stays
the consuming tool's business.
"""

from __future__ import annotations

import threading
from collections.abc import Callable, Sequence

from egt.shared.sources import messages
from egt.shared.sources.model import RawChunk, SourceInfo, SourceKind, SourcePort
from egt.shared.sources.ports import RawSourceListener, SourceError, Unsubscribe
from egt.tools.serial.application.dtos import SessionErrorKind, SessionSnapshot
from egt.tools.serial.application.facade import SerialToolApi
from egt.tools.serial.application.ports import CaptureError, PortScanError
from egt.tools.serial.domain.config import SerialConfig
from egt.tools.serial.domain.errors import ConfigError, PortInUseError, SessionNotFoundError
from egt.tools.serial.domain.session import SessionState
from egt.tools.serial.domain.stream import Direction, FramingMode, RecordKind, StreamRecord

#: Sessions in these states are alive: they deliver bytes now, or are about to.
#: ERROR / CLOSING / CLOSED sessions are not offered to consumers.
_ALIVE_STATES = frozenset({SessionState.OPENING, SessionState.OPEN})


def _to_source_info(snapshot: SessionSnapshot) -> SourceInfo:
    """Pure mapping from a session snapshot to the shared ``SourceInfo``.

    Safe to call from any thread: the snapshot is immutable and the mapping
    touches nothing but its fields. ``encoding`` and ``line_framed`` are hints
    for text consumers; byte consumers ignore them.
    """
    error: str | None = None
    if snapshot.error is not None:
        if snapshot.error.kind is SessionErrorKind.OPEN_FAILED:
            error = messages.serial_open_failed(snapshot.config.endpoint, snapshot.error.message)
        else:
            error = messages.source_failed(snapshot.display_name, snapshot.error.message)
    return SourceInfo(
        source_id=snapshot.session_id,
        kind=SourceKind.SERIAL,
        display_name=snapshot.display_name,
        is_open=snapshot.state in _ALIVE_STATES,
        encoding=snapshot.encoding,
        error=error,
        line_framed=snapshot.framing is FramingMode.LINE,
    )


class SerialFacadeSource:
    """``SerialSourcePort`` over the serial tool's ``SerialToolApi``.

    Nothing is opened by this object itself: ``open`` asks the serial service
    (which owns every port) to open a session, and virtual endpoints go
    through it like any device name. ``tool_name`` only names the tool in the
    one message that explains a refused capture ("绘图打开的会话…").
    """

    def __init__(self, serial_api: SerialToolApi, *, tool_name: str = "本工具") -> None:
        self._api = serial_api
        self._tool_name = tool_name

    def sessions(self) -> list[SourceInfo]:
        """The alive sessions (OPENING / OPEN), in the service's creation order."""
        return [
            _to_source_info(snapshot)
            for snapshot in self._api.sessions()
            if snapshot.state in _ALIVE_STATES
        ]

    def list_ports(self) -> list[SourcePort]:
        """The service's port enumeration, narrowed to device + description."""
        try:
            ports = self._api.list_ports()
        except PortScanError as exc:
            raise SourceError(messages.port_scan_failed(str(exc))) from exc
        return [SourcePort(device=port.device, description=port.description) for port in ports]

    def is_endpoint_busy(self, endpoint: str) -> bool:
        return self._api.is_endpoint_busy(endpoint)

    def open(self, endpoint: str, *, baudrate: int = 115200, label: str | None = None) -> str:
        """Ask the serial service to open ``endpoint``, recording it like any session.

        The session is the serial tool's in every respect, capture included:
        what the consumer reads is on disk even if its pane is closed a moment
        later.
        """
        # SerialConfig would turn a non-string into a device *named* like it
        # (``None`` -> ``"None"``): refuse it here, before the service is asked.
        if not isinstance(endpoint, str):
            shown = str(endpoint)[:80]
            raise SourceError(messages.serial_endpoint_invalid(shown, "地址必须是文本"))
        try:
            config = SerialConfig(endpoint=endpoint, baudrate=baudrate, label=label)
        except ConfigError as exc:
            raise SourceError(messages.serial_endpoint_invalid(endpoint, str(exc))) from exc
        try:
            return self._api.open_session(config, capture=True)
        except PortInUseError as exc:
            raise SourceError(messages.serial_port_busy(endpoint)) from exc
        except CaptureError as exc:
            # The service created no session: nothing is left to close.
            raise SourceError(
                messages.serial_capture_unavailable(endpoint, str(exc), tool_name=self._tool_name)
            ) from exc

    def close(self, source_id: str) -> None:
        try:
            self._api.close_session(source_id)
        except SessionNotFoundError:
            pass  # already gone: closing it again changes nothing

    def subscribe(self, listener: RawSourceListener) -> Unsubscribe:
        adapter = _FacadeListener(listener)
        stop = self._api.subscribe(adapter)

        def unsubscribe() -> None:
            stop()
            adapter.unsubscribe()  # drops callbacks already in flight

        return unsubscribe


class _FacadeListener:
    """One consumer subscription, seen as a serial-tool ``SessionListener``.

    Every callback runs on one of the serial tool's session worker threads,
    synchronously inside that session's pipeline: it must do nothing but build
    the chunk list and hand it over - no I/O, no parsing, and no lock held
    while the consumer's listener runs (a listener that re-enters the adapter,
    from any thread, cannot deadlock). Unsubscribing closes the race against a
    callback that has already passed the active check: that one delivery may
    still complete, nothing after it.
    """

    def __init__(self, listener: RawSourceListener) -> None:
        self._listener = listener
        self._lock = threading.Lock()
        self._active = True

    def unsubscribe(self) -> None:
        with self._lock:
            self._active = False

    def _deliver(self, action: Callable[[RawSourceListener], None]) -> None:
        with self._lock:
            if not self._active:
                return
        action(self._listener)

    def on_records(self, session_id: str, records: Sequence[StreamRecord]) -> None:
        """Forward the session's inbound data records as one ``RawChunk`` batch.

        Sent bytes (TX), tool notices and empty records never reach the
        consumer; an unknown session id is forwarded as-is (the application
        layer filters by source).
        """

        def deliver(listener: RawSourceListener) -> None:
            chunks = [
                RawChunk(source_id=session_id, timestamp_ns=record.timestamp_ns, data=record.data)
                for record in records
                if record.direction is Direction.RX
                and record.kind is not RecordKind.NOTICE
                and record.data
            ]
            if chunks:
                listener.on_chunks(chunks)

        self._deliver(deliver)

    def on_session_changed(self, snapshot: SessionSnapshot) -> None:
        """Forward every session, in every state - the application layer decides."""

        def deliver(listener: RawSourceListener) -> None:
            listener.on_source_changed(_to_source_info(snapshot))

        self._deliver(deliver)

    def on_stats(self, snapshot: SessionSnapshot) -> None:
        """Rate counters are of no use to a byte consumer: ignored."""
