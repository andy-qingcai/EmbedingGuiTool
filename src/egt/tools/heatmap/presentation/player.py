"""Playback with a clock: :class:`Playback` advanced by a timer.

:class:`Player` owns the playback state, keeps a ``QTimer`` running while the
state plays, and turns every change of :mod:`egt.tools.heatmap.presentation.playback`
into Qt signals on the GUI thread. It holds indices only: when ``frame_changed``
says which frame is on show, the pane fetches that frame from the api and
hands it to the view. So a pane that is hidden, or a history that is trimmed,
costs this object nothing.
"""

from __future__ import annotations

from PyQt6.QtCore import QObject, QTimer, pyqtSignal

from egt.tools.heatmap.presentation.playback import Change, Playback


class Player(QObject):
    """The playback state of one pane and the timer that advances it."""

    #: The frame on show changed: its index, or ``None`` when there is none.
    frame_changed = pyqtSignal(object)
    #: Playing, following or the bounds changed: refresh the controls.
    controls_changed = pyqtSignal()
    #: Something for the status line (a frame on show was evicted).
    notice = pyqtSignal(str)

    def __init__(self, *, parent: QObject | None = None) -> None:
        super().__init__(parent)
        self.state = Playback()
        self._live = False
        self._timer = QTimer(self)
        self._timer.timeout.connect(self._tick)

    # ---- what the history reports ------------------------------------------------------

    def sync(self, first: int, latest: int, total: int) -> None:
        """Take note of what the history holds (a notice or a snapshot arrived)."""
        self._apply(self.state.sync(first, latest, total, live=self._live))

    def set_live(self, live: bool) -> None:
        """Whether the source still produces frames (a session: yes; a file: no)."""
        self._live = live

    @property
    def live(self) -> bool:
        return self._live

    # ---- transport (user actions) ------------------------------------------------------

    def play(self) -> None:
        self._apply(self.state.play(live=self._live))

    def pause(self) -> None:
        self._apply(self.state.pause())

    def set_playing(self, playing: bool) -> None:
        """The play/pause button: run, or hold."""
        if playing:
            self.play()
        else:
            self.pause()

    def step_forward(self) -> None:
        self._apply(self.state.step_forward())

    def step_back(self) -> None:
        self._apply(self.state.step_back())

    def seek(self, index: int) -> None:
        self._apply(self.state.seek(index))

    def follow_latest(self) -> None:
        self._apply(self.state.follow_latest())

    # ---- frame rate ---------------------------------------------------------------------

    @property
    def fps(self) -> int:
        return self.state.fps

    def set_fps(self, fps: int) -> None:
        """Frames per second of playing (``1..120``); a running timer picks it up at once.

        ``QTimer.setInterval`` restarts a running timer with the new interval by
        itself - ``test_a_running_timer_picks_up_a_new_rate_at_once`` pins that
        this is what happens here.
        """
        self.state.set_fps(fps)  # raises ValueError: nothing changes then
        self._timer.setInterval(self.state.interval_ms)

    # ---- internals ----------------------------------------------------------------------

    def _apply(self, change: Change) -> None:
        if change.message is not None:
            self.notice.emit(change.message)
        if change.frame:
            self.frame_changed.emit(self.state.shown)
        if change.controls:
            self._sync_timer()
            self.controls_changed.emit()

    def _sync_timer(self) -> None:
        if self.state.playing and not self._timer.isActive():
            self._timer.start(self.state.interval_ms)
        elif not self.state.playing and self._timer.isActive():
            self._timer.stop()

    def _tick(self) -> None:
        self._apply(self.state.advance(live=self._live))
