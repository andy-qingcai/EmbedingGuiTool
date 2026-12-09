"""In-memory ``FirmwareApi`` for GUI tests - no worker thread of its own.

Listeners are invoked synchronously on the caller's thread, exactly like the
real service: calling ``emit`` from a ``threading.Thread`` exercises the same
cross-thread path the bridge must survive. ``load_elf`` / ``load_map`` only
record the request; a test decides what snapshot arrives and when.

The fake mirrors the real service's synchronous guards: an empty or non-text
path is refused with ``FirmwareRequestError`` before anything is recorded, a
request after ``shutdown`` raises ``RuntimeError``, and a shut-down service's
``subscribe`` returns a no-op.
"""

from __future__ import annotations

from dataclasses import replace

from egt.tools.firmware.application import messages
from egt.tools.firmware.application.dtos import FirmwareSnapshot
from egt.tools.firmware.application.facade import FirmwareListener, Unsubscribe
from egt.tools.firmware.application.ports import FirmwareRequestError
from egt.tools.firmware.domain.diff import FirmwareDiff, compare_elf
from egt.tools.firmware.domain.elf import parse_elf
from egt.tools.firmware.domain.report import ElfReport, MapReport
from tests.unit.firmware.elf_fixture import BUILD_ID, build_elf

_DIFF_BASELINE_SYMBOLS = [
    ("", 0, 0, 0, 0, 0),
    ("main", 0x1000, 0x18, 1, 2, 1),
    ("helper", 0x1018, 0x08, 0, 2, 1),
    ("counter", 0x2000, 0x04, 1, 1, 2),
    ("external", 0, 0, 1, 2, 0),
]
_DIFF_CURRENT_SYMBOLS = [
    ("", 0, 0, 0, 0, 0),
    ("main", 0x1000, 0x20, 1, 2, 1),
    ("helper", 0x1018, 0x04, 0, 2, 1),
    ("new_func", 0x1020, 0x10, 1, 2, 1),
    ("external", 0, 0, 1, 2, 0),
]


def elf_report(path: str = "/tmp/fw.elf") -> ElfReport:
    return parse_elf(build_elf(), path=path)


def elf_snapshot(path: str = "/tmp/fw.elf", **changes: object) -> FirmwareSnapshot:
    snapshot = FirmwareSnapshot(
        revision=1,
        source_path=path,
        source_kind="elf",
        elf=elf_report(path),
    )
    return replace(snapshot, **changes)  # type: ignore[arg-type]


def map_snapshot(
    path: str = "/tmp/fw.map", report: MapReport | None = None, **changes: object
) -> FirmwareSnapshot:
    if report is None:
        from egt.tools.firmware.domain.map import parse_map
        from tests.unit.firmware.map_fixture import MAP_TEXT

        report = parse_map(MAP_TEXT, path=path)
    snapshot = FirmwareSnapshot(
        revision=1,
        source_path=path,
        source_kind="map",
        map=report,
    )
    return replace(snapshot, **changes)  # type: ignore[arg-type]


def elf_diff(path: str = "/tmp/fw.elf", baseline_path: str = "/tmp/old.elf") -> FirmwareDiff:
    """A diff with a grown/shrunk/added/removed symbol and a grown .text."""
    baseline = parse_elf(
        build_elf(symbols=_DIFF_BASELINE_SYMBOLS, text_size=0x10), path=baseline_path
    )
    current = parse_elf(
        build_elf(symbols=_DIFF_CURRENT_SYMBOLS, text_size=0x30), path=path
    )
    return compare_elf(baseline, current)


def elf_diff_snapshot(
    path: str = "/tmp/fw.elf", baseline_path: str = "/tmp/old.elf", **changes: object
) -> FirmwareSnapshot:
    diff = elf_diff(path, baseline_path)
    snapshot = FirmwareSnapshot(
        revision=2,
        source_path=path,
        source_kind="elf",
        elf=parse_elf(build_elf(symbols=_DIFF_CURRENT_SYMBOLS, text_size=0x30), path=path),
        baseline_path=baseline_path,
        baseline_kind="elf",
        baseline_elf=parse_elf(
            build_elf(symbols=_DIFF_BASELINE_SYMBOLS, text_size=0x10), path=baseline_path
        ),
        diff=diff,
    )
    return replace(snapshot, **changes)  # type: ignore[arg-type]


class FakeFirmwareApi:
    """``FirmwareApi`` stand-in with recording and a manual event pump."""

    def __init__(self, snapshot: FirmwareSnapshot | None = None) -> None:
        self._snapshot = snapshot or FirmwareSnapshot()
        self._listeners: list[FirmwareListener] = []
        self.loaded: list[tuple[str, str]] = []
        self.compared: list[str] = []
        self.clear_baseline_calls = 0
        self.load_error: Exception | None = None
        self.compare_error: Exception | None = None
        self.shutdown_called = False
        self.shutdown_args: list[float] = []

    # ---- requests ------------------------------------------------------------------
    def load_elf(self, path: str) -> None:
        self._record("elf", path, messages.path_required())

    def load_map(self, path: str) -> None:
        self._record("map", path, messages.path_required())

    def compare(self, path: str) -> None:
        if self.shutdown_called:
            raise RuntimeError(messages.service_closed())
        if not isinstance(path, str):
            raise FirmwareRequestError(messages.path_not_text(path))
        if not path.strip():
            raise FirmwareRequestError(messages.baseline_path_required())
        if self._snapshot.elf is None and self._snapshot.map is None:
            raise FirmwareRequestError(messages.baseline_needs_current())
        self.compared.append(path)
        if self.compare_error is not None:
            raise self.compare_error

    def clear_baseline(self) -> None:
        if self.shutdown_called:
            raise RuntimeError(messages.service_closed())
        self.clear_baseline_calls += 1

    def _record(self, kind: str, path: str, empty_message: str) -> None:
        if self.shutdown_called:
            raise RuntimeError(messages.service_closed())
        if not isinstance(path, str):
            raise FirmwareRequestError(messages.path_not_text(path))
        if not path.strip():
            raise FirmwareRequestError(empty_message)
        self.loaded.append((kind, path))
        if self.load_error is not None:
            raise self.load_error

    # ---- observation ---------------------------------------------------------------
    def snapshot(self) -> FirmwareSnapshot:
        return self._snapshot

    def subscribe(self, listener: FirmwareListener) -> Unsubscribe:
        if not callable(getattr(listener, "on_snapshot", None)):
            raise TypeError("listener must provide on_snapshot(snapshot)")
        if self.shutdown_called:
            return lambda: None
        self._listeners.append(listener)

        def unsubscribe() -> None:
            if listener in self._listeners:
                self._listeners.remove(listener)

        return unsubscribe

    def shutdown(self, timeout_s: float = 3.0) -> None:
        self.shutdown_called = True
        self.shutdown_args.append(timeout_s)
        self._listeners.clear()

    # ---- test controls -------------------------------------------------------------
    def emit(self, snapshot: FirmwareSnapshot) -> None:
        self._snapshot = snapshot
        for listener in tuple(self._listeners):
            listener.on_snapshot(snapshot)

    def listener_count(self) -> int:
        return len(self._listeners)

    @property
    def listeners(self) -> tuple[FirmwareListener, ...]:
        return tuple(self._listeners)


__all__ = [
    "BUILD_ID",
    "FakeFirmwareApi",
    "elf_diff",
    "elf_diff_snapshot",
    "elf_report",
    "elf_snapshot",
    "map_snapshot",
]
