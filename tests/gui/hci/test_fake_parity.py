"""``FakeHciApi`` against the real service: the same request gets the same answer.

The pane is tested against ``FakeHciApi``. A fake looser than the service lets
view code pass its tests along a path the service refuses; a stricter one
hides a path the service allows. Every *synchronous* decision of ``HciApi`` -
the guards of ``load`` and ``set_filter``, what ``record`` answers, and what a
shut-down service does - is sent to both here and the exception class and the
return value are compared. What arrives asynchronously is the service's own
tests' business.

Nothing here opens a port or reads outside ``tmp_path``.
"""

from __future__ import annotations

from pathlib import Path

import pytest

from egt.tools.hci.application.dtos import HciFilter, HciSnapshot
from egt.tools.hci.application.ports import HciFileError
from egt.tools.hci.application.service import HciService
from egt.tools.hci.infrastructure.file_source import FileSource
from tests.gui.hci.fake_api import FakeHciApi
from tests.support import btsnoop_builder as build

pytestmark = pytest.mark.gui


@pytest.fixture()
def real(tmp_path: Path):
    path = tmp_path / "btsnoop_hci.log"
    path.write_bytes(
        build.btsnoop(
            build.record(build.command(0x0C03)),
            build.record(build.event(0x0E, build.command_complete(0x0C03))),
        )
    )
    service = HciService(file_port=FileSource())
    yield service
    service.shutdown()


@pytest.fixture()
def fake() -> FakeHciApi:
    return FakeHciApi()


def both(real: HciService, fake: FakeHciApi):  # noqa: ANN201 - a pair of facades
    return (real, fake)


def test_load_refuses_the_same_arguments(real, fake) -> None:
    for api in both(real, fake):
        with pytest.raises(HciFileError):
            api.load("   ")
        with pytest.raises(HciFileError):
            api.load(123)  # type: ignore[arg-type]
    assert real.snapshot().state.value == "idle"
    assert fake.snapshot().state.value == "idle"


def test_set_filter_refuses_the_same_arguments(real, fake) -> None:
    for api in both(real, fake):
        with pytest.raises(ValueError):
            api.set_filter(HciFilter(kinds=frozenset({"bogus"})))
        with pytest.raises(ValueError):
            api.set_filter(HciFilter(directions=frozenset({"up"})))
        with pytest.raises(ValueError):
            api.set_filter(HciFilter(text="x" * 201))
        with pytest.raises(TypeError):
            api.set_filter("event")  # type: ignore[arg-type]


def test_record_without_a_log_answers_the_same(real, fake) -> None:
    for api in both(real, fake):
        assert api.record(0) is None
        with pytest.raises(ValueError):
            api.record(-1)
        with pytest.raises(ValueError):
            api.record(True)  # type: ignore[arg-type]


def test_after_shutdown_both_refuse_requests_and_keep_the_snapshot(real, fake) -> None:
    for api in both(real, fake):
        api.shutdown()
        with pytest.raises(RuntimeError):
            api.load("x.log")
        with pytest.raises(RuntimeError):
            api.set_filter(HciFilter())
        assert isinstance(api.snapshot(), HciSnapshot)
        api.shutdown()  # idempotent
