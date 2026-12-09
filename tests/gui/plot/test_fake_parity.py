"""``FakePlotApi`` against the real chain: the same request gets the same answer.

The panes are tested against ``FakePlotApi``. A fake looser than the service
lets view code pass its tests along a path the service refuses; a stricter one
hides a path the service allows. So every request of ``PlotApi`` is sent to
both - the fake, and ``PlotService`` over the production adapters
(``SerialFacadeSource`` on a fake of the serial facade, ``FileSource`` on a
temporary file) - in each state a pane can find the service in, and the two
answers are compared: the exception class, the shape of the return value, and
the source-level state a request leaves behind. Those are what a pane branches
on. What arrives asynchronously - the rows themselves, a load's outcome - is
the service's own tests' business.

Nothing here opens or enumerates a real port: the serial facade is a fake.
"""

from __future__ import annotations

import inspect
import threading
from collections.abc import Callable
from dataclasses import dataclass, field
from pathlib import Path
from types import SimpleNamespace
from typing import Any

import pytest

from egt.tools.plot.application.dtos import PlotSnapshot, RowBatch, SourceKind, SourcePort
from egt.tools.plot.application.facade import READ_CHUNK_ROWS, PlotApi
from egt.tools.plot.application.service import PlotService
from egt.tools.plot.domain.parsing import ParseKind
from egt.tools.plot.domain.spec import ParserSpec
from egt.tools.plot.infrastructure.file_source import FileSource
from egt.tools.plot.infrastructure.serial_source import SerialFacadeSource
from egt.tools.serial.application.dtos import PortInfo
from egt.tools.serial.domain.config import SerialConfig
from tests.gui.plot.fake_api import FakePlotApi, parse_lines, serial_info
from tests.support.fake_serial_api import FakeSerialApi, make_record

pytestmark = pytest.mark.gui

BENCH = "sess-bench"  # an open session the plot may attach to
OWNED_ENDPOINT = "sim://mine"
NEW_ENDPOINT = "sim://new"
LINE = b"T=25.3,H=61.2,N=0\n"
CSV = "T,H,N\n25.3,61.2,0\n26.0,60.5,1\n25.8,60.9,2\n"


class _Ear:
    """A listener that only listens (events arrive on the worker thread)."""

    def on_rows(self, batch: RowBatch) -> None:
        pass

    def on_snapshot(self, snapshot: PlotSnapshot) -> None:
        pass

    def on_stats(self, snapshot: PlotSnapshot) -> None:
        pass


@dataclass
class _Files:
    csv: Path
    missing: Path


# ---- the two stacks, behind the same operations ---------------------------------------


class _Real:
    """The production chain: the service over its adapters, on a fake facade and a temp file."""

    def __init__(self, *, with_serial: bool, max_rows: int = 200_000) -> None:
        self.has_serial = with_serial
        self.serial = FakeSerialApi() if with_serial else None
        self.service = PlotService(
            serial_source=SerialFacadeSource(self.serial) if self.serial is not None else None,
            file_source=FileSource(),
            max_rows=max_rows,
        )
        self.stopped = False
        self._closed_elsewhere = 0  # closes this test asked for itself: not the service's

    @property
    def api(self) -> PlotService:
        return self.service

    def prepare(self) -> None:
        if self.serial is not None:
            self.serial.add_session(BENCH, config=SerialConfig(endpoint="sim://bench"))
            self.serial.ports = [PortInfo("COM3", "usb serial")]
            self.serial.busy = {"COM3"}

    def settle(self) -> None:
        """Wait until the worker handled everything posted so far."""
        if self.stopped:
            return
        done = threading.Event()
        self.service._runtime.post(done.set)  # queued last, so it runs last
        assert done.wait(3.0), "the plot worker did not get through its queue"

    def push_lines(self, source_id: str, count: int) -> None:
        assert self.serial is not None
        self.serial.emit_records(
            source_id,
            [
                make_record(
                    session_id=source_id, seq=number + 1, data=LINE, timestamp_ns=1_000 + number
                )
                for number in range(count)
            ],
        )

    def model_rows(self, count: int) -> None:
        pass  # the real service parsed them itself

    def close_elsewhere(self, source_id: str) -> None:
        assert self.serial is not None
        self._closed_elsewhere += 1
        self.serial.close_session(source_id)

    def stop(self) -> None:
        self.service.shutdown()
        self.stopped = True

    @property
    def closed(self) -> int:
        if self.serial is None:
            return 0
        return len(self.serial.close_calls) - self._closed_elsewhere


class _Fake:
    """``FakePlotApi`` behind the same operations."""

    def __init__(self, *, with_serial: bool, max_rows: int = 200_000) -> None:
        self.has_serial = with_serial
        self.api = FakePlotApi(with_serial=with_serial, max_rows=max_rows)
        self.stopped = False

    def prepare(self) -> None:
        if self.has_serial:
            self.api.sources.append(serial_info(BENCH, "sim://bench"))
            self.api.ports = [SourcePort("COM3", "usb serial")]
            self.api.busy = {"COM3"}

    def settle(self) -> None:
        if self.api.loading:
            self.api.finish_loading()  # a load's outcome itself is not compared

    # One parsed ``LINE`` (and one line of ``CSV``): the series the real
    # service names T, H and N. ``push_values`` takes columns, so rows are
    # pushed by name: ``[(25.3, 61.2, 0.0)] * n`` would be n columns, 3 rows.
    ROW = {"T": 25.3, "H": 61.2, "N": 0.0}

    def push_lines(self, source_id: str, count: int) -> None:
        self.api.push_rows([self.ROW] * count)

    def model_rows(self, count: int) -> None:
        """Stand in for the rows the real service parsed out of a file."""
        self.api.push_rows([self.ROW] * count)

    def close_elsewhere(self, source_id: str) -> None:
        self.api.lose_source()

    def stop(self) -> None:
        self.api.shutdown()
        self.stopped = True

    @property
    def closed(self) -> int:
        return len(self.api.closed)


_Stack = _Real | _Fake


# ---- the states a pane can find the service in -----------------------------------------


def _attached(stack: _Stack) -> None:
    stack.api.attach_serial(BENCH)
    stack.settle()
    stack.push_lines(BENCH, 3)
    stack.settle()


def _state_nothing(stack: _Stack, files: _Files) -> None:
    pass


def _state_attached(stack: _Stack, files: _Files) -> None:
    if stack.has_serial:
        _attached(stack)


def _state_owned(stack: _Stack, files: _Files) -> None:
    if stack.has_serial:  # without a serial service nothing can be opened: "nothing" it is
        source_id = stack.api.open_serial(OWNED_ENDPOINT)
        stack.settle()
        stack.push_lines(source_id, 3)
        stack.settle()


def _state_file(stack: _Stack, files: _Files) -> None:
    stack.api.load_file(str(files.csv))
    stack.settle()
    stack.model_rows(3)


def _state_closed_elsewhere(stack: _Stack, files: _Files) -> None:
    if stack.has_serial:
        _attached(stack)
        stack.close_elsewhere(BENCH)
        stack.settle()


def _state_shut_down(stack: _Stack, files: _Files) -> None:
    if stack.has_serial:
        _attached(stack)
    stack.stop()


STATES: dict[str, Callable[[_Stack, _Files], None]] = {
    "nothing": _state_nothing,
    "attached": _state_attached,
    "owned": _state_owned,
    "file": _state_file,
    "closed_elsewhere": _state_closed_elsewhere,
    "shut_down": _state_shut_down,
}

# ---- the requests ------------------------------------------------------------------------

_Env = SimpleNamespace
_Request = Callable[[Any, _Env], object]

_READ_ONLY: tuple[tuple[str, _Request], ...] = (
    ("read_rows", lambda api, env: api.read_rows(0, 10)),
    ("read_rows_backwards", lambda api, env: api.read_rows(5, 2)),
    ("read_rows_negative", lambda api, env: api.read_rows(-4, 2)),
    ("read_rows_beyond", lambda api, env: api.read_rows(10_000, 10_050)),
    ("list_serial_ports", lambda api, env: api.list_serial_ports()),
    ("is_endpoint_busy", lambda api, env: api.is_endpoint_busy("COM3")),
    ("is_endpoint_free", lambda api, env: api.is_endpoint_busy("COM9")),
    ("subscribe", lambda api, env: api.subscribe(env.ear)),
)


def _re_attach_current(api: Any, env: _Env) -> object:
    """Attach to the session already read - the tool's own one in the "owned" state."""
    source = api.snapshot().source
    if source is None or source.kind is not SourceKind.SERIAL:
        return None
    return api.attach_serial(source.source_id)


#: In order; each one changes the state the next ones run in (``shutdown`` last).
_CHANGING: tuple[tuple[str, _Request], ...] = (
    ("re_attach_the_current_session", _re_attach_current),  # first: in "owned" it is the own one
    ("attach_known", lambda api, env: api.attach_serial(env.session)),
    ("attach_unknown", lambda api, env: api.attach_serial("no-such-session")),
    ("attach_blank", lambda api, env: api.attach_serial("")),
    ("attach_not_a_str", lambda api, env: api.attach_serial(7)),
    ("open_new", lambda api, env: api.open_serial(env.endpoint)),
    ("open_blank", lambda api, env: api.open_serial("   ")),
    ("open_not_a_str", lambda api, env: api.open_serial(None)),
    ("open_bad_baudrate", lambda api, env: api.open_serial(env.endpoint, baudrate=0)),
    ("open_device_port_held_by_another_session", lambda api, env: api.open_serial("COM3")),
    ("load_file", lambda api, env: api.load_file(env.csv)),
    ("load_missing_file", lambda api, env: api.load_file(env.missing)),
    ("load_blank", lambda api, env: api.load_file("  ")),
    ("load_not_a_str", lambda api, env: api.load_file(None)),
    ("load_unknown_encoding", lambda api, env: api.load_file(env.csv, encoding="no-such-codec")),
    ("set_parser_default", lambda api, env: api.set_parser(ParserSpec())),
    ("set_parser_regex", lambda api, env: api.set_parser(_REGEX)),
    ("set_parser_binary", lambda api, env: api.set_parser(_FRAMES)),
    ("set_parser_bad_regex", lambda api, env: api.set_parser(_BAD_REGEX)),
    ("set_parser_not_a_spec", lambda api, env: api.set_parser("auto")),
    ("clear", lambda api, env: api.clear()),
    ("detach", lambda api, env: api.detach()),
    ("shutdown", lambda api, env: api.shutdown()),
)


_REGEX = ParserSpec(kind=ParseKind.REGEX, pattern=r"T=(?P<T>\d+\.\d)")
_FRAMES = ParserSpec.binary(
    frame_header_hex="AA 55", frame_length=13, field_format="BB8sB", field_names="len seq xor"
)
_BAD_REGEX = ParserSpec(kind=ParseKind.REGEX, pattern="(")


def _shape(value: object) -> str:
    """What a caller can tell without looking at the content."""
    if value is None:
        return "None"
    if isinstance(value, bool):
        return f"bool={value}"
    if isinstance(value, RowBatch):
        return f"rows[{len(value.timestamps)}]"
    if isinstance(value, list):
        return f"list[{len(value)}]"
    if callable(value):
        return "callable"
    return type(value).__name__


def _answer(request: _Request, api: Any, env: _Env) -> str:
    """The synchronous answer to a request: its exception class, or its shape."""
    try:
        value = request(api, env)
    except Exception as exc:  # noqa: BLE001 - the class is the answer
        return type(exc).__name__
    return _shape(value)


def _state_shape(snapshot: PlotSnapshot, *, with_error: bool = True) -> str:
    """The source-level state the panes branch on."""
    source = snapshot.source
    alive = "-" if source is None else source.is_open
    kind = "none" if source is None else source.kind.value
    failed = f" failed={snapshot.error is not None}" if with_error else ""
    return (
        f"source={kind} alive={alive} owned={snapshot.owned} loading={snapshot.loading}"
        f"{failed} sessions={len(snapshot.sources)}"
    )


def _settled_shape(snapshot: PlotSnapshot) -> str:
    """The state shape plus how much was read: in a settled state both must agree on it."""
    return (
        f"{_state_shape(snapshot)} rows={snapshot.rows} series={len(snapshot.series)}"
        f" undrawn={snapshot.undrawn_values} dropped={snapshot.parse.dropped_chunks}"
    )


def _after(stack: _Stack) -> str:
    """The state a request left behind.

    Whether the source failed is left out: a load's outcome is asynchronous,
    and the fake has no file system to learn it from.
    """
    return f"{_state_shape(stack.api.snapshot(), with_error=False)} closed={stack.closed}"


@dataclass
class _Mismatches:
    found: list[str] = field(default_factory=list)

    def note(self, where: str, service: str, stand_in: str) -> None:
        if service != stand_in:
            self.found.append(f"{where}: service={service!r} fake={stand_in!r}")

    def request(self, where: str, request: _Request, env: _Env, real: _Stack, fake: _Stack) -> None:
        self.note(where, _answer(request, real.api, env), _answer(request, fake.api, env))


# ---- the comparison ----------------------------------------------------------------------


@pytest.mark.parametrize("with_serial", [True, False], ids=["with_serial_service", "file_only"])
@pytest.mark.parametrize("state", list(STATES))
def test_the_fake_answers_like_the_service(state: str, with_serial: bool, tmp_path: Path) -> None:
    csv = tmp_path / "trace.csv"
    csv.write_text(CSV, encoding="utf-8")
    files = _Files(csv=csv, missing=tmp_path / "missing.csv")
    real = _Real(with_serial=with_serial)
    fake = _Fake(with_serial=with_serial)
    try:
        for stack in (real, fake):
            stack.prepare()
            STATES[state](stack, files)
            stack.settle()
        found = _Mismatches()
        found.note(
            "state", _settled_shape(real.api.snapshot()), _settled_shape(fake.api.snapshot())
        )
        env = _Env(
            session=BENCH,
            csv=str(csv),
            missing=str(files.missing),
            endpoint=NEW_ENDPOINT,
            ear=_Ear(),
        )
        for name, request in _READ_ONLY:
            found.request(name, request, env, real, fake)
        for name, request in _CHANGING:
            found.request(name, request, env, real, fake)
            if name == "shutdown":
                real.stopped = fake.stopped = True  # nothing is queued any more
            for stack in (real, fake):
                stack.settle()
            found.note(f"after {name}", _after(real), _after(fake))
        assert not found.found, "\n".join(found.found)
    finally:
        real.service.shutdown()


MANY_ROWS = 25_000  # more than one read_rows chunk, more than a small store retains


def _filled(stack: _Stack, path: Path) -> None:
    stack.prepare()
    stack.api.load_file(str(path))
    stack.settle()
    stack.model_rows(MANY_ROWS)


def _expected_rows(snapshot: PlotSnapshot, start: int, end: int) -> int | None:
    """The runtime's rule: clipped to the retained rows first, to the chunk limit second.

    The other way round a range that starts before the first retained row
    would come back short - which is what the fake used to answer.
    """
    first = snapshot.rows - snapshot.retained
    start, end = max(start, first), min(end, snapshot.rows)
    return None if end <= start else min(end, start + READ_CHUNK_ROWS) - start


def _assert_like_the_runtime(stack: _Stack, ranges: tuple[tuple[int, int], ...]) -> None:
    for start, end in ranges:
        snapshot = stack.api.snapshot()
        batch = stack.api.read_rows(start, end)
        expected = _expected_rows(snapshot, start, end)
        shape = "None" if expected is None else f"rows[{expected}]"
        assert _shape(batch) == shape, (start, end, shape, _shape(batch))
        if batch is not None:
            assert batch.start_index == max(start, snapshot.rows - snapshot.retained)


def _both_filled(tmp_path: Path, max_rows: int) -> tuple[_Real, _Fake, Path]:
    path = tmp_path / "many.csv"
    path.write_text("T,H,N\n" + "25.3,61.2,0\n" * MANY_ROWS, encoding="utf-8")
    real, fake = _stacks_of(max_rows=max_rows)
    for stack in (real, fake):
        _filled(stack, path)
    return real, fake, path


def _stacks_of(max_rows: int) -> tuple[_Real, _Fake]:
    return _Real(with_serial=False, max_rows=max_rows), _Fake(with_serial=False, max_rows=max_rows)


def test_read_rows_answers_like_the_runtime_up_to_the_chunk_limit(tmp_path: Path) -> None:
    """At most ``READ_CHUNK_ROWS`` per call, from the start that was asked for.

    The panes rebuild their copy with it after an overflow: a fake that handed
    over other chunks would let that loop pass its tests while asking the
    runtime for something else.
    """
    real, fake, _path = _both_filled(tmp_path, max_rows=200_000)
    ranges = (
        (0, 10**9),
        (7, 40),
        (MANY_ROWS - 10, MANY_ROWS + 10),
        (10**9, 10**9),
        (9_990, 30_000),  # crosses the chunk limit
    )
    try:
        assert real.api.snapshot().rows == fake.api.snapshot().rows == MANY_ROWS
        for stack in (real, fake):
            _assert_like_the_runtime(stack, ranges)
        for start, end in ranges:  # and the two agree with each other
            service, stand_in = real.api.read_rows(start, end), fake.api.read_rows(start, end)
            assert _shape(service) == _shape(stand_in), (start, end)
            if service is not None:
                assert stand_in is not None
                assert service.start_index == stand_in.start_index
                assert service.series == stand_in.series
                assert list(service.values[0][:50]) == list(stand_in.values[0][:50])
    finally:
        real.service.shutdown()


def test_read_rows_on_an_evicted_store_clips_to_the_retained_rows_first(tmp_path: Path) -> None:
    """A range that starts before the first retained row starts at that row."""
    real, fake, _path = _both_filled(tmp_path, max_rows=1000)
    rows = real.api.snapshot().rows
    ranges = ((0, 10**9), (rows - 1500, rows - 900), (rows - 500, rows + 10), (0, 10))
    try:
        for stack in (real, fake):
            snapshot = stack.api.snapshot()
            assert 0 < snapshot.retained <= 1000
            _assert_like_the_runtime(stack, ranges)
        whole = real.api.read_rows(0, 10**9)
        assert whole is not None and len(whole.timestamps) == real.api.snapshot().retained
        assert whole.start_index == rows - real.api.snapshot().retained
    finally:
        real.service.shutdown()


def test_a_subscription_after_shutdown_registers_nothing_in_the_fake_either() -> None:
    # The service returns a no-op there (its worker is gone). The answer has
    # the same shape either way, so the parity table above cannot see it.
    fake = FakePlotApi()
    fake.shutdown()
    fake.subscribe(_Ear())
    assert fake.listener_count() == 0
    fake = FakePlotApi()
    fake.open_serial("COM3")
    fake.shutdown()
    assert fake.closed == ["s1"]  # the session it opened is closed exactly once
    fake.shutdown()  # idempotent
    with pytest.raises(RuntimeError):
        fake.detach()  # a request, refused like the service refuses it
    assert fake.closed == ["s1"]  # and never twice


def test_the_fakes_line_reader_skips_sent_and_tool_lines_of_a_capture_log_like_the_pipeline() -> (
    None
):
    log = (
        "[2026-12-09 01:39:46.023] SYS 落盘已开始\n"
        "[2026-12-09 01:39:46.123] TX ping\n"
        "[2026-12-09 01:39:46.223] RX T=1\n"
    )
    assert parse_lines(ParserSpec(), log) == [{"T": 1.0}]


def test_the_fake_offers_every_request_of_the_protocol_with_the_same_parameters() -> None:
    """A request added to the facade without the fake, or with other parameters, is caught here."""
    requests = [
        name
        for name, member in inspect.getmembers(PlotApi, inspect.isfunction)
        if not name.startswith("_")
    ]
    assert {
        "attach_serial",
        "open_serial",
        "load_file",
        "detach",
        "set_parser",
        "clear",
        "snapshot",
        "read_rows",
        "list_serial_ports",
        "is_endpoint_busy",
        "subscribe",
        "shutdown",
    } == set(requests)
    for name in requests:
        protocol = inspect.signature(getattr(PlotApi, name))
        for implementation in (PlotService, FakePlotApi):
            signature = inspect.signature(getattr(implementation, name))
            assert list(signature.parameters) == list(protocol.parameters), (
                f"{implementation.__name__}.{name}: {signature} vs {protocol}"
            )
            assert [p.default for p in signature.parameters.values()] == [
                p.default for p in protocol.parameters.values()
            ], f"{implementation.__name__}.{name}: defaults differ"
    assert isinstance(FakePlotApi(), PlotApi)
