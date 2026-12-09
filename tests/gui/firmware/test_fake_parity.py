"""``FakeFirmwareApi`` against the real service: the same request, the same answer.

The pane is tested against ``FakeFirmwareApi``. A fake looser than the service
lets view code pass along a path the service refuses; a stricter one hides a
path the service allows. Every synchronous request of ``FirmwareApi`` is sent
to both stacks - the fake, and ``FirmwareService`` over an in-memory reader -
in the states a pane can find them in, and the outcome is compared (exception
class and message, return shape, the snapshot a request leaves behind).
Asynchronous outcomes (the parsed report arriving) are the service's own
tests' business.
"""

from __future__ import annotations

import time

import pytest

from egt.tools.firmware.application.dtos import FirmwareSnapshot
from egt.tools.firmware.application.ports import FirmwareRequestError
from egt.tools.firmware.application.service import FirmwareService
from tests.gui.firmware.fake_api import FakeFirmwareApi, elf_snapshot
from tests.unit.firmware.elf_fixture import build_elf

pytestmark = pytest.mark.gui

_SERVICES: list[FirmwareService] = []


def wait_until(predicate, timeout_s: float = 3.0) -> None:  # noqa: ANN001
    end = time.monotonic() + timeout_s
    while time.monotonic() < end:
        if predicate():
            return
        time.sleep(0.005)
    raise AssertionError("condition not met within timeout")


class OneFileReader:
    def __init__(self, data: bytes) -> None:
        self.data = data

    def read(self, path: str) -> bytes:  # noqa: ARG002 - unused path on purpose
        return self.data


def stacks() -> tuple[FakeFirmwareApi, FirmwareService]:
    fake = FakeFirmwareApi()
    real = FirmwareService(OneFileReader(build_elf()))
    _SERVICES.append(real)
    return fake, real


@pytest.fixture(autouse=True)
def _shutdown_services_after_each_test() -> None:
    yield
    while _SERVICES:
        _SERVICES.pop().shutdown(2.0)


class TestSynchronousAnswers:
    def test_initial_snapshots_are_equal(self) -> None:
        fake, real = stacks()
        assert fake.snapshot() == real.snapshot() == FirmwareSnapshot()

    def test_a_non_text_path_is_refused_the_same_way(self) -> None:
        fake, real = stacks()
        for api in (fake, real):
            with pytest.raises(FirmwareRequestError) as raised:
                api.load_elf(123)  # type: ignore[arg-type]
            assert "字符串" in str(raised.value)

    def test_an_empty_path_is_refused_the_same_way(self) -> None:
        fake, real = stacks()
        for api in (fake, real):
            with pytest.raises(FirmwareRequestError) as raised:
                api.load_map("   ")
            assert "选择" in str(raised.value)

    def test_a_listener_without_the_callback_is_refused_the_same_way(self) -> None:
        fake, real = stacks()
        for api in (fake, real):
            with pytest.raises(TypeError) as raised:
                api.subscribe(object())  # type: ignore[arg-type]
            assert "on_snapshot" in str(raised.value)

    def test_loading_returns_none(self) -> None:
        fake, real = stacks()
        for api in (fake, real):
            assert api.load_elf("fw.elf") is None
            assert api.load_map("fw.map") is None


class TestComparisonAnswers:
    def test_compare_without_a_current_report_is_refused_the_same_way(self) -> None:
        fake, real = stacks()
        for api in (fake, real):
            with pytest.raises(FirmwareRequestError) as raised:
                api.compare("old.elf")
            assert "先加载当前固件" in str(raised.value)

    def test_baseline_paths_are_refused_the_same_way(self) -> None:
        fake, real = stacks()
        for api in (fake, real):
            with pytest.raises(FirmwareRequestError) as raised:
                api.compare(123)  # type: ignore[arg-type]
            assert "字符串" in str(raised.value)
            with pytest.raises(FirmwareRequestError) as raised:
                api.compare("   ")
            assert "基线" in str(raised.value)

    def test_compare_returns_none_once_a_current_report_exists(self) -> None:
        fake, real = stacks()
        fake.emit(elf_snapshot())
        real.load_elf("new.elf")
        wait_until(lambda: real.snapshot().elf is not None)
        for api in (fake, real):
            assert api.compare("old.elf") is None
        assert fake.compared == ["old.elf"]

    def test_compare_after_shutdown_is_refused_the_same_way(self) -> None:
        fake, real = stacks()
        fake.shutdown()
        real.shutdown(2.0)
        for api in (fake, real):
            with pytest.raises(RuntimeError) as raised:
                api.compare("old.elf")
            assert "已关闭" in str(raised.value)

    def test_clear_baseline_returns_none_and_is_refused_after_shutdown(self) -> None:
        fake, real = stacks()
        for api in (fake, real):
            assert api.clear_baseline() is None
        fake.shutdown()
        real.shutdown(2.0)
        for api in (fake, real):
            with pytest.raises(RuntimeError) as raised:
                api.clear_baseline()
            assert "已关闭" in str(raised.value)


class TestAfterShutdown:
    def test_requests_are_refused_with_the_same_message(self) -> None:
        fake, real = stacks()
        fake.shutdown()
        real.shutdown(2.0)
        for api in (fake, real):
            with pytest.raises(RuntimeError) as raised:
                api.load_elf("fw.elf")
            assert "已关闭" in str(raised.value)

    def test_a_second_shutdown_is_a_no_op(self) -> None:
        fake, real = stacks()
        fake.shutdown()
        real.shutdown(2.0)
        fake.shutdown()
        real.shutdown(2.0)

    def test_subscribing_returns_an_unsubscribe_that_does_nothing(self) -> None:
        fake, real = stacks()
        fake.shutdown()
        real.shutdown(2.0)

        class Listener:
            def on_snapshot(self, snapshot: FirmwareSnapshot) -> None:
                pass

        for api in (fake, real):
            unsubscribe = api.subscribe(Listener())
            assert callable(unsubscribe)
            unsubscribe()
