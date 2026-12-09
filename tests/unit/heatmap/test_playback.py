"""Playback: a live source is followed until the user holds a frame; playing advances one
frame per tick and stops at the newest one; an evicted frame on show is replaced and
reported; a restart of the stream resets the frame on show but keeps the state."""

from __future__ import annotations

import pytest

from egt.tools.heatmap.presentation.playback import (
    DEFAULT_FPS,
    MAX_FPS,
    MIN_FPS,
    Change,
    Playback,
)

NOTHING = Change()


class TestFollowing:
    def test_a_new_state_follows_and_has_nothing_to_show(self) -> None:
        state = Playback()
        assert (state.first, state.latest, state.total, state.shown) == (0, -1, 0, None)
        assert (state.follow, state.playing, state.fps) == (True, False, DEFAULT_FPS)

    def test_the_frames_of_a_live_source_are_followed(self) -> None:
        state = Playback()
        change = state.sync(0, 4, 5, live=True)
        assert state.shown == 4 and state.follow is True
        assert (change.frame, change.controls, change.message) == (True, True, None)

    def test_a_notice_that_changes_nothing_reports_nothing(self) -> None:
        state = Playback()
        state.sync(0, 4, 5, live=True)
        assert state.sync(0, 4, 5, live=True) == NOTHING

    def test_following_goes_on_while_the_history_is_trimmed(self) -> None:
        state = Playback()
        state.sync(0, 4, 5, live=True)
        change = state.sync(7, 9, 10, live=True)
        assert state.shown == 9 and change.frame is True

    def test_an_emptied_stream_has_nothing_to_show(self) -> None:
        state = Playback()
        state.sync(0, 4, 5, live=True)
        change = state.sync(0, -1, 0, live=True)
        assert state.shown is None and change == Change(frame=True, controls=True)

    def test_an_empty_notice_at_the_start_changes_nothing(self) -> None:
        state = Playback()
        assert state.sync(0, -1, 0, live=True) == NOTHING


class TestHolding:
    def test_pause_freezes_the_frame_that_was_followed(self) -> None:
        state = Playback()
        state.sync(0, 4, 5, live=True)
        state.pause()
        assert (state.shown, state.follow, state.playing) == (4, False, False)
        state.sync(0, 20, 21, live=True)
        assert state.shown == 4  # the history went on, the picture did not

    def test_a_step_back_holds_the_frame_before(self) -> None:
        state = Playback()
        state.sync(0, 4, 5, live=True)
        change = state.step_back()
        assert (state.shown, state.follow, state.playing) == (3, False, False)
        assert (change.frame, change.controls) == (True, True)

    def test_a_step_forward_from_the_end_stays_there(self) -> None:
        state = Playback()
        state.sync(0, 4, 5, live=True)
        state.step_forward()
        assert (state.shown, state.follow) == (4, False)

    def test_steps_stop_at_both_ends(self) -> None:
        state = Playback()
        state.sync(3, 9, 10, live=True)
        state.seek(3)
        state.step_back()
        assert state.shown == 3
        state.seek(9)
        state.step_forward()
        assert state.shown == 9

    def test_a_seek_is_clamped_to_the_frames_held(self) -> None:
        state = Playback()
        state.sync(3, 9, 10, live=True)
        state.seek(-5)
        assert state.shown == 3
        state.seek(10**9)
        assert state.shown == 9

    def test_a_seek_to_the_newest_frame_holds_it_without_following(self) -> None:
        state = Playback()
        state.sync(0, 4, 5, live=True)
        state.seek(4)
        state.sync(0, 8, 9, live=True)
        assert (state.shown, state.follow) == (4, False)

    def test_following_the_latest_frame_can_be_chosen_again(self) -> None:
        state = Playback()
        state.sync(0, 4, 5, live=True)
        state.pause()
        state.seek(1)
        change = state.follow_latest()
        assert (state.shown, state.follow, state.playing) == (4, True, False)
        assert change == Change(frame=True, controls=True)

    def test_transport_with_nothing_to_show_holds_nothing(self) -> None:
        state = Playback()
        for action in (state.pause, state.step_back, state.step_forward, state.follow_latest):
            assert action() == Change(controls=True)
        assert state.seek(5) == Change(controls=True)
        assert state.shown is None


class TestEviction:
    def test_the_frame_on_show_evicted_takes_the_oldest_one_and_says_so(self) -> None:
        state = Playback()
        state.sync(0, 9, 10, live=True)
        state.seek(3)
        change = state.sync(5, 9, 10, live=True)
        assert state.shown == 5
        assert (change.frame, change.controls) == (True, True)
        assert change.message is not None and "第 3 帧" in change.message
        assert "第 5 帧" in change.message

    def test_nothing_is_reported_while_the_frame_on_show_is_held(self) -> None:
        state = Playback()
        state.sync(0, 9, 10, live=True)
        state.seek(7)
        change = state.sync(5, 9, 10, live=True)
        assert state.shown == 7 and change.message is None and change.frame is False

    def test_the_oldest_frame_held_is_not_reported_as_evicted(self) -> None:
        state = Playback()
        state.sync(0, 9, 10, live=True)
        state.seek(0)
        change = state.sync(0, 12, 13, live=True)
        assert state.shown == 0 and change == Change(controls=True)

    def test_a_following_state_is_never_told_about_eviction(self) -> None:
        state = Playback()
        state.sync(0, 9, 10, live=True)
        change = state.sync(6, 9, 10, live=True)
        assert change.message is None and state.shown == 9

    def test_a_frame_on_show_beyond_the_newest_one_cannot_happen(self) -> None:
        # ``latest`` is always ``total - 1``: anything else is a restart, and that resets.
        state = Playback()
        state.sync(0, 9, 10, live=True)
        state.seek(9)
        state.sync(0, 6, 7, live=True)
        assert state.shown == 0 and state.follow is False


class TestPlaying:
    def test_play_runs_from_the_frame_on_show(self) -> None:
        state = Playback()
        state.sync(0, 9, 10, live=True)
        state.seek(3)
        change = state.play(live=True)
        assert (state.playing, state.follow, state.shown) == (True, False, 3)
        assert change == Change(controls=True)  # the frame on show is still the same one

    def test_playing_from_nothing_shows_the_first_frame(self) -> None:
        state = Playback()
        state.sync(3, 9, 10, live=True)
        state.shown = None
        assert state.play(live=True) == Change(frame=True, controls=True)
        assert state.shown == 3

    def test_each_tick_moves_one_frame(self) -> None:
        state = Playback()
        state.sync(0, 9, 10, live=True)
        state.seek(3)
        state.play(live=True)
        assert state.advance(live=True) == Change(frame=True)
        assert state.advance(live=True) == Change(frame=True)
        assert state.shown == 5

    def test_a_tick_while_paused_does_nothing(self) -> None:
        state = Playback()
        state.sync(0, 9, 10, live=True)
        assert state.advance(live=True) == NOTHING
        assert state.shown == 9

    def test_catching_up_with_a_live_source_stops_the_playing_and_follows(self) -> None:
        state = Playback()
        state.sync(0, 9, 10, live=True)
        state.seek(8)
        state.play(live=True)
        state.advance(live=True)  # -> 9
        change = state.advance(live=True)
        assert (state.playing, state.follow, state.shown) == (False, True, 9)
        assert change == Change(controls=True)
        assert state.advance(live=True) == NOTHING

    def test_a_notification_that_shows_the_end_stops_the_playing_too(self) -> None:
        state = Playback()
        state.sync(0, 9, 10, live=True)
        state.seek(9)
        state.play(live=True)
        change = state.sync(0, 9, 10, live=True)
        assert (state.playing, state.follow) == (False, True)
        assert change.controls is True and change.frame is False

    def test_a_file_stops_on_its_last_frame(self) -> None:
        state = Playback()
        state.sync(0, 9, 10, live=False)
        state.seek(8)
        state.play(live=False)
        state.advance(live=False)
        state.advance(live=False)
        assert (state.playing, state.follow, state.shown) == (False, False, 9)

    def test_playing_a_file_that_is_at_its_end_starts_over(self) -> None:
        state = Playback()
        state.sync(3, 9, 10, live=False)
        state.seek(9)
        state.play(live=False)
        assert (state.playing, state.shown) == (True, 3)

    def test_playing_a_live_source_at_its_end_waits_for_more(self) -> None:
        state = Playback()
        state.sync(0, 9, 10, live=True)
        state.seek(9)
        state.play(live=True)
        assert (state.playing, state.shown) == (True, 9)
        state.sync(0, 11, 12, live=True)
        assert (state.playing, state.shown) == (True, 9)
        state.advance(live=True)
        assert state.shown == 10

    def test_playing_while_the_stream_is_empty_does_nothing(self) -> None:
        state = Playback()
        state.sync(0, 9, 10, live=True)
        state.seek(9)
        state.play(live=True)
        state.sync(0, -1, 0, live=True)
        assert state.advance(live=True) == NOTHING

    def test_play_with_nothing_to_show_does_nothing(self) -> None:
        state = Playback()
        assert state.play(live=True) == NOTHING
        assert state.play(live=False) == NOTHING
        assert (state.playing, state.follow) == (False, True)

    def test_playing_keeps_going_when_the_stream_restarts(self) -> None:
        state = Playback()
        state.sync(0, 9, 10, live=True)
        state.seek(3)
        state.play(live=True)
        state.sync(0, 4, 5, live=True)
        assert (state.playing, state.shown) == (True, 0)
        state.advance(live=True)
        assert state.shown == 1

    def test_playing_stops_when_the_restarted_stream_is_already_caught_up(self) -> None:
        state = Playback()
        state.sync(0, 9, 10, live=True)
        state.seek(3)
        state.play(live=True)
        state.sync(0, 0, 1, live=True)
        assert (state.playing, state.follow, state.shown) == (False, True, 0)

    def test_the_same_index_after_a_restart_is_drawn_again(self) -> None:
        state = Playback()
        state.sync(0, 9, 10, live=True)
        state.seek(0)
        assert state.sync(0, 4, 5, live=True).frame is True
        assert state.shown == 0

    def test_playing_resumes_when_frames_come_back(self) -> None:
        state = Playback()
        state.sync(0, 9, 10, live=True)
        state.seek(3)
        state.play(live=True)
        state.sync(0, -1, 0, live=True)
        assert (state.playing, state.shown) == (True, None)
        state.sync(0, 4, 5, live=True)
        assert (state.playing, state.shown) == (True, 0)

    def test_following_is_kept_across_a_restart(self) -> None:
        state = Playback()
        state.sync(0, 9, 10, live=True)
        state.sync(0, 2, 3, live=True)
        assert (state.follow, state.shown) == (True, 2)

    def test_holding_is_kept_across_a_restart_and_shows_the_first_frame(self) -> None:
        state = Playback()
        state.sync(0, 9, 10, live=True)
        state.seek(7)
        state.sync(0, 2, 3, live=True)
        assert (state.follow, state.playing, state.shown) == (False, False, 0)


class TestFrameRate:
    @pytest.mark.parametrize(
        ("fps", "interval"), [(1, 1000), (10, 100), (30, 33), (60, 17), (120, 8)]
    )
    def test_the_interval_follows_the_rate(self, fps: int, interval: int) -> None:
        state = Playback()
        state.set_fps(fps)
        assert state.fps == fps and state.interval_ms == interval

    @pytest.mark.parametrize("fps", [0, -1, MAX_FPS + 1, True, 10.0, "10", None])
    def test_anything_but_an_integer_within_the_range_is_refused(self, fps: object) -> None:
        state = Playback()
        with pytest.raises(ValueError, match="fps"):
            state.set_fps(fps)  # type: ignore[arg-type]
        assert state.fps == DEFAULT_FPS

    def test_both_ends_are_allowed(self) -> None:
        state = Playback()
        state.set_fps(MIN_FPS)
        state.set_fps(MAX_FPS)
        assert state.fps == MAX_FPS
