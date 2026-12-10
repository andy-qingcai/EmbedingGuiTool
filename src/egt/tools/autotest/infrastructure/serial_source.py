"""Serial-tool adapter for the automation context.

This is the only module of the context that knows the serial tool. It opens
sessions through the serial service (which owns every port and its capture),
sends bytes, and forwards RX records plus tool notices as automation events.
TX records are dropped: the runtime logs the bytes it sent itself, and
forwarding them again would duplicate the transcript.
"""

from __future__ import annotations

from collections.abc import Sequence

from egt.shared.sources import SourceError, SourcePort
from egt.tools.autotest.application.dtos import SerialDirection, SourceChoice
from egt.tools.autotest.application.ports import (
    SerialAutomationPort,
    SerialEvent,
    SerialEventListener,
    Unsubscribe,
)
from egt.tools.serial.application.dtos import SessionSnapshot
from egt.tools.serial.application.facade import SerialToolApi
from egt.tools.serial.application.ports import CaptureError, PortScanError
from egt.tools.serial.domain.config import SerialConfig
from egt.tools.serial.domain.errors import ConfigError, PortInUseError
from egt.tools.serial.domain.session import SessionState
from egt.tools.serial.domain.stream import Direction, RecordKind, StreamRecord

_ALIVE_STATES = frozenset({SessionState.OPENING, SessionState.OPEN})


class _RecordBridge:
    """``SessionListener`` that turns records into automation events."""

    def __init__(self, listener: SerialEventListener) -> None:
        self._listener = listener

    def on_records(self, session_id: str, records: Sequence[StreamRecord]) -> None:
        for record in records:
            if record.kind is RecordKind.NOTICE:
                text = record.text.encode("utf-8", errors="replace")
                self._listener.on_serial_event(
                    SerialEvent(session_id, SerialDirection.SYS, text, record.timestamp_ns)
                )
            elif record.direction is Direction.RX and record.data:
                self._listener.on_serial_event(
                    SerialEvent(session_id, SerialDirection.RX, record.data, record.timestamp_ns)
                )

    def on_session_changed(self, snapshot: SessionSnapshot) -> None:
        # A dead source fails the next send; the pane refreshes its list.
        pass

    def on_stats(self, snapshot: SessionSnapshot) -> None:
        pass


class SerialAutomationSource(SerialAutomationPort):
    """``SerialAutomationPort`` over the serial tool's published facade."""

    def __init__(self, serial_api: SerialToolApi, *, tool_name: str = "产测自动化") -> None:
        self._api = serial_api
        self._tool_name = tool_name

    def sessions(self) -> list[SourceChoice]:
        return [
            SourceChoice(
                session_id=snapshot.session_id,
                label=snapshot.display_name,
                is_open=snapshot.state is SessionState.OPEN,
            )
            for snapshot in self._api.sessions()
            if snapshot.state in _ALIVE_STATES
        ]

    def list_ports(self) -> list[SourcePort]:
        try:
            ports = self._api.list_ports()
        except PortScanError as exc:
            raise SourceError(f"串口枚举失败：{exc}") from exc
        return [SourcePort(device=port.device, description=port.description) for port in ports]

    def is_endpoint_busy(self, endpoint: str) -> bool:
        return self._api.is_endpoint_busy(endpoint)

    def open(self, endpoint: str, *, baudrate: int = 115200, label: str | None = None) -> str:
        try:
            config = SerialConfig(endpoint=endpoint, baudrate=baudrate, label=label)
            return self._api.open_session(config, capture=True)
        except ConfigError as exc:
            raise SourceError(f"串口参数无效：{exc}") from exc
        except PortInUseError as exc:
            raise SourceError(f"串口 {endpoint} 已被另一个会话占用") from exc
        except CaptureError as exc:
            raise SourceError(f"串口 {endpoint} 的落盘文件建不出来：{exc}") from exc

    def close(self, session_id: str) -> None:
        self._api.close_session(session_id)

    def send(self, session_id: str, payload: bytes) -> int:
        return self._api.send(session_id, payload)

    def subscribe(self, listener: SerialEventListener) -> Unsubscribe:
        return self._api.subscribe(_RecordBridge(listener))
