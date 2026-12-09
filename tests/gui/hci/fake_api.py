"""In-memory ``HciApi`` for GUI tests - no threads of its own.

Listeners are invoked synchronously on the *caller's* thread, exactly like the
real service. The fake keeps a list of rows and applies filters to it, so the
pane's filter bar can be driven end to end without a worker.

Knobs per test: ``load_error`` / ``filter_error`` / ``snapshot_error`` /
``record_error``, and the guards mirror the real service's synchronous checks
(a non-text or empty path, an invalid filter). Recording: ``requests``,
``loads``, ``filters``, ``shutdown_calls``.
"""

from __future__ import annotations

from dataclasses import replace

from egt.tools.hci.application import messages
from egt.tools.hci.application.dtos import HciDetail, HciFilter, HciRow, HciSnapshot, HciState
from egt.tools.hci.application.facade import HciListener, Unsubscribe
from egt.tools.hci.application.ports import HciFileError

#: A fixed wall clock for assertions.
UNIX_US = 1_700_000_000_123_456


def make_row(
    index: int,
    *,
    kind: str = "command",
    direction: str = "sent",
    summary: str = "Reset（opcode 0x0c03，参数 0 字节）",
    length: int = 4,
    unix_us: int = UNIX_US,
) -> HciRow:
    return HciRow(
        index=index,
        timestamp_us=unix_us + 0x00DCDDB30F2F8000,
        unix_timestamp_us=unix_us,
        direction=direction,
        kind=kind,
        length=length,
        summary=summary,
    )


def make_snapshot(
    rows: tuple[HciRow, ...] = (),
    *,
    state: HciState = HciState.READY,
    matches: int | None = None,
    **changes: object,
) -> HciSnapshot:
    """A ready snapshot with counters derived from ``rows`` unless overridden."""
    base = HciSnapshot(
        revision=1,
        state=state,
        total=len(rows),
        matches=len(rows) if matches is None else matches,
        rows=rows,
    )
    return replace(base, **changes)


def make_detail(row: HciRow, *, hex_text: str = "01 03 0c 00") -> HciDetail:
    return HciDetail(
        row=row,
        fields=(("opcode", "0x0c03"), ("命令", "Reset"), ("标志", "0x03（发送，命令/事件）")),
        hex=hex_text,
    )


class FakeHciApi:
    """``HciService`` stand-in: the same requests and refusals, no worker."""

    def __init__(self) -> None:
        self.requests: list[str] = []
        self.loads: list[str] = []
        self.filters: list[HciFilter] = []
        self.shutdown_calls = 0
        self.load_error: Exception | None = None
        self.filter_error: Exception | None = None
        self.snapshot_error: Exception | None = None
        self.record_error: Exception | None = None
        self.details: dict[int, HciDetail] = {}
        self.all_rows: tuple[HciRow, ...] = ()
        self._snapshot = HciSnapshot(revision=0)
        self._listeners: list[HciListener] = []

    # ---- test steering ------------------------------------------------------------

    def seed_snapshot(self, snapshot: HciSnapshot, *, notify: bool = True) -> HciSnapshot:
        self._snapshot = snapshot
        if notify:
            self._publish("on_snapshot", snapshot)
        return snapshot

    def seed_rows(
        self,
        rows: tuple[HciRow, ...],
        *,
        details: dict[int, HciDetail] | None = None,
        notify: bool = True,
        **changes: object,
    ) -> HciSnapshot:
        self.all_rows = rows
        if details is not None:
            self.details = dict(details)
        return self.seed_snapshot(make_snapshot(rows, **changes), notify=notify)

    def emit_progress(self, snapshot: HciSnapshot) -> HciSnapshot:
        self._snapshot = snapshot
        self._publish("on_progress", snapshot)
        return snapshot

    def listener_count(self) -> int:
        return len(self._listeners)

    # ---- HciApi -------------------------------------------------------------------

    def load(self, path: str) -> None:
        self.requests.append("load")
        self._require_running()
        if not isinstance(path, str):
            raise HciFileError(messages.file_path_not_text(path))
        if not path.strip():
            raise HciFileError(messages.file_path_required())
        if self.load_error is not None:
            raise self.load_error
        self.loads.append(path)

    def set_filter(self, filter: HciFilter) -> None:
        self.requests.append("set_filter")
        self._require_running()
        if not isinstance(filter, HciFilter):
            raise TypeError(f"filter must be an HciFilter, got {filter!r}")
        checked = filter.validated()
        if self.filter_error is not None:
            raise self.filter_error
        self.filters.append(checked)
        rows = tuple(row for row in self.all_rows if _matches(row, checked))
        snapshot = make_snapshot(
            rows,
            state=self._snapshot.state,
            path=self._snapshot.path,
            header=self._snapshot.header,
            error=self._snapshot.error,
            truncated=self._snapshot.truncated,
            filter=checked,
            matches=len(rows),
            total=self._snapshot.total,
        )
        self.seed_snapshot(snapshot)

    def snapshot(self) -> HciSnapshot:
        if self.snapshot_error is not None:
            raise self.snapshot_error
        return self._snapshot

    def record(self, index: int) -> HciDetail | None:
        self.requests.append("record")
        if not isinstance(index, int) or isinstance(index, bool) or index < 0:
            raise ValueError(f"a record index must be a non-negative int, got {index!r}")
        if self.record_error is not None:
            raise self.record_error
        return self.details.get(index)

    def subscribe(self, listener: HciListener) -> Unsubscribe:
        self.requests.append("subscribe")
        if self.shutdown_calls:
            return lambda: None
        self._listeners.append(listener)

        def _unsubscribe() -> None:
            if listener in self._listeners:
                self._listeners.remove(listener)

        return _unsubscribe

    def shutdown(self, timeout_s: float = 3.0) -> None:
        self.requests.append("shutdown")
        self.shutdown_calls += 1
        self._listeners.clear()

    # ---- internals -----------------------------------------------------------------

    def _require_running(self) -> None:
        if self.shutdown_calls:
            raise RuntimeError(messages.service_closed())

    def _publish(self, method: str, snapshot: HciSnapshot) -> None:
        for listener in tuple(self._listeners):
            getattr(listener, method)(snapshot)


def _matches(row: HciRow, filter: HciFilter) -> bool:
    if filter.directions and row.direction not in filter.directions:
        return False
    if filter.kinds and row.kind not in filter.kinds:
        return False
    return not filter.text or filter.text.lower() in row.summary.lower()
