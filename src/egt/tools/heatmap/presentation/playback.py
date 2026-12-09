"""Playback state: which frame of the history is on show, and whether time runs.

Pure Python and free of Qt; :mod:`egt.tools.heatmap.presentation.player` adds
the timer that advances it. The state holds indices only - the frame itself is
fetched from the api by whoever draws it, so nothing here grows with the data.

Three indices describe the situation: ``first`` (the oldest frame the history
still holds), ``latest`` (the newest frame of the stream so far, ``-1`` before
the first one) and ``shown`` (the frame on show, ``None`` while there is none).

The rules
---------
* A live source is *followed* by default: ``shown`` is always ``latest``.
  Pausing, stepping and seeking switch the following off; the history keeps
  recording, the picture stays.
* Playing advances ``shown`` one frame per tick. Once it reaches ``latest``
  the playing stops: a live source is followed again, a file stays on its
  last frame (``play`` on the last frame of a file starts over).
* The frames on show must be held by the history. When the frame on show is
  evicted, the oldest one held takes its place and that is reported.
* When the stream restarts (the indices start over) the frame on show is
  reset; whether the state follows or plays is kept.

Every method returns what it changed (see :class:`Change`), so the caller
redraws only when the frame on show changed.
"""

from __future__ import annotations

from dataclasses import dataclass

MIN_FPS = 1
MAX_FPS = 120
DEFAULT_FPS = 10


@dataclass(frozen=True, slots=True)
class Change:
    """What an operation did."""

    #: The frame on show changed (or there is none any more): draw again.
    frame: bool = False
    #: Playing, following or the bounds changed: refresh the controls.
    controls: bool = False
    #: Something the user should know (shown in the status line).
    message: str | None = None


@dataclass(slots=True)
class Playback:
    """The playback state of one heatmap pane."""

    first: int = 0
    latest: int = -1
    total: int = 0
    shown: int | None = None
    follow: bool = True
    playing: bool = False
    _fps: int = DEFAULT_FPS

    # ---- what the history reports ------------------------------------------------------

    def sync(self, first: int, latest: int, total: int, *, live: bool) -> Change:
        """Take note of what the history holds now; ``live``: the source is still producing."""
        restart = total < self.total or latest < self.latest
        before = self.shown
        was_playing = self.playing
        was_follow = self.follow
        bounds_changed = (first, latest, total) != (self.first, self.latest, self.total)
        self.first, self.latest, self.total = first, latest, total
        message = None
        if restart:
            self.shown = None
        if latest < 0:
            # Nothing to show for the moment (an empty stream, or one being rebuilt).
            # Whether the state plays or follows is kept for when frames come back.
            self.shown = None
        else:
            if self.follow:
                self.shown = latest
            elif self.shown is None:
                self.shown = first
            elif self.shown < first:
                message = f"正在看的第 {self.shown} 帧已被淘汰，跳到最早保留的第 {first} 帧"
                self.shown = first
        if self.playing and self.shown == self.latest:
            self._caught_up(live)
        # After a restart the same index is another frame: draw it again whatever the number.
        return Change(
            frame=restart or before != self.shown,
            controls=(
                restart
                or bounds_changed
                or was_playing != self.playing
                or was_follow != self.follow
            ),
            message=message,
        )

    # ---- transport ----------------------------------------------------------------------

    def play(self, *, live: bool) -> Change:
        """Run from the frame on show; at the end of a file, from its first frame."""
        if self.latest < 0:
            return Change()
        before = self.shown
        if before is None or (before >= self.latest and not live):
            self.shown = self.first
        self.follow = False
        self.playing = True
        return Change(frame=before != self.shown, controls=True)

    def pause(self) -> Change:
        """Hold the frame on show - also when it was only being followed."""
        self.playing = False
        self.follow = False
        return Change(controls=True)

    def step_forward(self) -> Change:
        """The next frame, held there."""
        return self._step(1)

    def step_back(self) -> Change:
        """The previous frame, held there."""
        return self._step(-1)

    def seek(self, index: int) -> Change:
        """Show frame ``index`` (clamped to the frames held) and hold it."""
        self.playing = False
        self.follow = False
        if self.latest < 0:
            return Change(controls=True)
        before = self.shown
        self.shown = min(max(index, self.first), self.latest)
        return Change(frame=before != self.shown, controls=True)

    def follow_latest(self) -> Change:
        """Show the newest frame and keep doing so."""
        before = self.shown
        self.playing = False
        self.follow = True
        self.shown = self.latest if self.latest >= 0 else None
        return Change(frame=before != self.shown, controls=True)

    def advance(self, *, live: bool) -> Change:
        """One timer tick of playing; does nothing while paused."""
        if not self.playing:
            return Change()
        if self.shown is None:
            if self.latest < 0:
                return Change()
            self.shown = self.first
            return Change(frame=True)
        if self.shown < self.latest:
            self.shown += 1
            return Change(frame=True)
        return self._caught_up(live)

    # ---- frame rate ---------------------------------------------------------------------

    @property
    def fps(self) -> int:
        return self._fps

    def set_fps(self, value: int) -> None:
        """Frames per second of playing, ``1..120``; anything else raises ``ValueError``."""
        if not isinstance(value, int) or isinstance(value, bool):
            raise ValueError(f"fps must be an int, got {value!r}")
        if not MIN_FPS <= value <= MAX_FPS:
            raise ValueError(f"fps must be within {MIN_FPS}..{MAX_FPS}, got {value}")
        self._fps = value

    @property
    def interval_ms(self) -> int:
        """Milliseconds between two frames of playing."""
        return max(1, round(1000 / self._fps))

    # ---- internals ----------------------------------------------------------------------

    def _step(self, step: int) -> Change:
        self.playing = False
        self.follow = False
        if self.latest < 0:
            return Change(controls=True)
        current = self.first if self.shown is None else self.shown
        before = self.shown
        self.shown = min(max(current + step, self.first), self.latest)
        return Change(frame=before != self.shown, controls=True)

    def _caught_up(self, live: bool) -> Change:
        """Playing reached the newest frame: a live source is followed again, a file stays."""
        self.playing = False
        self.follow = live
        return Change(controls=True)
