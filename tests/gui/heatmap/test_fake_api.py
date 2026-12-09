"""The fake facade's own behaviour: the places where it had drifted from the service.

The parity test drives fake and service side by side; these tests pin the fake
alone where a side-by-side comparison cannot reach (a load the fake never
starts, events that must not be sent).
"""

from __future__ import annotations

import pytest

from egt.tools.heatmap.application import messages
from egt.tools.heatmap.application.dtos import FrameNotice, HeatmapSnapshot
from egt.tools.heatmap.application.ports import SourceError
from tests.gui.heatmap.fake_api import FRAME64, FakeHeatmapApi, serial_info


class Recorder:
    def __init__(self) -> None:
        self.notices: list[FrameNotice] = []

    def on_frames(self, notice: FrameNotice) -> None:
        self.notices.append(notice)

    def on_snapshot(self, snapshot: HeatmapSnapshot) -> None:
        pass

    def on_stats(self, snapshot: HeatmapSnapshot) -> None:
        pass


def test_a_device_port_it_already_holds_is_refused_like_the_service() -> None:
    api = FakeHeatmapApi()
    first = api.open_serial("COM4")
    with pytest.raises(SourceError) as raised:
        api.open_serial("COM4")
    assert str(raised.value) == messages.serial_port_busy("COM4")
    assert api.snapshot().source is not None
    assert api.snapshot().source.source_id == first  # the first session was kept


def test_a_virtual_endpoint_may_be_opened_again() -> None:
    api = FakeHeatmapApi()
    api.open_serial("sim://mine")
    api.open_serial("sim://mine")  # shareable, as the serial service allows
    assert len(api.opened) == 2


def test_attaching_a_session_ends_a_load_in_progress() -> None:
    api = FakeHeatmapApi()
    api.sources.append(serial_info("s1", "sensor"))
    api.load_file("/tmp/unknown.bin")  # content unknown to the fake: still loading
    assert api.snapshot().loading is True
    api.attach_serial("s1")
    assert api.snapshot().loading is False  # the worker ends the load on a switch


def test_a_load_with_known_content_produces_its_frames() -> None:
    api = FakeHeatmapApi(file_contents={"/tmp/frames.bin": FRAME64 * 2})
    api.load_file("/tmp/frames.bin")
    snapshot = api.snapshot()
    assert snapshot.loading is False and snapshot.total == 2
    frame = api.read_frame(1)
    assert frame is not None and list(frame.cells) == list(FRAME64)


def test_a_file_backend_that_is_not_there_is_reported() -> None:
    api = FakeHeatmapApi(with_file=False)
    with pytest.raises(SourceError) as raised:
        api.load_file("/tmp/x.bin")
    assert str(raised.value) == messages.file_source_unavailable()


def test_a_feed_that_adds_no_frame_sends_no_notice() -> None:
    api = FakeHeatmapApi()
    ear = Recorder()
    api.subscribe(ear)
    api.feed(b"\x01")  # under the 64-byte frame: nothing to announce yet
    assert ear.notices == []
    api.feed(FRAME64[1:])  # completes the frame
    assert [notice.total for notice in ear.notices] == [1]
    api.feed(b"")  # no bytes, no frame, no notice
    assert [notice.total for notice in ear.notices] == [1]
