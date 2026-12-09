"""FirmwareService tests: worker thread, snapshots, failures, shutdown.

Every wait polls a condition with a 3 s ceiling; nothing sleeps for a fixed
time, and no test opens a file that was not created by ``tmp_path``.
"""

from __future__ import annotations

import threading
import time

import pytest

from egt.tools.firmware.application.dtos import FirmwareSnapshot
from egt.tools.firmware.application.facade import FirmwareApi
from egt.tools.firmware.application.ports import FileReadError, FirmwareRequestError
from egt.tools.firmware.application.service import FirmwareService
from tests.unit.firmware.elf_fixture import build_elf

MAP_TEXT = b"""\
Memory Configuration

Name Origin Length Attributes
FLASH 0x08000000 0x1000 xr

Linker script and memory map

.text 0x08000000 0x20
                0x08000000                _stext = .
"""

_SERVICES: list[FirmwareService] = []


@pytest.fixture(autouse=True)
def _shutdown_services_after_each_test() -> None:
    yield
    while _SERVICES:
        _SERVICES.pop().shutdown(2.0)


def wait_until(predicate, timeout_s: float = 3.0) -> None:  # noqa: ANN001 - test helper
    end = time.monotonic() + timeout_s
    while time.monotonic() < end:
        if predicate():
            return
        time.sleep(0.005)
    raise AssertionError("condition not met within timeout")


class FakeReader:
    """An in-memory ``FileReaderPort`` with per-path successes and failures."""

    def __init__(self) -> None:
        self.files: dict[str, bytes] = {}
        self.failures: dict[str, Exception] = {}
        self.reads: list[str] = []

    def read(self, path: str) -> bytes:
        self.reads.append(path)
        if path in self.failures:
            raise self.failures[path]
        return self.files[path]


class RecordingListener:
    def __init__(self) -> None:
        self.snapshots: list[FirmwareSnapshot] = []
        self.lock = threading.Lock()

    def on_snapshot(self, snapshot: FirmwareSnapshot) -> None:
        with self.lock:
            self.snapshots.append(snapshot)

    def last(self) -> FirmwareSnapshot:
        with self.lock:
            return self.snapshots[-1]


def make_service(reader: FakeReader | None = None) -> tuple[FirmwareService, FakeReader]:
    reader = reader or FakeReader()
    service = FirmwareService(reader)
    _SERVICES.append(service)
    return service, reader


def wait_done(service: FirmwareService) -> FirmwareSnapshot:
    wait_until(lambda: not service.snapshot().loading)
    return service.snapshot()


class TestService:
    def test_the_service_satisfies_the_facade_protocol(self) -> None:
        service, _reader = make_service()
        assert isinstance(service, FirmwareApi)

    def test_load_elf_publishes_the_report(self) -> None:
        service, reader = make_service()
        reader.files["/tmp/fw.elf"] = build_elf()
        listener = RecordingListener()
        service.subscribe(listener)
        service.load_elf("/tmp/fw.elf")

        snapshot = wait_done(service)
        assert snapshot.source_kind == "elf"
        assert snapshot.source_path == "/tmp/fw.elf"
        assert snapshot.elf is not None
        assert snapshot.map is None
        assert snapshot.error is None
        assert snapshot.revision >= 2  # the loading state and the result
        assert [item.revision for item in listener.snapshots] == sorted(
            item.revision for item in listener.snapshots
        )
        assert listener.snapshots[0].loading is True
        assert listener.snapshots[-1].loading is False

    def test_load_map_publishes_the_report(self) -> None:
        service, reader = make_service()
        reader.files["/tmp/fw.map"] = MAP_TEXT
        service.load_map("/tmp/fw.map")
        snapshot = wait_done(service)
        assert snapshot.source_kind == "map"
        assert snapshot.map is not None
        assert snapshot.map.regions[0].name == "FLASH"
        assert snapshot.elf is None

    def test_the_worker_thread_is_named(self) -> None:
        make_service()
        names = {thread.name for thread in threading.enumerate()}
        assert "firmware-worker" in names

    def test_a_bad_file_is_reported_with_the_path_and_keeps_the_old_report(self) -> None:
        service, reader = make_service()
        reader.files["good.elf"] = build_elf()
        service.load_elf("good.elf")
        old = wait_done(service).elf
        assert old is not None

        reader.files["bad.elf"] = b"not an elf"
        service.load_elf("bad.elf")
        snapshot = wait_done(service)
        assert snapshot.error is not None
        assert "bad.elf" in snapshot.error
        assert "ELF" in snapshot.error
        assert snapshot.elf is old
        assert snapshot.source_path == "good.elf"
        assert snapshot.pending_path is None

    def test_a_file_read_failure_is_shown_verbatim(self) -> None:
        service, reader = make_service()
        reader.failures["missing.elf"] = FileReadError("文件不存在：missing.elf")
        service.load_elf("missing.elf")
        snapshot = wait_done(service)
        assert snapshot.error == "文件不存在：missing.elf"
        assert snapshot.elf is None

    def test_empty_and_non_text_paths_are_refused_synchronously(self) -> None:
        service, reader = make_service()
        with pytest.raises(FirmwareRequestError, match="字符串"):
            service.load_elf(42)  # type: ignore[arg-type]
        with pytest.raises(FirmwareRequestError, match="选择"):
            service.load_map("   ")
        assert reader.reads == []

    def test_one_failing_listener_does_not_starve_the_others(self) -> None:
        service, reader = make_service()
        reader.files["fw.elf"] = build_elf()
        recorder = RecordingListener()

        class Exploding:
            def on_snapshot(self, snapshot: FirmwareSnapshot) -> None:
                raise RuntimeError("listener is broken")

        service.subscribe(Exploding())
        service.subscribe(recorder)
        service.load_elf("fw.elf")
        wait_done(service)
        wait_until(lambda: bool(recorder.snapshots))
        assert recorder.snapshots[-1].elf is not None

    def test_subscribe_rejects_an_object_without_the_callback(self) -> None:
        service, _reader = make_service()
        with pytest.raises(TypeError, match="on_snapshot"):
            service.subscribe(object())  # type: ignore[arg-type]

    def test_shutdown_stops_the_worker_and_refuses_new_requests(self) -> None:
        service, _reader = make_service()
        service.shutdown(2.0)
        service.shutdown(2.0)  # idempotent
        with pytest.raises(RuntimeError, match="已关闭"):
            service.load_elf("anything.elf")
        assert service.snapshot().revision >= 0

    def test_subscribing_after_shutdown_is_a_no_op(self) -> None:
        service, reader = make_service()
        listener = RecordingListener()
        service.shutdown(2.0)
        unsubscribe = service.subscribe(listener)
        unsubscribe()
        assert listener.snapshots == []

    def test_a_reader_error_does_not_kill_the_worker(self) -> None:
        service, reader = make_service()
        reader.failures["boom.elf"] = OSError("disk exploded")
        service.load_elf("boom.elf")
        first = wait_done(service)
        assert "disk exploded" in (first.error or "")
        reader.files["ok.elf"] = build_elf()
        service.load_elf("ok.elf")
        second = wait_done(service)
        assert second.error is None
        assert second.elf is not None
