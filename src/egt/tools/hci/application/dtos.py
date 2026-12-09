"""Data transfer objects of the HCI-log application layer (immutable read models).

The domain hands over a :class:`~egt.tools.hci.domain.btsnoop.BtsnoopLog`; what
crosses to the display is only what it shows: a snapshot with counters, the
rows of the current filter (at most :data:`MAX_ROWS` of them) and a detail for
the selected row. The raw file bytes and the record table never cross.
"""

from __future__ import annotations

from dataclasses import dataclass, field
from enum import Enum

from egt.tools.hci.application import messages
from egt.tools.hci.domain.btsnoop import BtsnoopHeader
from egt.tools.hci.domain.hci import Direction, PacketKind

__all__ = [
    "MAX_ROWS",
    "BtsnoopHeader",
    "HciDetail",
    "HciFilter",
    "HciRow",
    "HciSnapshot",
    "HciState",
]

#: Rows the display gets per snapshot; more matches are counted, not sent.
MAX_ROWS = 5000
#: Longest search text a filter may carry.
MAX_FILTER_TEXT = 200

_KINDS = frozenset(kind.value for kind in PacketKind)
_DIRECTIONS = frozenset(direction.value for direction in Direction)


@dataclass(frozen=True, slots=True)
class HciFilter:
    """Which records the user wants to see.

    An empty member means "no restriction"; several members are OR-ed inside
    one and AND-ed between them. ``text`` is matched case-insensitively against
    the decoded summary (which carries packet names, opcodes and addresses).
    """

    kinds: frozenset[str] = frozenset()
    directions: frozenset[str] = frozenset()
    text: str = ""

    @property
    def is_empty(self) -> bool:
        return not self.kinds and not self.directions and not self.text

    def validated(self) -> HciFilter:
        """The same filter, trimmed and checked; raises ``ValueError`` with a sentence."""
        if not isinstance(self.text, str):
            raise ValueError(messages.filter_not_text(self.text))
        text = self.text.strip()
        if len(text) > MAX_FILTER_TEXT:
            raise ValueError(messages.filter_text_too_long(len(text), MAX_FILTER_TEXT))
        for kind in self.kinds:
            if kind not in _KINDS:
                raise ValueError(messages.filter_kind_unknown(kind))
        for direction in self.directions:
            if direction not in _DIRECTIONS:
                raise ValueError(messages.filter_direction_unknown(direction))
        return HciFilter(
            kinds=frozenset(self.kinds),
            directions=frozenset(self.directions),
            text=text,
        )


class HciState(str, Enum):
    """Where the tool is in reading the log."""

    IDLE = "idle"
    LOADING = "loading"
    READY = "ready"
    ERROR = "error"


@dataclass(frozen=True, slots=True)
class HciRow:
    """One table row: what the display needs to draw it and to ask for more."""

    #: Index into the parsed log (0-based), stable for the current log.
    index: int
    #: Microseconds since year 0, as the file stores it.
    timestamp_us: int
    unix_timestamp_us: int
    #: ``"sent"`` or ``"received"`` (see :class:`~egt.tools.hci.domain.hci.Direction`).
    direction: str
    #: ``"command"``, ``"event"``, ``"acl"``, ``"sco"``, ``"iso"`` or ``"unknown"``.
    kind: str
    length: int
    summary: str


@dataclass(frozen=True, slots=True)
class HciDetail:
    """The selected record: its row, the decoded fields and the raw bytes."""

    row: HciRow
    fields: tuple[tuple[str, str], ...]
    hex: str


@dataclass(frozen=True, slots=True)
class HciSnapshot:
    """Immutable state of the tool at a moment in time."""

    revision: int
    state: HciState = HciState.IDLE
    path: str | None = None
    file_size: int = 0
    header: BtsnoopHeader | None = None
    #: Records parsed (all of them unless the parse stopped on a damaged record).
    total: int = 0
    commands: int = 0
    events: int = 0
    acl: int = 0
    sco: int = 0
    iso: int = 0
    unknown: int = 0
    #: Highest cumulative controller drop count the log reports.
    drops: int = 0
    #: Unix microseconds of the first and last record; ``None`` without records.
    first_timestamp_us: int | None = None
    last_timestamp_us: int | None = None
    #: Last failure. Kept while a truncated log still has rows to show.
    error: str | None = None
    #: The parse stopped before the end of the file (``error`` says why).
    truncated: bool = False
    filter: HciFilter = field(default_factory=HciFilter)
    #: Records matching the filter (all of them, not only the rows sent).
    matches: int = 0
    #: The first rows of the current filter, at most :data:`MAX_ROWS`.
    rows: tuple[HciRow, ...] = ()
    #: More records match than ``rows`` holds.
    rows_truncated: bool = False
    #: The worker is filtering: ``rows`` still belongs to the previous filter.
    querying: bool = False
    #: Progress of a running load (records parsed, bytes consumed).
    progress_records: int = 0
    progress_bytes: int = 0
    #: A file is being read right now.
    loading: bool = False
