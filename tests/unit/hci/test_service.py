"""The HCI-log facade and its worker: loading, filtering, details, shutdown."""

from __future__ import annotations

import threading
import time

import pytest

from egt.tools.hci.application import messages
from egt.tools.hci.application.dtos import HciFilter, HciState
from egt.tools.hci.application.ports import HciFileError
from egt.tools.hci.application.service import HciService
from tests.support import btsnoop_builder as build

CMD_RESET = build.command(0x0C03)
CMD_SCAN_ENABLE = build.command(0x200C, b"\x01\x00")
EVT_COMPLETE = build.event(0x0E, build.command_complete(0x0C03))
ACL_PACKET = build.acl(payload=b"\x1b\x01")
CONNECTION_EVENT = build.event(
    0x03, build.connection_complete(address=b"\x01\x02\x03\x04\x05\x06")
)

LOG_THREE = build.btsnoop(
    build.record(CMD_RESET, sent=True),
    build.record(EVT_COMPLETE),
    build.record(ACL_PACKET),
)


def wait_until(predicate, timeout_s: float = 3.0) -> None:  # noqa: ANN001 - test helper
    """Poll ``predicate`` every 5 ms; fail loudly after ``timeout_s``."""
    end = time.monotonic() + timeout_s
    while time.monotonic() < end:
        if predicate():
            return
        time.sleep(0.005)
    raise AssertionError("condition not met within timeout")


class Recorder:
    def __init__(self) -> None:
        self.snapshots: list = []
        self.progress: list = []

    def on_snapshot(self, snapshot) -> None:  # noqa: ANN001 - HciSnapshot
        self.snapshots.append(snapshot)

    def on_progress(self, snapshot) -> None:  # noqa: ANN001 - HciSnapshot
        self.progress.append(snapshot)


class FakeFilePort:
    """An in-memory file system for the service; nothing touches the disk."""

    def __init__(
        self,
        files: dict[str, bytes] | None = None,
        *,
        read_error: Exception | None = None,
        gate_path: str | None = None,
        gate: threading.Event | None = None,
    ) -> None:
        self.files = dict(files or {})
        self.read_error = read_error
        self.gate_path = gate_path
        self.gate = gate
        self.size_calls: list[str] = []
        self.read_calls: list[tuple[str, int]] = []

    def size(self, path) -> int:  # noqa: ANN001 - Path
        key = str(path)
        self.size_calls.append(key)
        if key not in self.files:
            raise HciFileError(messages.file_not_found(key))
        return len(self.files[key])

    def read(self, path, *, max_bytes: int) -> bytes:  # noqa: ANN001 - Path
        key = str(path)
        self.read_calls.append((key, max_bytes))
        if self.gate_path == key and self.gate is not None:
            if not self.gate.wait(3.0):
                raise AssertionError("the test did not release the read gate")
        if self.read_error is not None:
            raise self.read_error
        data = self.files.get(key)
        if data is None:
            raise HciFileError(messages.file_not_found(key))
        if len(data) > max_bytes:
            raise HciFileError(messages.file_too_large(key, len(data), max_bytes))
        return data


@pytest.fixture()
def make_service():
    created: list[HciService] = []

    def factory(port: FakeFilePort, **keywords: object) -> HciService:
        service = HciService(file_port=port, **keywords)  # type: ignore[arg-type]
        created.append(service)
        return service

    yield factory
    for service in created:
        service.shutdown()


class TestLoading:
    def test_a_good_file_becomes_a_ready_snapshot_with_rows(self, make_service) -> None:
        service = make_service(FakeFilePort({"log.btsnoop": LOG_THREE}))
        recorder = Recorder()
        service.subscribe(recorder)
        service.load("log.btsnoop")
        wait_until(lambda: service.snapshot().state is HciState.READY)
        snapshot = service.snapshot()
        assert snapshot.path == "log.btsnoop"
        assert snapshot.total == 3
        assert (snapshot.commands, snapshot.events, snapshot.acl) == (1, 1, 1)
        assert len(snapshot.rows) == 3
        assert snapshot.rows[0].summary.startswith("Reset")
        assert snapshot.error is None
        assert snapshot.loading is False
        assert recorder.snapshots

    def test_the_file_size_and_header_reach_the_snapshot(self, make_service) -> None:
        port = FakeFilePort({"log.btsnoop": LOG_THREE})
        service = make_service(port)
        service.load("log.btsnoop")
        wait_until(lambda: service.snapshot().state is HciState.READY)
        snapshot = service.snapshot()
        assert snapshot.file_size == len(LOG_THREE)
        assert snapshot.header is not None
        assert snapshot.header.is_h4
        assert port.read_calls == [("log.btsnoop", 64 << 20)]

    def test_a_missing_file_is_reported_as_an_error(self, make_service) -> None:
        service = make_service(FakeFilePort())
        service.load("missing.log")
        wait_until(lambda: service.snapshot().state is HciState.ERROR)
        snapshot = service.snapshot()
        assert snapshot.error is not None
        assert "找不到日志文件" in snapshot.error
        assert snapshot.rows == ()

    def test_a_file_over_the_limit_is_not_read(self, make_service) -> None:
        port = FakeFilePort({"big.log": b"x" * 10})
        service = make_service(port, max_file_bytes=5)
        service.load("big.log")
        wait_until(lambda: service.snapshot().state is HciState.ERROR)
        assert port.read_calls == []
        assert "太大" in (service.snapshot().error or "")

    def test_an_empty_file_is_refused(self, make_service) -> None:
        service = make_service(FakeFilePort({"empty.log": b""}))
        service.load("empty.log")
        wait_until(lambda: service.snapshot().state is HciState.ERROR)
        assert "空的" in (service.snapshot().error or "")

    def test_a_file_that_is_not_btsnoop_is_refused(self, make_service) -> None:
        service = make_service(FakeFilePort({"not.log": b"nope" * 8}))
        service.load("not.log")
        wait_until(lambda: service.snapshot().state is HciState.ERROR)
        assert "不是 btsnoop 文件" in (service.snapshot().error or "")

    def test_a_read_failure_reaches_the_snapshot(self, make_service) -> None:
        port = FakeFilePort({"log.btsnoop": LOG_THREE}, read_error=OSError("disk gone"))
        service = make_service(port)
        service.load("log.btsnoop")
        wait_until(lambda: service.snapshot().state is HciState.ERROR)
        assert "disk gone" in (service.snapshot().error or "")

    def test_a_truncated_log_keeps_what_it_read_and_says_where_it_stopped(
        self, make_service
    ) -> None:
        cut = LOG_THREE[:-4]
        service = make_service(FakeFilePort({"cut.log": cut}))
        service.load("cut.log")
        wait_until(lambda: service.snapshot().state is HciState.READY)
        snapshot = service.snapshot()
        assert snapshot.truncated is True
        assert snapshot.total == 2
        assert len(snapshot.rows) == 2
        assert snapshot.error is not None
        assert "第 2 条记录不完整" in snapshot.error

    def test_load_returns_before_the_file_is_read(self, make_service) -> None:
        gate = threading.Event()
        port = FakeFilePort({"log.btsnoop": LOG_THREE}, gate_path="log.btsnoop", gate=gate)
        service = make_service(port)
        started = time.monotonic()
        service.load("log.btsnoop")
        assert time.monotonic() - started < 1.0
        wait_until(lambda: service.snapshot().state is HciState.LOADING)
        assert service.snapshot().loading is True
        gate.set()
        wait_until(lambda: service.snapshot().state is HciState.READY)

    def test_a_newer_load_supersedes_the_running_one(self, make_service) -> None:
        gate = threading.Event()
        first = build.btsnoop(build.record(CMD_RESET, drops=9))
        second = build.btsnoop(build.record(EVT_COMPLETE))
        port = FakeFilePort(
            {"first.log": first, "second.log": second},
            gate_path="first.log",
            gate=gate,
        )
        service = make_service(port)
        service.load("first.log")
        wait_until(lambda: service.snapshot().state is HciState.LOADING)
        service.load("second.log")
        gate.set()
        wait_until(lambda: service.snapshot().state is HciState.READY)
        snapshot = service.snapshot()
        assert snapshot.path == "second.log"
        assert snapshot.events == 1
        assert snapshot.commands == 0

    def test_load_progress_reaches_the_listener(self, make_service) -> None:
        service = make_service(
            FakeFilePort({"log.btsnoop": LOG_THREE}),
            progress_every=1,
            progress_interval_s=0.0,
        )
        recorder = Recorder()
        service.subscribe(recorder)
        service.load("log.btsnoop")
        wait_until(lambda: service.snapshot().state is HciState.READY)
        wait_until(lambda: bool(recorder.progress))
        assert recorder.progress[-1].progress_records >= 1

    def test_the_rows_are_capped_by_max_rows(self, make_service) -> None:
        service = make_service(FakeFilePort({"log.btsnoop": LOG_THREE}), max_rows=2)
        service.load("log.btsnoop")
        wait_until(lambda: service.snapshot().state is HciState.READY)
        snapshot = service.snapshot()
        assert snapshot.matches == 3
        assert len(snapshot.rows) == 2
        assert snapshot.rows_truncated is True


class TestFilters:
    def load(self, service: HciService) -> None:
        service.load("log.btsnoop")
        wait_until(lambda: service.snapshot().state is HciState.READY)

    def apply(self, service: HciService, filter: HciFilter) -> None:
        service.set_filter(filter)
        wait_until(
            lambda: service.snapshot().filter == filter and not service.snapshot().querying
        )

    def test_a_kind_filter_keeps_only_that_kind(self, make_service) -> None:
        service = make_service(FakeFilePort({"log.btsnoop": LOG_THREE}))
        self.load(service)
        wanted = HciFilter(kinds=frozenset({"event"}))
        self.apply(service, wanted)
        snapshot = service.snapshot()
        assert snapshot.matches == 1
        assert [row.kind for row in snapshot.rows] == ["event"]
        assert snapshot.filter.kinds == frozenset({"event"})

    def test_a_direction_filter_keeps_only_that_direction(self, make_service) -> None:
        service = make_service(FakeFilePort({"log.btsnoop": LOG_THREE}))
        self.load(service)
        self.apply(service, HciFilter(directions=frozenset({"sent"})))
        snapshot = service.snapshot()
        assert snapshot.matches == 1
        assert snapshot.rows[0].direction == "sent"

    def test_a_kind_and_direction_filter_are_anded(self, make_service) -> None:
        service = make_service(FakeFilePort({"log.btsnoop": LOG_THREE}))
        self.load(service)
        self.apply(
            service, HciFilter(kinds=frozenset({"event"}), directions=frozenset({"sent"}))
        )
        assert service.snapshot().matches == 0

    def test_text_matches_the_summary_case_insensitively(self, make_service) -> None:
        service = make_service(FakeFilePort({"log.btsnoop": LOG_THREE}))
        self.load(service)
        self.apply(service, HciFilter(text="reset"))
        snapshot = service.snapshot()
        assert snapshot.matches == 2  # the command and its Command Complete
        assert all("Reset" in row.summary for row in snapshot.rows)

    def test_text_matches_an_opcode_and_an_address(self, make_service) -> None:
        data = build.btsnoop(build.record(CMD_RESET), build.record(CONNECTION_EVENT))
        service = make_service(FakeFilePort({"log.btsnoop": data}))
        self.load(service)
        self.apply(service, HciFilter(text="0x0c03"))
        assert service.snapshot().matches == 1
        self.apply(service, HciFilter(text="06:05:04"))
        assert service.snapshot().matches == 1
        assert service.snapshot().rows[0].kind == "event"

    def test_a_filter_set_before_a_load_is_applied_to_it(self, make_service) -> None:
        service = make_service(FakeFilePort({"log.btsnoop": LOG_THREE}))
        service.set_filter(HciFilter(kinds=frozenset({"acl"})))
        self.load(service)
        snapshot = service.snapshot()
        assert snapshot.filter.kinds == frozenset({"acl"})
        assert snapshot.matches == 1
        assert snapshot.rows[0].kind == "acl"

    def test_unknown_kinds_and_directions_raise(self, make_service) -> None:
        service = make_service(FakeFilePort({"log.btsnoop": LOG_THREE}))
        with pytest.raises(ValueError):
            service.set_filter(HciFilter(kinds=frozenset({"nope"})))
        with pytest.raises(ValueError):
            service.set_filter(HciFilter(directions=frozenset({"sideways"})))
        with pytest.raises(ValueError):
            service.set_filter(HciFilter(text="x" * 201))
        with pytest.raises(TypeError):
            service.set_filter("event")  # type: ignore[arg-type]

    def test_a_failed_filter_leaves_the_current_one_in_place(self, make_service) -> None:
        service = make_service(FakeFilePort({"log.btsnoop": LOG_THREE}))
        self.load(service)
        service.set_filter(HciFilter(kinds=frozenset({"event"})))
        wait_until(lambda: service.snapshot().matches == 1)
        with pytest.raises(ValueError):
            service.set_filter(HciFilter(kinds=frozenset({"bogus"})))
        assert service.snapshot().filter.kinds == frozenset({"event"})


class TestDetails:
    def test_a_record_comes_back_with_fields_and_hex(self, make_service) -> None:
        service = make_service(FakeFilePort({"log.btsnoop": LOG_THREE}))
        service.load("log.btsnoop")
        wait_until(lambda: service.snapshot().state is HciState.READY)
        detail = service.record(0)
        assert detail is not None
        assert detail.row.index == 0
        assert detail.row.summary.startswith("Reset")
        fields = dict(detail.fields)
        assert fields["opcode"] == "0x0c03"
        assert fields["命令"] == "Reset"
        assert fields["标志"].startswith("0x03")
        assert detail.hex == "01 03 0c 00"

    def test_an_index_outside_the_log_is_none(self, make_service) -> None:
        service = make_service(FakeFilePort({"log.btsnoop": LOG_THREE}))
        service.load("log.btsnoop")
        wait_until(lambda: service.snapshot().state is HciState.READY)
        assert service.record(99) is None

    def test_a_negative_index_raises(self, make_service) -> None:
        service = make_service(FakeFilePort({"log.btsnoop": LOG_THREE}))
        with pytest.raises(ValueError):
            service.record(-1)

    def test_without_a_log_there_is_no_detail(self, make_service) -> None:
        service = make_service(FakeFilePort())
        assert service.record(0) is None

    def test_a_huge_record_hex_is_capped_and_marked(self, make_service) -> None:
        packet = b"\x09" + b"\x00" * 70_000
        service = make_service(FakeFilePort({"big.log": build.btsnoop(build.record(packet))}))
        service.load("big.log")
        wait_until(lambda: service.snapshot().state is HciState.READY)
        detail = service.record(0)
        assert detail is not None
        assert "只显示前 65536 字节，共 70001 字节" in detail.hex
        assert len(detail.hex.split()) < 70_001


class TestListeningAndShutdown:
    def test_unsubscribing_stops_the_events(self, make_service) -> None:
        service = make_service(
            FakeFilePort(
                {
                    "first.log": build.btsnoop(build.record(CMD_RESET)),
                    "second.log": build.btsnoop(build.record(EVT_COMPLETE)),
                }
            )
        )
        recorder = Recorder()
        unsubscribe = service.subscribe(recorder)
        service.load("first.log")
        wait_until(lambda: service.snapshot().state is HciState.READY)
        wait_until(lambda: recorder.snapshots and recorder.snapshots[-1].state is HciState.READY)
        unsubscribe()
        seen = len(recorder.snapshots)
        service.load("second.log")
        wait_until(lambda: service.snapshot().path == "second.log")
        wait_until(lambda: service.snapshot().state is HciState.READY)
        assert len(recorder.snapshots) == seen

    def test_requests_after_shutdown_raise_but_the_snapshot_answers(self, make_service) -> None:
        service = make_service(FakeFilePort({"log.btsnoop": LOG_THREE}))
        service.load("log.btsnoop")
        wait_until(lambda: service.snapshot().state is HciState.READY)
        service.shutdown()
        with pytest.raises(RuntimeError):
            service.load("log.btsnoop")
        with pytest.raises(RuntimeError):
            service.set_filter(HciFilter())
        assert service.snapshot().total == 3
        service.shutdown()  # idempotent

    def test_an_empty_path_is_refused_before_the_worker(self, make_service) -> None:
        service = make_service(FakeFilePort())
        with pytest.raises(HciFileError):
            service.load("   ")
        with pytest.raises(HciFileError):
            service.load(123)  # type: ignore[arg-type]
        assert service.snapshot().state is HciState.IDLE
