"""Player tests: a signal for every change, the timer advances while the state plays and stops
at the newest frame, a live source is followed again, a file stays on its last frame, and a new
frame rate reaches a running timer at once."""

from __future__ import annotations

import pytest

from egt.tools.heatmap.presentation.player import Player

pytestmark = pytest.mark.gui


@pytest.fixture
def make(qtbot):  # noqa: ANN001 - fixture
    """``make(live=..., fps=...)``: a Player whose timer is stopped when the test ends."""
    made: list[Player] = []

    def _make(*, live: bool = True, fps: int | None = None) -> Player:
        player = Player()
        player.set_live(live)
        if fps is not None:
            player.set_fps(fps)
        made.append(player)
        return player

    yield _make
    for player in made:
        player._timer.stop()  # noqa: SLF001
        player.deleteLater()


def timer_active(player: Player) -> bool:
    return player._timer.isActive()  # noqa: SLF001


def timer_interval(player: Player) -> int:
    return player._timer.interval()  # noqa: SLF001


class TestSignals:
    def test_a_notice_emits_the_frame_and_then_the_controls(self, make) -> None:
        player = make()
        events: list[tuple[str, object]] = []
        player.frame_changed.connect(lambda index: events.append(("frame", index)))
        player.controls_changed.connect(lambda: events.append(("controls", None)))
        player.notice.connect(lambda text: events.append(("notice", text)))
        player.sync(0, 4, 5)
        assert events == [("frame", 4), ("controls", None)]
        assert player.state.shown == 4 and player.state.follow is True

    def test_a_notice_that_changes_nothing_emits_nothing(self, make) -> None:
        player = make()
        player.sync(0, 4, 5)
        events: list[object] = []
        player.frame_changed.connect(events.append)
        player.controls_changed.connect(lambda: events.append("controls"))
        player.sync(0, 4, 5)
        assert events == []

    def test_an_evicted_frame_is_reported_and_then_shown(self, make) -> None:
        player = make()
        player.sync(0, 9, 10)
        player.seek(3)
        events: list[tuple[str, object]] = []
        player.frame_changed.connect(lambda index: events.append(("frame", index)))
        player.notice.connect(lambda text: events.append(("notice", text)))
        player.sync(5, 9, 10)
        assert events[0][0] == "notice" and "第 3 帧" in events[0][1]
        assert ("frame", 5) in events

    def test_an_emptied_stream_emits_none_as_the_frame(self, make) -> None:
        player = make()
        player.sync(0, 4, 5)
        frames: list[object] = []
        player.frame_changed.connect(frames.append)
        player.sync(0, -1, 0)
        assert frames == [None] and player.state.shown is None

    @pytest.mark.parametrize(
        ("action", "shown", "frames"),
        [
            ("pause", 9, []),  # it was on the newest frame already
            ("step_back", 8, [8]),
            ("step_forward", 9, []),  # already on the newest frame: nothing changes on show
            ("seek", 2, [2]),
            ("follow_latest", 9, []),  # it was followed already
        ],
    )
    def test_every_transport_action_emits_the_frame_it_shows(
        self, make, action: str, shown: int, frames: list[int]
    ) -> None:
        player = make()
        player.sync(0, 9, 10)
        emitted: list[object] = []
        controls: list[int] = []
        player.frame_changed.connect(emitted.append)
        player.controls_changed.connect(lambda: controls.append(1))
        if action == "seek":
            player.seek(2)
        else:
            getattr(player, action)()
        assert emitted == frames and controls == [1]
        assert player.state.shown == shown

    def test_the_play_button_runs_and_holds(self, make) -> None:
        player = make()
        player.sync(0, 9, 10)
        player.seek(3)
        player.set_playing(True)
        assert player.state.playing is True and timer_active(player)
        player.set_playing(False)
        assert player.state.playing is False and not timer_active(player)

    def test_playing_with_no_frames_does_nothing(self, make) -> None:
        player = make()
        events: list[object] = []
        player.frame_changed.connect(events.append)
        player.controls_changed.connect(lambda: events.append("controls"))
        player.play()
        assert events == [] and not timer_active(player)


class TestTimer:
    def test_playing_advances_one_frame_per_tick(self, qtbot, make) -> None:
        player = make(fps=120)
        player.sync(0, 500, 501)
        player.seek(0)
        frames: list[object] = []
        player.frame_changed.connect(frames.append)
        player.play()
        qtbot.waitUntil(lambda: player.state.shown >= 20, timeout=3000)
        player.pause()
        stopped_at = player.state.shown
        qtbot.wait(120)
        assert player.state.shown == stopped_at and player.state.playing is False
        assert frames[:4] == [1, 2, 3, 4]  # in order, one index at a time

    def test_a_held_frame_never_starts_the_timer(self, qtbot, make) -> None:
        player = make(fps=120)
        player.sync(0, 50, 51)
        player.seek(0)
        frames: list[object] = []
        player.frame_changed.connect(frames.append)
        qtbot.wait(120)
        assert frames == [] and not timer_active(player)

    def test_catching_up_with_a_live_source_stops_the_timer_and_follows(self, qtbot, make) -> None:
        player = make(fps=120)
        player.sync(0, 2, 3)
        player.seek(0)
        player.play()
        controls: list[int] = []
        player.controls_changed.connect(lambda: controls.append(1))
        qtbot.waitUntil(lambda: not player.state.playing, timeout=3000)
        assert player.state.follow is True and player.state.shown == 2
        assert not timer_active(player) and controls == [1]
        player.sync(0, 5, 6)
        assert player.state.shown == 5  # following again

    def test_a_file_stays_on_its_last_frame(self, qtbot, make) -> None:
        player = make(live=False, fps=120)
        player.sync(0, 2, 3)
        player.seek(0)
        player.play()
        qtbot.waitUntil(lambda: not player.state.playing, timeout=3000)
        assert player.state.follow is False and player.state.shown == 2
        player.sync(0, 5, 6)  # more frames of the file arrived later
        assert player.state.shown == 2 and not timer_active(player)

    def test_a_source_that_stops_mid_play_is_played_to_its_end(self, qtbot, make) -> None:
        player = make(fps=120)
        player.sync(0, 500, 501)
        player.seek(0)
        player.play()
        qtbot.waitUntil(lambda: player.state.shown >= 3, timeout=3000)
        player.set_live(False)
        player.sync(0, player.state.shown + 3, player.state.shown + 4)
        qtbot.waitUntil(lambda: not player.state.playing, timeout=3000)
        assert player.state.follow is False
        assert player.state.shown == player.state.latest

    def test_playing_a_file_at_its_end_starts_over(self, qtbot, make) -> None:
        player = make(live=False, fps=120)
        player.sync(0, 400, 401)
        player.seek(400)
        player.play()
        assert player.state.shown == 0
        qtbot.waitUntil(lambda: player.state.shown >= 5, timeout=3000)
        player.pause()

    def test_playing_goes_on_while_the_stream_is_rebuilt(self, qtbot, make) -> None:
        player = make(fps=120)
        player.sync(0, 500, 501)
        player.seek(0)
        player.play()
        qtbot.waitUntil(lambda: player.state.shown >= 3, timeout=3000)
        player.pause()
        player.play()
        player.sync(0, -1, 0)  # the spec changed: the stream is being split again
        assert player.state.playing is True and timer_active(player)
        player.sync(0, 500, 501)
        qtbot.waitUntil(lambda: player.state.shown >= 2, timeout=3000)
        player.pause()


class TestFrameRate:
    def test_the_timer_runs_at_the_frame_rate(self, make) -> None:
        player = make(fps=1)
        player.sync(0, 100, 101)
        player.seek(0)
        player.play()
        assert timer_interval(player) == 1000 and timer_active(player)
        player.pause()

    def test_a_running_timer_picks_up_a_new_rate_at_once(self, qtbot, make) -> None:
        player = make(fps=120)
        player.sync(0, 1000, 1001)
        player.seek(0)
        player.play()
        qtbot.waitUntil(lambda: player.state.shown >= 5, timeout=3000)
        player.set_fps(1)
        assert timer_interval(player) == 1000 and timer_active(player)
        stopped_at = player.state.shown
        qtbot.wait(400)
        assert player.state.shown - stopped_at <= 1  # one frame per second now
        player.pause()

    def test_an_invalid_rate_changes_nothing(self, make) -> None:
        player = make(fps=30)
        with pytest.raises(ValueError):
            player.set_fps(0)
        assert player.fps == 30 and timer_interval(player) == 33

    def test_a_paused_player_is_not_started_by_a_rate_change(self, make) -> None:
        player = make()
        player.set_fps(60)
        assert timer_interval(player) == 17 and not timer_active(player)

    def test_live_is_what_it_was_told(self, make) -> None:
        player = make(live=False)
        assert player.live is False
        player.set_live(True)
        assert player.live is True
