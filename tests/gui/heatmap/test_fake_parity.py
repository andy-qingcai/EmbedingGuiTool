"""``FakeHeatmapApi`` against the real chain: the same request gets the same answer.

The pane is tested against ``FakeHeatmapApi``. A fake looser than the service
lets view code pass its tests along a path the service refuses; a stricter one
hides a path the service allows. So every request of ``HeatmapApi`` is sent to
both - the fake, and ``HeatmapService`` over the production adapters
(``SerialFacadeSource`` on a fake of the serial facade, ``FileSource`` on a
temporary file) - in each state a pane can find the service in, and the two
answers are compared: the exception class, the shape of the return value, and
the source-level state a request leaves behind. Those are what a pane branches
on. What arrives asynchronously - the frames themselves, a load's outcome - is
compared where it is deterministic (the frames of pushed bytes), and is
otherwise the service's own tests' business.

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

from egt.tools.heatmap.application.dtos import (
    FrameData,
    FrameNotice,
    HeatmapSnapshot,
    SourceKind,
    SourcePort,
)
from egt.tools.heatmap.application.facade import HeatmapApi
from egt.tools.heatmap.application.service import HeatmapService
from egt.tools.heatmap.domain.frame_store import MAX_FRAMES
from egt.tools.heatmap.domain.spec import FrameSpec
from egt.tools.heatmap.infrastructure.file_source import FileSource
from egt.tools.heatmap.infrastructure.serial_source import SerialFacadeSource
from egt.tools.serial.application.dtos import PortInfo
from egt.tools.serial.domain.config import SerialConfig
from tests.gui.heatmap.fake_api import FRAME64, QUAD, SPEC_QUAD, FakeHeatmapApi, serial_info
from tests.support.fake_serial_api import FakeSerialApi, make_record

pytestmark = pytest.mark.gui

BENCH = "sess-bench"  # an open session the heatmap may attach to
OWNED_ENDPOINT = "sim://mine"
NEW_ENDPOINT = "sim://new"
_T0 = 1_700_000_000_000_000_000


class _Ear:
    """A listener that only listens (events arrive on the worker thread)."""

    def on_frames(self, notice: FrameNotice) -> None:
        pass

    def on_snapshot(self, snapshot: HeatmapSnapshot) -> None:
        pass

    def on_stats(self, snapshot: HeatmapSnapshot) -> None:
        pass


@dataclass
class _Files:
    binary: Path
    missing: Path


# ---- the two stacks, behind the same operations ---------------------------------------


class _Real:
    """The production chain: the service over its adapters, on a fake facade and a temp file."""

    def __init__(self, *, with_serial: bool, max_frames: int = MAX_FRAMES) -> None:
        self.has_serial = with_serial
        self.serial = FakeSerialApi() if with_serial else None
        self.service = HeatmapService(
            serial_source=SerialFacadeSource(self.serial) if self.serial is not None else None,
            file_source=FileSource(),
            max_frames=max_frames,
        )
        self.stopped = False
        self._closed_elsewhere = 0  # closes this test asked for itself: not the service's

    @property
    def api(self) -> HeatmapService:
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
        self.service._runtime.post(done.set)  # noqa: SLF001 - queued last, so it runs last
        assert done.wait(3.0), "the heatmap worker did not get through its queue"

    def set_spec(self, spec: FrameSpec) -> None:
        self.api.set_spec(spec)
        self.settle()

    def push_frames(self, source_id: str, count: int) -> None:
        assert self.serial is not None
        self.serial.emit_records(
            source_id,
            [
                make_record(
                    session_id=source_id, seq=number + 1, data=QUAD, timestamp_ns=_T0 + number
                )
                for number in range(count)
            ],
        )
        self.settle()

    def close_elsewhere(self, source_id: str) -> None:
        assert self.serial is not None
        self._closed_elsewhere += 1
        self.serial.close_session(source_id)
        self.settle()

    def stop(self) -> None:
        self.service.shutdown()
        self.stopped = True

    @property
    def closed(self) -> int:
        if self.serial is None:
            return 0
        return len(self.serial.close_calls) - self._closed_elsewhere


class _Fake:
    """``FakeHeatmapApi`` behind the same operations."""

    def __init__(
        self,
        *,
        with_serial: bool,
        max_frames: int = MAX_FRAMES,
        file_contents: dict[str, bytes] | None = None,
    ) -> None:
        self.has_serial = with_serial
        self.api = FakeHeatmapApi(
            with_serial=with_serial, max_frames=max_frames, file_contents=file_contents
        )
        self.stopped = False

    def prepare(self) -> None:
        if self.has_serial:
            self.api.sources.append(serial_info(BENCH, "sim://bench"))
            self.api.ports = [SourcePort("COM3", "usb serial")]
            self.api.busy = {"COM3"}

    def settle(self) -> None:
        if self.api.loading:
            self.api.finish_loading()  # a load's outcome itself is not compared

    def set_spec(self, spec: FrameSpec) -> None:
        self.api.set_spec(spec)

    def push_frames(self, source_id: str, count: int) -> None:
        for number in range(count):
            self.api.feed(QUAD, timestamp_ns=_T0 + number)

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


def _current_source(api: Any) -> str | None:
    source = api.snapshot().source
    return None if source is None else source.source_id


def _quads(stack: _Stack, count: int) -> None:
    """Read the current source by 2 x 2 uint8 frames and push ``count`` of them."""
    source_id = _current_source(stack.api)
    assert source_id is not None
    stack.set_spec(SPEC_QUAD)
    stack.push_frames(source_id, count)


def _state_nothing(stack: _Stack, files: _Files) -> None:
    pass


def _state_attached(stack: _Stack, files: _Files) -> None:
    if stack.has_serial:
        stack.api.attach_serial(BENCH)
        stack.settle()
        _quads(stack, 3)


def _state_owned(stack: _Stack, files: _Files) -> None:
    if stack.has_serial:  # without a serial service nothing can be opened: "nothing" it is
        stack.api.open_serial(OWNED_ENDPOINT)
        stack.settle()
        _quads(stack, 3)


def _state_file(stack: _Stack, files: _Files) -> None:
    stack.api.load_file(str(files.binary))
    stack.settle()


def _state_closed_elsewhere(stack: _Stack, files: _Files) -> None:
    if stack.has_serial:
        stack.api.attach_serial(BENCH)
        stack.settle()
        _quads(stack, 3)
        stack.close_elsewhere(BENCH)


def _state_shut_down(stack: _Stack, files: _Files) -> None:
    if stack.has_serial:
        stack.api.attach_serial(BENCH)
        stack.settle()
        _quads(stack, 3)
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
    ("read_frame_first", lambda api, env: api.read_frame(0)),
    ("read_frame_fourth", lambda api, env: api.read_frame(3)),
    ("read_frame_negative", lambda api, env: api.read_frame(-4)),
    ("read_frame_float", lambda api, env: api.read_frame(1.5)),
    ("read_frame_bool", lambda api, env: api.read_frame(True)),
    ("read_frame_far", lambda api, env: api.read_frame(10**6)),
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
    ("re_attach_the_current_session", _re_attach_current),
    ("attach_known", lambda api, env: api.attach_serial(env.session)),
    ("attach_unknown", lambda api, env: api.attach_serial("no-such-session")),
    ("attach_blank", lambda api, env: api.attach_serial("")),
    ("attach_not_a_str", lambda api, env: api.attach_serial(7)),
    ("open_new", lambda api, env: api.open_serial(env.endpoint)),
    ("open_a_device_port", lambda api, env: api.open_serial("COM9")),
    ("open_the_same_device_port_again", lambda api, env: api.open_serial("COM9")),
    ("open_blank", lambda api, env: api.open_serial("   ")),
    ("open_not_a_str", lambda api, env: api.open_serial(None)),
    ("open_bad_baudrate", lambda api, env: api.open_serial(env.endpoint, baudrate=0)),
    ("open_device_port_held_by_another_session", lambda api, env: api.open_serial("COM3")),
    ("load_file", lambda api, env: api.load_file(env.binary)),
    ("load_missing_file", lambda api, env: api.load_file(env.missing)),
    ("load_blank", lambda api, env: api.load_file("  ")),
    ("load_not_a_str", lambda api, env: api.load_file(None)),
    ("set_spec_default", lambda api, env: api.set_spec(FrameSpec())),
    ("set_spec_quads", lambda api, env: api.set_spec(SPEC_QUAD)),
    ("set_spec_unusable", lambda api, env: api.set_spec(FrameSpec(rows=0, cols=2))),
    ("set_spec_not_a_spec", lambda api, env: api.set_spec("auto")),
    ("clear", lambda api, env: api.clear()),
    ("detach", lambda api, env: api.detach()),
    ("shutdown", lambda api, env: api.shutdown()),
)


def _shape(value: object) -> str:
    """What a caller can tell without looking at the content."""
    if value is None:
        return "None"
    if isinstance(value, bool):
        return f"bool={value}"
    if isinstance(value, FrameData):
        return f"frame[{len(value.cells)} {value.rows}x{value.cols} gap={value.after_gap}]"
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


def _state_shape(snapshot: HeatmapSnapshot, *, with_error: bool = True) -> str:
    """The source-level state the pane branches on."""
    source = snapshot.source
    alive = "-" if source is None else source.is_open
    kind = "none" if source is None else source.kind.value
    failed = f" failed={snapshot.error is not None}" if with_error else ""
    return (
        f"source={kind} alive={alive} owned={snapshot.owned} loading={snapshot.loading}"
        f"{failed} sessions={len(snapshot.sources)} default_spec={snapshot.spec == FrameSpec()}"
    )


def _settled_shape(snapshot: HeatmapSnapshot) -> str:
    """The state shape plus what was read: in a settled state both must agree on it."""
    return (
        f"{_state_shape(snapshot)} total={snapshot.total} retained={snapshot.retained}"
        f" first={snapshot.first_index} dropped={snapshot.dropped_frames}"
        f" gaps={snapshot.gaps} skipped={snapshot.skipped_bytes}"
        f" chunks={snapshot.dropped_chunks}"
    )


def _counters_shape(snapshot: HeatmapSnapshot) -> str:
    """What the counters say: a request's effect on the stream, not just on the source."""
    return (
        f"total={snapshot.total} retained={snapshot.retained}"
        f" first={snapshot.first_index} dropped={snapshot.dropped_frames}"
        f" gaps={snapshot.gaps} skipped={snapshot.skipped_bytes}"
        f" chunks={snapshot.dropped_chunks}"
    )


def _after(stack: _Stack) -> str:
    """The state a request left behind.

    Whether the source failed is left out: a load's outcome is asynchronous,
    and the fake has no file system to learn it from.
    """
    snapshot = stack.api.snapshot()
    return (
        f"{_state_shape(snapshot, with_error=False)}"
        f" {_counters_shape(snapshot)} closed={stack.closed}"
    )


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
    binary = tmp_path / "frames.bin"
    binary.write_bytes(FRAME64 * 3)
    files = _Files(binary=binary, missing=tmp_path / "missing.bin")
    real = _Real(with_serial=with_serial)
    fake = _Fake(with_serial=with_serial, file_contents={str(binary): FRAME64 * 3})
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
            binary=str(binary),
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


def _filled(max_frames: int) -> tuple[_Real, _Fake]:
    """Both stacks reading a session by 2 x 2 frames, five of them pushed."""
    real, fake = (
        _Real(with_serial=True, max_frames=max_frames),
        _Fake(with_serial=True, max_frames=max_frames),
    )
    for stack in (real, fake):
        stack.prepare()
        _state_attached(stack, _Files(binary=Path("unused"), missing=Path("unused")))
    return real, fake


def _same_frame(service: FrameData | None, stand_in: FrameData | None) -> bool:
    if service is None or stand_in is None:
        return service is stand_in
    return (
        service.index == stand_in.index
        and service.timestamp_ns == stand_in.timestamp_ns
        and (service.rows, service.cols) == (stand_in.rows, stand_in.cols)
        and service.cells == stand_in.cells
        and (service.minimum, service.maximum) == (stand_in.minimum, stand_in.maximum)
        and service.after_gap == stand_in.after_gap
    )


def test_read_frame_hands_over_the_same_frames_the_service_decodes() -> None:
    """The pane draws what ``read_frame`` returns: the fake's must be the service's."""
    real, fake = _filled(max_frames=MAX_FRAMES)
    try:
        assert real.api.snapshot().total == fake.api.snapshot().total == 3
        for index in range(4):  # the three frames, and one that never arrived
            assert _same_frame(real.api.read_frame(index), fake.api.read_frame(index)), index
        first = fake.api.read_frame(0)
        assert first is not None
        assert list(first.cells) == [1.0, 2.0, 3.0, 4.0] and (first.rows, first.cols) == (2, 2)
        assert (first.minimum, first.maximum) == (1.0, 4.0)
        assert first.timestamp_ns == _T0  # dated by the chunk its first byte came with
        for bad in (-4, 1.5, True, "1", None):
            for api in (real.api, fake.api):
                with pytest.raises(ValueError):
                    api.read_frame(bad)  # type: ignore[arg-type]
    finally:
        real.service.shutdown()


def test_an_evicted_frame_is_gone_in_the_fake_as_in_the_service() -> None:
    """The pane clamps its playback to what is held: both must hold the same frames."""
    real, fake = _filled(max_frames=2)
    try:
        for stack in (real, fake):
            snapshot = stack.api.snapshot()
            assert (snapshot.total, snapshot.retained, snapshot.first_index) == (3, 2, 1)
            assert stack.api.read_frame(0) is None
        for index in (1, 2):
            assert _same_frame(real.api.read_frame(index), fake.api.read_frame(index)), index
    finally:
        real.service.shutdown()


def test_a_frame_behind_a_hole_says_so_in_both() -> None:
    """A hole in the stream is one hole, and the frame behind it carries the flag.

    The worker drops what does not fit its ingest queue while it is busy; the
    fake is told about the drop itself.
    """
    real, fake = _filled(max_frames=MAX_FRAMES)
    try:
        parked, release = threading.Event(), threading.Event()
        real.service._runtime.post(lambda: (parked.set(), release.wait(5.0)))  # noqa: SLF001
        assert parked.wait(1.0)
        assert real.serial is not None
        # Record by record, as the serial adapter delivers: 300 into a 256-chunk queue.
        real.serial.emit_records(
            BENCH,
            [
                make_record(session_id=BENCH, seq=100 + n, data=QUAD, timestamp_ns=_T0 + 100 + n)
                for n in range(300)
            ],
        )
        release.set()
        real.settle()  # the worker took the queue in: there is room again
        real.push_frames(BENCH, 1)  # the frame behind the hole
        for number in range(256):
            fake.api.feed(QUAD, timestamp_ns=_T0 + 100 + number)
        fake.api.feed(QUAD, timestamp_ns=_T0, gap=True)  # the timestamp ``push_frames`` uses
        service, stand_in = real.api.snapshot(), fake.api.snapshot()
        assert (service.gaps, stand_in.gaps) == (1, 1)
        assert service.dropped_chunks == 44  # 300 into a 256-chunk queue, dropped record by record
        assert stand_in.dropped_chunks >= 1  # the fake is told about a drop, not about a queue
        assert service.total == stand_in.total == 3 + 256 + 1
        assert _same_frame(real.api.read_frame(3 + 255), fake.api.read_frame(3 + 255))
        behind = real.api.read_frame(service.total - 1)
        assert behind is not None and behind.after_gap is True
        assert _same_frame(behind, fake.api.read_frame(stand_in.total - 1))
    finally:
        real.service.shutdown()


def test_a_subscription_after_shutdown_registers_nothing_in_the_fake_either() -> None:
    # The service returns a no-op there (its worker is gone). The answer has
    # the same shape either way, so the parity table above cannot see it.
    fake = FakeHeatmapApi()
    fake.shutdown()
    fake.subscribe(_Ear())
    assert fake.listener_count() == 0
    fake = FakeHeatmapApi()
    fake.open_serial("COM3")
    fake.shutdown()
    assert fake.closed == ["s1"]  # the session it opened is closed exactly once
    fake.shutdown()  # idempotent
    with pytest.raises(RuntimeError):
        fake.detach()  # a request, refused like the service refuses it
    assert fake.closed == ["s1"]  # and never twice


def test_the_fake_offers_every_request_of_the_protocol_with_the_same_parameters() -> None:
    """A request added to the facade without the fake, or with other parameters, is caught here."""
    requests = [
        name
        for name, member in inspect.getmembers(HeatmapApi, inspect.isfunction)
        if not name.startswith("_")
    ]
    assert {
        "attach_serial",
        "open_serial",
        "load_file",
        "detach",
        "set_spec",
        "clear",
        "snapshot",
        "read_frame",
        "list_serial_ports",
        "is_endpoint_busy",
        "subscribe",
        "shutdown",
    } == set(requests)
    for name in requests:
        protocol = inspect.signature(getattr(HeatmapApi, name))
        for implementation in (HeatmapService, FakeHeatmapApi):
            signature = inspect.signature(getattr(implementation, name))
            assert list(signature.parameters) == list(protocol.parameters), (
                f"{implementation.__name__}.{name}: {signature} vs {protocol}"
            )
            assert [p.default for p in signature.parameters.values()] == [
                p.default for p in protocol.parameters.values()
            ], f"{implementation.__name__}.{name}: defaults differ"
    assert isinstance(FakeHeatmapApi(), HeatmapApi)
