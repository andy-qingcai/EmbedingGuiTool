"""PlotService tests: synchronous validation, ownership, delegation, shutdown.

The service is exercised through its facade surface with the fake sources; the
worker thread runs for real and every wait polls (``RecordingListener`` /
``wait_until``), bounded at 3 s.
"""

from __future__ import annotations

import logging
import threading

import pytest

from egt.tools.plot.application.facade import READ_CHUNK_ROWS
from egt.tools.plot.application.messages import encoding_unknown, source_not_found
from egt.tools.plot.application.ports import SourceError
from egt.tools.plot.application.service import PlotService
from egt.tools.plot.domain.errors import ParserSpecError, SourceNotFoundError
from egt.tools.plot.domain.spec import ParseKind, ParserSpec

from .fakes import FakeFileSource, FakeSerialSource, RecordingListener, wait_until

_LINE = b"T=%d\n"

_ACTIVE_SERVICES: list[PlotService] = []


@pytest.fixture(autouse=True)
def _shutdown_services_after_each_test() -> None:
    yield
    while _ACTIVE_SERVICES:
        _ACTIVE_SERVICES.pop().shutdown(2.0)


def lines(count: int) -> bytes:
    return b"".join(_LINE % number for number in range(count))


def make_service(
    *,
    serial: bool = True,
    file: bool = True,
    files: dict[str, bytes] | None = None,
    **options: object,
) -> tuple[PlotService, FakeSerialSource | None, FakeFileSource | None, RecordingListener]:
    serial_source = FakeSerialSource() if serial else None
    file_source = FakeFileSource(files) if file else None
    service = PlotService(
        serial_source=serial_source,
        file_source=file_source,
        **options,  # type: ignore[arg-type]
    )
    listener = RecordingListener()
    service.subscribe(listener)
    _ACTIVE_SERVICES.append(service)
    return service, serial_source, file_source, listener


def wait_snapshot(service: PlotService, predicate, timeout_s: float = 2.0):
    wait_until(lambda: predicate(service.snapshot()), timeout_s)
    return service.snapshot()


# ---- construction ------------------------------------------------------------------


class TestConstruction:
    def test_without_any_source_it_is_refused(self) -> None:
        with pytest.raises(ValueError):
            PlotService()

    def test_serial_only_and_file_only_are_both_fine(self) -> None:
        service, serial, _files, _listener = make_service(serial=True)
        assert service is not None and serial is not None
        service_only_file, _s, _f, _l = make_service(serial=False)
        assert service_only_file.list_serial_ports() == []

    def test_construction_refreshes_the_serial_session_list(self) -> None:
        serial = FakeSerialSource()
        serial.add_session("sess-1", display_name="/dev/cu.one")
        service = PlotService(serial_source=serial, file_source=FakeFileSource({}))
        _ACTIVE_SERVICES.append(service)
        listener = RecordingListener()
        service.subscribe(listener)
        snapshot = wait_snapshot(
            service, lambda s: any(item.source_id == "sess-1" for item in s.sources)
        )
        assert snapshot.sources[0].display_name == "/dev/cu.one"


# ---- synchronous validation --------------------------------------------------------


class TestValidation:
    def test_attach_rejects_non_strings_and_unknown_ids(self) -> None:
        service, _serial, _files, _listener = make_service()
        before = service.snapshot()
        for bad in ("", None, 42, "no-such-id"):
            with pytest.raises(SourceNotFoundError) as excinfo:
                service.attach_serial(bad)  # type: ignore[arg-type]
            assert excinfo.value.args[0] == source_not_found(bad)  # type: ignore[arg-type]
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

    def test_load_file_rejects_bad_paths_and_unknown_encodings(self) -> None:
        service, _serial, _files, _listener = make_service()
        with pytest.raises(SourceError):
            service.load_file("")
        with pytest.raises(SourceError):
            service.load_file(None)  # type: ignore[arg-type]
        with pytest.raises(SourceError) as excinfo:
            service.load_file("/data/x.log", encoding="not-a-codec")
        assert excinfo.value.args[0] == encoding_unknown("not-a-codec")

    def test_load_file_without_a_file_backend_raises(self) -> None:
        service, _serial, _files, _listener = make_service(serial=True, file=False)
        with pytest.raises(SourceError):
            service.load_file("/data/x.log")

    def test_set_parser_rejects_an_unusable_spec_and_keeps_the_rows(self) -> None:
        service, serial, _files, listener = make_service()
        assert serial is not None
        serial.add_session("s1")
        service.attach_serial("s1")
        wait_snapshot(service, lambda s: s.source is not None and s.source.source_id == "s1")
        serial.deliver("s1", b"T=1\nT=2\n")
        wait_snapshot(service, lambda s: s.rows == 2)
        with pytest.raises(ParserSpecError):
            service.set_parser(ParserSpec(kind=ParseKind.REGEX, pattern="("))
        assert service.snapshot().rows == 2
        assert service.snapshot().parser.kind is ParseKind.AUTO  # the spec is unchanged
        assert len(listener.batches()) >= 1

    def test_set_parser_accepts_a_valid_spec(self) -> None:
        service, serial, _files, _listener = make_service()
        assert serial is not None
        serial.add_session("s1")
        service.attach_serial("s1")
        serial.deliver("s1", b"T=1\nT=2\n")
        wait_snapshot(service, lambda s: s.rows == 2)
        service.set_parser(ParserSpec(kind=ParseKind.REGEX, pattern=r"T=(?P<T>\d+)"))
        wait_snapshot(service, lambda s: s.parser.kind is ParseKind.REGEX)
        batch = service.read_rows(0, 10)
        assert batch is not None
        assert batch.start_index == 0  # rebuilt from the retained bytes, rows from 0
        # A line-framed session (the serial tool's default) hands over whole lines:
        # nothing of what was received is a torn head, so nothing is trimmed.
        assert list(batch.values[0]) == [1.0, 2.0]

    def test_a_non_spec_is_a_programming_error(self) -> None:
        service, _serial, _files, _listener = make_service()
        with pytest.raises(TypeError):
            service.set_parser("auto")  # type: ignore[arg-type]

    def test_a_blank_endpoint_and_a_blank_path_are_refused_in_chinese(self) -> None:
        service, serial, _files, _listener = make_service()
        assert serial is not None
        with pytest.raises(SourceError) as endpoint:
            service.open_serial("   ")
        with pytest.raises(SourceError) as path:
            service.load_file("  ")
        with pytest.raises(SourceError) as not_text:
            service.open_serial(None)  # type: ignore[arg-type]
        assert str(endpoint.value) == "串口地址不能为空"
        assert str(path.value) == "文件路径不能为空"
        assert "串口地址必须是文本" in str(not_text.value)
        assert serial.closed == []  # nothing was opened on the way

    def test_without_a_serial_source_opening_says_so_in_chinese(self) -> None:
        service, _serial, _files, _listener = make_service(serial=False)
        with pytest.raises(SourceError) as raised:
            service.open_serial("COM3")
        assert str(raised.value) == "绘图工具没有可用的串口服务"


# ---- attach / open / detach and ownership ---------------------------------------------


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
        batch = service.read_rows(0, 10)
        assert batch is None  # nothing was ever sent on that session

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

    def test_records_accepted_right_after_open_survive_the_switch(self) -> None:
        """Chunks delivered before the worker handles the switch are not lost."""
        service, serial, _files, _listener = make_service()
        assert serial is not None
        source_id = service.open_serial("/dev/cu.fakeA")
        # The claim already made the id current: the session may start at once.
        serial.deliver(source_id, b"T=5\n")
        wait_snapshot(service, lambda s: s.rows == 1)
        assert service.read_rows(0, 10) is not None

    def test_a_session_the_tool_opened_is_closed_when_another_source_replaces_it(
        self,
    ) -> None:
        service, serial, _files, _listener = make_service(files={"/data/x.log": lines(3)})
        assert serial is not None
        source_id = service.open_serial("/dev/cu.fakeA")
        wait_snapshot(service, lambda s: s.owned is True)
        serial.add_session("s1")
        service.attach_serial("s1")  # replaces the owned session
        wait_snapshot(service, lambda s: s.source is not None and s.source.source_id == "s1")
        wait_until(lambda: serial.closed == [source_id])
        second = service.open_serial("/dev/cu.fakeB")
        wait_snapshot(service, lambda s: s.owned is True and s.source is not None)
        service.load_file("/data/x.log")  # a file replaces an owned session as well
        wait_snapshot(service, lambda s: s.source is not None and s.source.kind.value == "file")
        wait_until(lambda: serial.closed == [source_id, second])
        assert service.snapshot().error is None  # both closes went through

    def test_clear_forgets_rows_and_keeps_the_source(self) -> None:
        service, serial, _files, _listener = make_service()
        assert serial is not None
        serial.add_session("s1")
        service.attach_serial("s1")
        serial.deliver("s1", b"T=1\nT=2\n")
        wait_snapshot(service, lambda s: s.rows == 2)
        service.clear()
        wait_snapshot(service, lambda s: s.rows == 0)
        assert service.snapshot().source is not None


# ---- delegation -----------------------------------------------------------------------


class TestDelegation:
    def test_read_rows_clips_and_chunks(self) -> None:
        service, serial, _files, _listener = make_service()
        assert serial is not None
        serial.add_session("s1")
        service.attach_serial("s1")
        serial.deliver("s1", lines(60))
        wait_snapshot(service, lambda s: s.rows == 60)
        assert service.read_rows(-10, 2).start_index == 0  # clipped to what is retained
        batch = service.read_rows(10, 12)
        assert list(batch.values[0]) == [10.0, 11.0]
        assert service.read_rows(1000, 1100) is None  # nothing retained lies in the range
        # chunk cap: deliver more than READ_CHUNK_ROWS and read in bounded pieces
        serial.deliver("s1", lines(READ_CHUNK_ROWS + 10))
        wait_snapshot(service, lambda s: s.rows >= READ_CHUNK_ROWS + 10)
        first = service.read_rows(0, READ_CHUNK_ROWS + 10)
        assert len(first) == READ_CHUNK_ROWS

    def test_list_serial_ports_and_busy_delegation(self) -> None:
        service, serial, _files, _listener = make_service()
        assert serial is not None
        assert [port.device for port in service.list_serial_ports()] == [
            "/dev/cu.fakeA",
            "/dev/cu.fakeB",
        ]
        assert service.is_endpoint_busy("/dev/cu.zzz") is False

    def test_without_a_serial_source_everything_degrades_honestly(self) -> None:
        service, _serial, _files, _listener = make_service(serial=False)
        assert service.snapshot().sources == ()
        assert service.list_serial_ports() == []
        assert service.is_endpoint_busy("/dev/cu.x") is False


# ---- shutdown -------------------------------------------------------------------------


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
        unsubscribed = service.subscribe(RecordingListener())  # a no-op unsubscriber
        unsubscribed()  # must not raise

    def test_after_shutdown_requests_refuse_in_chinese_and_reads_go_on(self) -> None:
        service, serial, files, _listener = make_service(files={"/data/a.log": lines(3)})
        assert serial is not None and files is not None
        serial.add_session("s1")
        service.attach_serial("s1")
        serial.deliver("s1", b"T=1\n")
        wait_snapshot(service, lambda s: s.rows == 1)
        service.shutdown()
        for request in (
            lambda: service.attach_serial("s1"),
            lambda: service.open_serial("COM3"),
            lambda: service.load_file("/data/a.log"),
            lambda: service.detach(),
            lambda: service.clear(),
            lambda: service.set_parser(ParserSpec()),
        ):
            with pytest.raises(RuntimeError) as raised:
                request()
            assert str(raised.value) == "绘图服务已关闭"
        assert service.read_rows(0, 10) is not None  # the rows stay readable
        assert service.snapshot().rows == 1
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
        assert any("绘图线程" in record.getMessage() for record in caplog.records)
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
        assert error is not None and "关闭绘图打开的串口会话失败" in error and "bench" in error
        assert any("关闭绘图打开的串口会话失败" in record.getMessage() for record in caplog.records)
