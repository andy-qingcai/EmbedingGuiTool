"""Display helpers of the socket pane: formatting and the bounded log buffer.

Pure Python (standard library only): the widget uses these functions, and the
unit tests exercise them without Qt.
"""

from __future__ import annotations

from collections import deque
from datetime import datetime
from enum import Enum

from egt.tools.socket.application.dtos import NetMessage

#: Most log lines the pane keeps for re-rendering (format/timestamp switches).
MAX_MESSAGES = 5000


class DisplayFormat(str, Enum):
    """How the receive area renders a payload."""

    TEXT = "text"
    HEX = "hex"
    MIXED = "mixed"

    @property
    def label(self) -> str:
        return _LABELS[self]


_LABELS = {
    DisplayFormat.TEXT: "文本",
    DisplayFormat.HEX: "HEX",
    DisplayFormat.MIXED: "混合",
}


def format_timestamp(timestamp_ns: int) -> str:
    """``HH:MM:SS.mmm`` in local time."""
    seconds, fraction = divmod(max(int(timestamp_ns), 0), 1_000_000_000)
    moment = datetime.fromtimestamp(seconds).replace(microsecond=fraction // 1000)
    return moment.strftime("%H:%M:%S.%f")[:-3]


def format_message(
    message: NetMessage,
    display: DisplayFormat = DisplayFormat.TEXT,
    *,
    show_timestamp: bool = True,
) -> str:
    """One log line: optional timestamp, direction tag, payload in the chosen format."""
    if message.direction.value == "sys":
        body = message.text
    elif display is DisplayFormat.HEX:
        body = message.hex
    elif display is DisplayFormat.MIXED:
        body = f"{message.text}  |  {message.hex}"
    else:
        body = message.text
    prefix = f"[{format_timestamp(message.timestamp_ns)}] " if show_timestamp else ""
    return f"{prefix}{message.direction.label:<3} {body}"


class MessageBuffer:
    """Bounded log kept for re-rendering; dropping the oldest is counted, not hidden."""

    def __init__(self, max_messages: int = MAX_MESSAGES) -> None:
        if max_messages < 1:
            raise ValueError(f"max_messages must be >= 1, got {max_messages!r}")
        self._messages: deque[NetMessage] = deque(maxlen=int(max_messages))
        self._max_messages = int(max_messages)
        self._dropped = 0

    def append(self, message: NetMessage) -> None:
        if len(self._messages) == self._max_messages:
            self._dropped += 1
        self._messages.append(message)

    def clear(self) -> None:
        self._messages.clear()
        self._dropped = 0

    @property
    def messages(self) -> tuple[NetMessage, ...]:
        return tuple(self._messages)

    @property
    def dropped(self) -> int:
        """Lines evicted since the last clear (shown in the status line)."""
        return self._dropped
