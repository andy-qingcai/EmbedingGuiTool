"""HeatmapService tests: synchronous validation, ownership, delegation, shutdown.

The service is exercised through its facade surface with the fake sources; the
worker thread runs for real and every wait polls (``RecordingListener`` /
``wait_until``), bounded at 3 s.
"""

from __future__ import annotations

import logging
import struct
import threading

import pytest

from egt.tools.heatmap.application.facade import SERVICE_KEY
from egt.tools.heatmap.application.messages import (
    file_path_not_text,
    file_path_required,
    file_source_unavailable,
    serial_endpoint_not_text,
    serial_endpoint_required,
    serial_label_not_text,
    serial_source_unavailable,
    source_not_found,
)
from egt.tools.heatmap.application.ports import SourceError
from egt.tools.heatmap.application.service import HeatmapService
from egt.tools.heatmap.domain.errors import FrameSpecError, SourceNotFoundError
from egt.tools.heatmap.domain.spec import FrameSpec

from .fakes import FakeFileSource, FakeSerialSource, RecordingListener, wait_until

#: Two rows, two columns, one byte each; the frame is header + 4 values.
SPEC = FrameSpec(header_hex="AA 55", rows=2, cols=2, cell_format="B")
#: The same boundaries, the values read as two uint16.
SPEC_U16 = FrameSpec(header_hex="AA 55", rows=2, cols=1, cell_format="H")
#: An unusable spec: the frame cannot hold its values.
SPEC_BAD = FrameSpec(header_hex="AA 55", rows=2, cols=2, frame_length=3)

_SERVICES: list[HeatmapService] = []


@pytest.fixture(autouse=True)
def _shutdown_services_after_each_test() -> None:
    yield
    while _SERVICES:
        _SERVICES.pop().shutdown(2.0)


def frame(*values: int) -> bytes:
    """One frame of :data:`SPEC`."""
    return b"\xaa\x55" + bytes(values).ljust(4, b"\x00")


def plain(*values: int) -> bytes:
    """One 4-byte headerless frame (``FrameSpec(rows=2, cols=2, cell_format="B")``)."""
    return bytes(values).ljust(4, b"\x00")


def make_service(
    *,
    serial: bool = True,
    file: bool = True,
    files: dict[str, bytes] | None = None,
    **options: object,
) -> tuple[HeatmapService, FakeSerialSource | None, FakeFileSource | None, RecordingListener]:
    serial_source = FakeSerialSource() if serial else None
    file_source = FakeFileSource(files) if file else None
    service = HeatmapService(
        serial_source=serial_source,
        file_source=file_source,
        **options,  # type: ignore[arg-type]
    )
    listener = RecordingListener()
    service.subscribe(listener)
    _SERVICES.append(service)
    return service, serial_source, file_source, listener


def wait_snapshot(service: HeatmapService, predicate, timeout_s: float = 2.0):
    wait_until(lambda: predicate(service.snapshot()), timeout_s)
    return service.snapshot()


def set_plain_spec(service: HeatmapService) -> None:
    """Post the headerless spec and wait until the worker split by it."""
    plain_spec = FrameSpec(rows=2, cols=2, cell_format="B")
    service.set_spec(plain_spec)
    wait_snapshot(service, lambda s: s.spec == plain_spec)


# ---- construction ---------------------------------------------------------------------


class TestConstruction:
    def test_without_any_source_it_is_refused(self) -> None:
        with pytest.raises(ValueError):
            HeatmapService()

    def test_serial_only_and_file_only_are_both_fine(self) -> None:
        service, serial, _files, _listener = make_service(serial=True)
        assert service is not None and serial is not None
        file_only, _s, _f, _l = make_service(serial=False)
        assert file_only.list_serial_ports() == []

    def test_construction_subscribes_and_refreshes_the_serial_session_list(self) -> None:
        serial = FakeSerialSource()
        serial.add_session("sess-1", display_name="/dev/cu.one")
        service = HeatmapService(serial_source=serial, file_source=FakeFileSource({}))
        _SERVICES.append(service)
        listener = RecordingListener()
        service.subscribe(listener)
        snapshot = wait_snapshot(
            service, lambda s: any(item.source_id == "sess-1" for item in s.sources)
        )
        assert snapshot.sources[0].display_name == "/dev/cu.one"
        assert len(serial._listeners) == 1  # the runtime is subscribed, exactly once

    def test_the_service_key_is_published_for_the_composition_root(self) -> None:
        assert SERVICE_KEY == "egt.heatmap.api"


# ---- synchronous validation ------------------------------------------------------------


class TestValidation:
    def test_attach_rejects_non_strings_and_unknown_ids(self) -> None:
        service, _serial, _files, _listener = make_service()
        before = service.snapshot()
        for bad in ("", None, 42, "no-such-id"):
            with pytest.raises(SourceNotFoundError) as excinfo:
                service.attach_serial(bad)  # type: ignore[arg-type]
            assert excinfo.value.args[0] == source_not_found(bad)
        assert service.snapshot() == before  # state untouched

    def test_attach_without_a_serial_source_raises_the_same_error(self) -> None:
        service, _serial, _files, _listener = make_service(serial=False)
        with pytest.raises(SourceNotFoundError) as excinfo:
            service.attach_serial("whatever")
        assert excinfo.value.args[0] == source_not_found("whatever")

    def test_open_serial_rejects_malformed_endpoints_and_a_missing_backend(self) -> None:
        service, _serial, _files, _listener = make_service()
        with pytest.raises(SourceError):
            service.open_serial("")
        with pytest.raises(SourceError):
            service.open_serial(None)  # type: ignore[arg-type]
        serial_less, _s, _f, _l = make_service(serial=False)
        with pytest.raises(SourceError):
            serial_less.open_serial("/dev/cu.x")

    def test_open_errors_of_the_source_propagate(self) -> None:
        service, serial, _files, _listener = make_service()
        assert serial is not None
        serial.open_error = OSError("device vanished")
        with pytest.raises(OSError):
            service.open_serial("/dev/cu.fakeA")
        serial.open_error = SourceError("被占用")
        with pytest.raises(SourceError):
            service.open_serial("/dev/cu.fakeA")

    def test_load_file_rejects_bad_paths_and_a_missing_backend(self) -> None:
        service, _serial, _files, _listener = make_service()
        with pytest.raises(SourceError):
            service.load_file("")
        with pytest.raises(SourceError):
            service.load_file(None)  # type: ignore[arg-type]
        serial_only, _s, _f, _l = make_service(serial=True, file=False)
        with pytest.raises(SourceError):
            serial_only.load_file("/data/x.log")

    def test_set_spec_rejects_an_unusable_spec_and_keeps_the_frames(self) -> None:
        service, serial, _files, _listener = make_service()
        assert serial is not None
        serial.add_session("s1")
        service.attach_serial("s1")
        wait_snapshot(service, lambda s: s.source is not None and s.source.source_id == "s1")
        set_plain_spec(service)
        serial.deliver("s1", plain(1) + plain(2))
        wait_snapshot(service, lambda s: s.total == 2)
        with pytest.raises(FrameSpecError):
            service.set_spec(SPEC_BAD)
        snapshot = service.snapshot()
        assert snapshot.total == 2  # the frames are kept
        assert snapshot.spec.rows == 2 and snapshot.spec.cell_format == "B"  # spec unchanged

    def test_set_spec_accepts_a_valid_spec_and_the_frames_restart_at_zero(self) -> None:
        service, serial, _files, _listener = make_service()
        assert serial is not None
        serial.add_session("s1")
        service.attach_serial("s1")
        serial.deliver("s1", frame(1, 2, 3, 4) + frame(5, 6, 7, 8))
        service.set_spec(SPEC)  # the retained bytes are split again, from 0
        wait_snapshot(service, lambda s: s.spec == SPEC and s.total == 2)
        data = service.read_frame(0)
        assert data is not None
        assert data.index == 0 and list(data.cells) == [1.0, 2.0, 3.0, 4.0]

    def test_a_non_spec_is_a_programming_error(self) -> None:
        service, _serial, _files, _listener = make_service()
        with pytest.raises(TypeError):
            service.set_spec("8x8")  # type: ignore[arg-type]

    def test_a_blank_endpoint_and_a_blank_path_are_refused_in_chinese(self) -> None:
        service, serial, _files, _listener = make_service()
        assert serial is not None
        with pytest.raises(SourceError) as endpoint:
            service.open_serial("   ")
        with pytest.raises(SourceError) as path:
            service.load_file("  ")
        with pytest.raises(SourceError) as not_text:
            service.open_serial(None)  # type: ignore[arg-type]
        with pytest.raises(SourceError) as path_not_text:
            service.load_file(None)  # type: ignore[arg-type]
        assert str(endpoint.value) == serial_endpoint_required()
        assert str(path.value) == file_path_required()
        assert serial_endpoint_not_text(None) in str(not_text.value)
        assert file_path_not_text(None) in str(path_not_text.value)
        assert serial.opened == []  # nothing was opened on the way

    def test_without_a_serial_source_opening_says_so_in_chinese(self) -> None:
        service, _serial, _files, _listener = make_service(serial=False)
        with pytest.raises(SourceError) as raised:
            service.open_serial("COM3")
        assert str(raised.value) == serial_source_unavailable()

    def test_without_a_file_source_loading_says_so_in_chinese(self) -> None:
        service, _serial, _files, _listener = make_service(serial=True, file=False)
        with pytest.raises(SourceError) as raised:
            service.load_file("/data/x.log")
        assert str(raised.value) == file_source_unavailable()


# ---- attach / open / detach and ownership -----------------------------------------------


class TestSources:
    def test_attach_is_not_owned(self) -> None:
        service, serial, _files, _listener = make_service()
        assert serial is not None
        serial.add_session("s1")
        service.attach_serial("s1")
        snapshot = wait_snapshot(
            service, lambda s: s.source is not None and s.source.source_id == "s1"
        )
        assert snapshot.owned is False

    def test_open_serial_returns_the_id_at_once_and_detach_closes_it(self) -> None:
        service, serial, _files, _listener = make_service()
        assert serial is not None
        source_id = service.open_serial("/dev/cu.fakeA")
        assert source_id in {item.source_id for item in serial.sessions()}  # returned at once
        wait_snapshot(service, lambda s: s.owned is True and s.source is not None)
        service.detach()
        wait_snapshot(service, lambda s: s.source is None)
        assert serial.closed == [source_id]  # exactly the owned session
        assert service.read_frame(0) is None  # nothing was ever sent on that session

    def test_detach_on_an_attached_session_closes_nothing(self) -> None:
        service, serial, _files, _listener = make_service()
        assert serial is not None
        serial.add_session("s1")
        service.attach_serial("s1")
        wait_snapshot(service, lambda s: s.source is not None)
        service.detach()
        wait_snapshot(service, lambda s: s.source is None)
        assert serial.closed == []

    def test_detach_is_idempotent(self) -> None:
        service, _serial, _files, _listener = make_service()
        service.detach()
        service.detach()
        assert service.snapshot().source is None

    def test_chunks_accepted_right_after_open_survive_the_switch(self) -> None:
        """Chunks delivered before the worker handles the switch are not lost."""
        service, serial, _files, _listener = make_service()
        assert serial is not None
        source_id = service.open_serial("/dev/cu.fakeA")
        # The claim already made the id current: the session may start at once.
        set_plain_spec(service)
        serial.deliver(source_id, plain(5))
        wait_snapshot(service, lambda s: s.total == 1)
        assert service.read_frame(0) is not None

    def test_an_owned_session_is_closed_when_another_source_replaces_it(self) -> None:
        service, serial, _files, _listener = make_service(files={"/data/x.bin": plain(1) * 3})
        assert serial is not None
        source_id = service.open_serial("/dev/cu.fakeA")
        wait_snapshot(service, lambda s: s.owned is True)
        serial.add_session("s1")
        service.attach_serial("s1")  # replaces the owned session
        wait_snapshot(service, lambda s: s.source is not None and s.source.source_id == "s1")
        wait_until(lambda: serial.closed == [source_id])
        second = service.open_serial("/dev/cu.fakeB")
        wait_snapshot(service, lambda s: s.owned is True and s.source is not None)
        set_plain_spec(service)
        service.load_file("/data/x.bin")  # a file replaces an owned session as well
        wait_snapshot(service, lambda s: s.source is not None and s.source.kind.value == "file")
        wait_until(lambda: serial.closed == [source_id, second])
        assert service.snapshot().error is None  # both closes went through

    def test_clear_forgets_the_frames_and_keeps_the_source(self) -> None:
        service, serial, _files, _listener = make_service()
        assert serial is not None
        serial.add_session("s1")
        service.attach_serial("s1")
        set_plain_spec(service)
        serial.deliver("s1", plain(1) + plain(2))
        wait_snapshot(service, lambda s: s.total == 2)
        service.clear()
        snapshot = wait_snapshot(service, lambda s: s.total == 0)
        assert snapshot.source is not None and snapshot.source.source_id == "s1"


# ---- read_frame ------------------------------------------------------------------------


class TestReadFrame:
    def _service_with_frames(self) -> tuple[HeatmapService, FakeSerialSource]:
        service, serial, _files, _listener = make_service()
        assert serial is not None
        serial.add_session("s1")
        service.attach_serial("s1")
        serial.deliver("s1", frame(1, 2, 3, 4) + frame(5, 6, 255, 0))
        service.set_spec(SPEC)
        wait_snapshot(service, lambda s: s.spec == SPEC and s.total == 2)
        return service, serial

    def test_a_frame_is_decoded_with_its_own_shape_and_range(self) -> None:
        service, _serial = self._service_with_frames()
        data = service.read_frame(1)
        assert data is not None
        assert (data.rows, data.cols) == (2, 2)
        assert len(data) == 4
        assert list(data.cells) == [5.0, 6.0, 255.0, 0.0]
        assert (data.minimum, data.maximum) == (0.0, 255.0)
        assert data.index == 1 and data.after_gap is False

    def test_read_frame_answers_none_for_a_missing_index(self) -> None:
        service, _serial = self._service_with_frames()
        assert service.read_frame(99) is None
        assert service.read_frame(2) is None  # not arrived yet

    def test_read_frame_refuses_a_negative_or_non_integer_index(self) -> None:
        service, _serial = self._service_with_frames()
        for bad in (-1, -100, True, 1.5, "0", None):
            with pytest.raises(ValueError):
                service.read_frame(bad)  # type: ignore[arg-type]

    def test_a_frame_behind_a_hole_says_so(self) -> None:
        service, serial, _files, _listener = make_service(ingest_capacity=2)
        assert serial is not None
        serial.add_session("s1")
        service.attach_serial("s1")
        set_plain_spec(service)
        serial.deliver_chunks("s1", [plain(1), plain(2)])
        wait_snapshot(service, lambda s: s.total == 2)
        # Overflow the two-slot queue with the worker parked to make one hole.
        parked, release = threading.Event(), threading.Event()
        service._runtime.post(lambda: (parked.set(), release.wait(2.0)))
        assert parked.wait(1.0)
        serial.deliver_chunks("s1", [plain(3), plain(4), plain(5)])
        release.set()
        wait_snapshot(service, lambda s: s.dropped_chunks == 1)
        assert service.read_frame(2).after_gap is False  # before the hole
        serial.deliver_chunks("s1", [plain(6)])
        wait_snapshot(service, lambda s: s.total == 5)
        data = service.read_frame(4)  # the first frame behind the hole
        assert data is not None and data.after_gap is True

    def test_after_set_spec_the_frames_are_read_by_the_new_spec(self) -> None:
        service, _serial = self._service_with_frames()
        service.set_spec(SPEC_U16)  # the same 6-byte boundaries, uint16 values
        wait_snapshot(service, lambda s: s.spec == SPEC_U16 and s.total == 2)
        data = service.read_frame(0)
        assert data is not None
        assert (data.rows, data.cols) == (2, 1)
        assert list(data.cells) == list(struct.unpack("<2H", bytes([1, 2, 3, 4])))


# ---- delegation ------------------------------------------------------------------------


class TestDelegation:
    def test_list_serial_ports_and_busy_delegation(self) -> None:
        service, serial, _files, _listener = make_service()
        assert serial is not None
        assert [port.device for port in service.list_serial_ports()] == [
            "/dev/cu.fakeA",
            "/dev/cu.fakeB",
        ]
        assert service.is_endpoint_busy("/dev/cu.zzz") is False
        serial.busy_endpoints.add("/dev/cu.fakeA")
        assert service.is_endpoint_busy("/dev/cu.fakeA") is True

    def test_a_failed_port_scan_raises_through_the_service(self) -> None:
        service, serial, _files, _listener = make_service()
        assert serial is not None
        serial.port_scan_error = RuntimeError("no usb")
        with pytest.raises(SourceError) as raised:
            service.list_serial_ports()
        assert "枚举串口失败" in str(raised.value)

    def test_without_a_serial_source_everything_degrades_honestly(self) -> None:
        service, _serial, _files, _listener = make_service(serial=False)
        assert service.snapshot().sources == ()
        assert service.list_serial_ports() == []
        assert service.is_endpoint_busy("/dev/cu.x") is False


# ---- shutdown ---------------------------------------------------------------------------


class TestShutdown:
    def test_shutdown_is_idempotent_closes_the_owned_session_and_keeps_reading(self) -> None:
        service, serial, _files, _listener = make_service()
        assert serial is not None
        source_id = service.open_serial("/dev/cu.fakeA")
        wait_snapshot(service, lambda s: s.owned is True)
        service.shutdown()
        service.shutdown()  # idempotent
        assert serial.closed == [source_id]
        snapshot = service.snapshot()  # still works, returns the last cache
        assert snapshot is not None
        listeners = len(service._runtime._listeners)  # noqa: SLF001
        unsubscribed = service.subscribe(RecordingListener())  # a no-op unsubscriber
        assert len(service._runtime._listeners) == listeners  # nothing was registered
        unsubscribed()  # must not raise

    def test_a_non_text_label_opens_nothing(self) -> None:
        service, serial, _files, _listener = make_service()
        assert serial is not None
        with pytest.raises(SourceError) as raised:
            service.open_serial("/dev/cu.fakeA", label=5)  # type: ignore[arg-type]
        assert serial_label_not_text(5) in str(raised.value)
        assert serial.opened == []  # the port was never touched

    def test_a_closed_session_is_not_attachable(self) -> None:
        service, serial, _files, _listener = make_service()
        assert serial is not None
        serial.add_session("s1")
        serial.close("s1")
        with pytest.raises(SourceNotFoundError):
            service.attach_serial("s1")
        assert service.snapshot().source is None

    def test_after_shutdown_requests_refuse_in_chinese_and_reads_go_on(self) -> None:
        service, serial, files, _listener = make_service(files={"/data/a.bin": plain(1)})
        assert serial is not None and files is not None
        serial.add_session("s1")
        service.attach_serial("s1")
        set_plain_spec(service)
        serial.deliver("s1", plain(1))
        wait_snapshot(service, lambda s: s.total == 1)
        service.shutdown()
        for request in (
            lambda: service.attach_serial("s1"),
            lambda: service.open_serial("COM3"),
            lambda: service.load_file("/data/a.bin"),
            lambda: service.detach(),
            lambda: service.clear(),
            lambda: service.set_spec(SPEC),
        ):
            with pytest.raises(RuntimeError) as raised:
                request()
            assert str(raised.value) == "热图服务已关闭"
        assert service.read_frame(0) is not None  # the frames stay readable
        assert service.snapshot().total == 1
        assert service.list_serial_ports()  # and so do the port queries
        assert serial.closed == []  # an attached session is not ours to close

    def test_shutdown_after_timeout_logs_and_closes_anyway(
        self, caplog: pytest.LogCaptureFixture
    ) -> None:
        service, serial, _files, _listener = make_service()
        assert serial is not None
        source_id = service.open_serial("/dev/cu.fakeA")
        wait_snapshot(service, lambda s: s.owned is True)
        # Park the worker so stop() cannot join it in time.
        parked, release = threading.Event(), threading.Event()
        service._runtime.post(lambda: (parked.set(), release.wait(5.0)))
        assert parked.wait(1.0)
        try:
            with caplog.at_level(logging.WARNING):
                service.shutdown(0.05)  # the worker is stuck in the command: it cannot exit
        finally:
            release.set()
        assert any("热图线程" in record.getMessage() for record in caplog.records)
        assert serial.closed == [source_id]  # closed "whatever the thread did"

    def test_a_close_that_fails_at_shutdown_is_logged_and_kept_in_the_snapshot(
        self, caplog: pytest.LogCaptureFixture
    ) -> None:
        # The worker is gone and with it every listener: the workbench log and
        # ``snapshot()`` are the only places left that can tell.
        service, serial, _files, _listener = make_service()
        assert serial is not None
        source_id = service.open_serial("/dev/cu.fakeA", label="bench")
        wait_snapshot(service, lambda s: s.owned is True)
        serial.close_error = RuntimeError("driver refused")
        with caplog.at_level(logging.ERROR):
            service.shutdown()  # returns: an exception here would escape aboutToQuit
        assert serial.closed == [source_id]
        error = service.snapshot().error
        assert error is not None and "关闭热图打开的串口会话失败" in error and "bench" in error
        assert any("关闭热图打开的串口会话失败" in record.getMessage() for record in caplog.records)

    def test_shutdown_unsubscribes_from_the_serial_source(self) -> None:
        service, serial, _files, _listener = make_service()
        assert serial is not None
        assert len(serial._listeners) == 1
        service.shutdown()
        assert serial._listeners == []
        serial.deliver("s1", plain(1))  # nothing subscribes any more: this must not raise
