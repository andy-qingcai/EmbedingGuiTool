"""HeatmapRuntime tests: one real worker thread, driven deterministically.

The fakes stand in for the serial tool's worker threads; every wait goes
through polling helpers (``RecordingListener.wait_for``, ``wait_until``) and
worker-pause events - never through fixed sleeps used as synchronization.
"""

from __future__ import annotations

import logging
import threading
import time
from dataclasses import dataclass, field

import pytest

from egt.tools.heatmap.application.dtos import HeatmapSnapshot, SourceInfo, SourceKind
from egt.tools.heatmap.application.messages import chunks_dropped, source_closed
from egt.tools.heatmap.application.runtime import HeatmapRuntime
from egt.tools.heatmap.domain.cells import decode_cells
from egt.tools.heatmap.domain.spec import FrameSpec

from .fakes import (
    FailingListener,
    FakeFileSource,
    FakeSerialSource,
    RecordingListener,
    wait_until,
)

#: Two rows, two columns, one byte each; the frame is header + 4 values.
SPEC = FrameSpec(header_hex="AA 55", rows=2, cols=2, cell_format="B")
#: Same boundaries, the values read as two uint16.
SPEC_U16 = FrameSpec(header_hex="AA 55", rows=2, cols=1, cell_format="H")
#: Headerless uint16 pairs: plain bytes read by another value type.
SPEC_PLAIN_U16 = FrameSpec(rows=2, cols=1, cell_format="H")
#: Wide headerless frames: the same plain bytes make fewer, longer frames.
SPEC_WIDE = FrameSpec(rows=4, cols=1, cell_format="H")
#: No header: every four bytes is a frame - no look-ahead, no sync to lose.
SPEC_PLAIN = FrameSpec(rows=2, cols=2, cell_format="B")


def frame(*values: int) -> bytes:
    """One frame of :data:`SPEC`."""
    return b"\xaa\x55" + bytes(values).ljust(4, b"\x00")


def plain(*values: int) -> bytes:
    """One frame of :data:`SPEC_PLAIN` (four value bytes, no header)."""
    return bytes(values).ljust(4, b"\x00")


@dataclass
class Env:
    runtime: HeatmapRuntime
    serial: FakeSerialSource | None
    files: FakeFileSource
    listener: RecordingListener
    extra_listeners: list[object] = field(default_factory=list)

    def deliver(self, source_id: str, *parts: bytes) -> None:
        assert self.serial is not None
        self.serial.deliver_chunks(source_id, list(parts))

    def claim(self, source_id: str, *, is_open: bool = True, owned: bool = False) -> SourceInfo:
        info = SourceInfo(source_id, SourceKind.SERIAL, source_id, is_open=is_open)
        self.runtime.claim_source(source_id, info, owned=owned)
        self.wait_source(source_id)
        return info

    def wait_source(self, source_id: str, timeout_s: float = 2.0) -> None:
        self.listener.wait_for(
            lambda rec: any(
                snapshot.source is not None and snapshot.source.source_id == source_id
                for snapshot in rec.snapshots()
            ),
            timeout_s,
        )

    def drained(self) -> None:
        """Wait until the worker processed everything enqueued so far."""
        marker = threading.Event()
        self.runtime.post(marker.set)
        assert marker.wait(2.0), "worker did not drain the queue in time"

    def read_cells(self, index: int) -> tuple[object, list[float]] | tuple[None, None]:
        """Frame ``index`` as (StoredFrame, decoded values); ``None, None`` when not held."""
        stored, layout = self.runtime.read_frame(index)
        if stored is None:
            return None, None
        return stored, list(decode_cells(stored.data, layout))

    def current_snapshot(self) -> HeatmapSnapshot:
        return self.runtime.snapshot()


_ACTIVE_RUNTIMES: list[HeatmapRuntime] = []


@pytest.fixture(autouse=True)
def _stop_runtimes_after_each_test() -> None:
    yield
    while _ACTIVE_RUNTIMES:
        _ACTIVE_RUNTIMES.pop().stop(2.0)


def make_env(
    *,
    serial: bool = True,
    files: dict[str, bytes] | None = None,
    chunk_size: int = 4096,
    **runtime_options: object,
) -> Env:
    serial_source = FakeSerialSource() if serial else None
    file_source = FakeFileSource(files, chunk_size=chunk_size)
    runtime = HeatmapRuntime(
        serial_source=serial_source,
        file_source=file_source,
        **runtime_options,  # type: ignore[arg-type]
    )
    if serial_source is not None:
        serial_source.subscribe(runtime)  # the service would do this; the tests do it here
    listener = RecordingListener()
    runtime.add_listener(listener)
    _ACTIVE_RUNTIMES.append(runtime)
    return Env(runtime=runtime, serial=serial_source, files=file_source, listener=listener)


def snapshot_where(env: Env, predicate, timeout_s: float = 2.0) -> HeatmapSnapshot:
    """Wait until some published snapshot satisfies ``predicate``; return the latest.

    Both event kinds carry a full snapshot: ``on_snapshot`` says something
    structural changed, ``on_stats`` refreshes the counters - frame growth
    alone is announced by no snapshot of its own.
    """
    env.listener.wait_for(
        lambda rec: any(predicate(item) for item in rec.snapshots() + rec.stats_events()),
        timeout_s,
    )
    return env.current_snapshot()


def park_the_worker(env: Env) -> threading.Event:
    """Park the worker so everything enqueued next hits the queue at once."""
    parked, release = threading.Event(), threading.Event()
    env.runtime.post(lambda: (parked.set(), release.wait(5.0)))
    assert parked.wait(1.0)
    return release


# ---- idle and events ----------------------------------------------------------------


class TestIdleWorker:
    def test_idle_worker_does_not_spin(self) -> None:
        env = make_env()
        env.drained()
        loops = env.runtime.loops
        time.sleep(0.5)  # the measurement window: an idle worker must not wake here
        assert env.runtime.loops - loops < 20

    def test_initial_snapshot_is_empty(self) -> None:
        env = make_env()
        snapshot = env.runtime.snapshot()
        assert snapshot.revision == 0
        assert snapshot.source is None
        assert snapshot.total == 0
        assert snapshot.sources == ()
        assert snapshot.spec == FrameSpec()

    def test_a_pulled_snapshot_answers_the_state_right_now(self) -> None:
        # Growth alone is no snapshot event (the stats are throttled): a pull
        # must not answer the last published state, which may be a quarter second old.
        env = make_env()
        env.claim("s1")
        env.runtime.post_set_spec(SPEC_PLAIN)
        snapshot_where(env, lambda s: s.spec == SPEC_PLAIN)
        env.deliver("s1", plain(1))
        snapshot_where(env, lambda s: s.total == 1)  # published: the throttle clock starts
        env.deliver("s1", plain(2))  # a second later the same instant: no stats event for 250 ms
        wait_until(lambda: env.runtime.read_frame(1)[0] is not None)
        published = len(env.listener.snapshots()) + len(env.listener.stats_events())
        snapshot = env.runtime.snapshot()
        assert (snapshot.total, snapshot.retained, snapshot.first_index) == (2, 2, 0)
        # Pulling publishes nothing.
        assert len(env.listener.snapshots()) + len(env.listener.stats_events()) == published

    def test_stop_ends_the_thread(self) -> None:
        env = make_env()
        assert env.runtime.stop(2.0) is True


class TestNotices:
    def test_one_notice_announces_many_frames(self) -> None:
        env = make_env()
        env.claim("s1")
        env.runtime.post_set_spec(SPEC_PLAIN)
        snapshot_where(env, lambda s: s.spec == SPEC_PLAIN)
        env.listener.clear()
        env.deliver("s1", b"".join(plain(n) for n in range(50)))  # one chunk
        snapshot_where(env, lambda s: s.total == 50)
        env.drained()
        notices = env.listener.notices()
        assert len(notices) == 1  # one notice stands for the whole burst
        assert (notices[0].first_index, notices[0].latest, notices[0].total) == (0, 49, 50)

    def test_the_notice_names_the_oldest_frame_still_held(self) -> None:
        env = make_env(max_frames=3)
        env.claim("s1")
        env.runtime.post_set_spec(SPEC_PLAIN)
        snapshot_where(env, lambda s: s.spec == SPEC_PLAIN)
        env.deliver("s1", b"".join(plain(n) for n in range(5)))
        snapshot_where(env, lambda s: s.total == 5)
        notice = env.listener.notices()[-1]
        assert (notice.first_index, notice.latest, notice.total) == (2, 4, 5)


# ---- ingest ---------------------------------------------------------------------------


class TestIngest:
    def test_chunks_of_a_foreign_source_are_ignored_without_counting(self) -> None:
        env = make_env()
        env.claim("s1")
        env.deliver("other", frame(1))
        env.drained()
        snapshot = env.current_snapshot()
        assert snapshot.total == 0
        assert snapshot.dropped_chunks == 0
        assert env.runtime.read_frame(0) == (None, None)

    def test_ingest_overflow_makes_a_hole_and_the_next_frame_says_so(self) -> None:
        env = make_env(ingest_capacity=2)
        env.claim("s1")
        release = park_the_worker(env)
        env.runtime.post_set_spec(SPEC_PLAIN)
        env.deliver("s1", plain(1), plain(2), plain(3), plain(4), plain(5))
        release.set()
        snapshot_where(env, lambda s: s.total == 2)
        snapshot = env.current_snapshot()
        assert snapshot.dropped_chunks == 3
        assert snapshot.gaps == 1  # three chunks lost side by side are one hole
        assert snapshot.error == chunks_dropped(3)
        env.deliver("s1", plain(6), plain(7))
        wait_until(lambda: env.current_snapshot().total == 4)  # growth alone is no event
        assert env.read_cells(0)[1] == [1.0, 0.0, 0.0, 0.0]
        assert env.read_cells(1)[1] == [2.0, 0.0, 0.0, 0.0]
        assert env.read_cells(2)[0].after_gap is True  # right behind the hole
        assert env.read_cells(3)[0].after_gap is False

    def test_chunks_dropped_one_call_after_the_other_are_one_hole(self) -> None:
        # The serial adapter delivers record by record: a burst of chunks that
        # do not fit arrives as many calls, and it is still one hole in the stream.
        env = make_env(ingest_capacity=2)
        env.claim("s1")
        release = park_the_worker(env)
        env.runtime.post_set_spec(SPEC_PLAIN)
        for value in (1, 2, 3, 4, 5):
            env.deliver("s1", plain(value))
        release.set()
        snapshot_where(env, lambda s: s.total == 2)
        snapshot = env.current_snapshot()
        assert (snapshot.dropped_chunks, snapshot.gaps) == (3, 1)
        for value in (6, 7):
            env.deliver("s1", plain(value))
        snapshot_where(env, lambda s: s.total == 4)
        assert env.read_cells(2)[0].after_gap is True  # the hole is where the drops were
        assert env.read_cells(3)[0].after_gap is False

    def test_drops_with_chunks_in_between_are_two_holes(self) -> None:
        env = make_env(ingest_capacity=1)
        env.claim("s1")
        env.runtime.post_set_spec(SPEC_PLAIN)
        release = park_the_worker(env)
        env.deliver("s1", plain(1))  # fits
        env.deliver("s1", plain(2))  # dropped: the queue holds one chunk
        release.set()
        env.drained()
        release = park_the_worker(env)
        env.deliver("s1", plain(3))  # fits again: behind the first hole
        env.deliver("s1", plain(4))  # dropped
        release.set()
        snapshot_where(env, lambda s: s.total == 2)
        snapshot = env.current_snapshot()
        assert (snapshot.dropped_chunks, snapshot.gaps) == (2, 2)
        assert env.read_cells(0)[0].after_gap is False
        assert env.read_cells(1)[0].after_gap is True

    def test_the_dropped_chunk_count_survives_set_spec_and_detach(self) -> None:
        env = make_env(ingest_capacity=2)
        env.claim("s1")
        release = park_the_worker(env)
        env.runtime.post_set_spec(SPEC_PLAIN)
        env.deliver("s1", plain(1), plain(2), plain(3))
        release.set()
        snapshot_where(env, lambda s: s.dropped_chunks == 1)
        env.runtime.post_set_spec(SPEC_PLAIN)  # re-splitting brings no bytes back
        env.runtime.post_detach()
        env.drained()
        assert env.current_snapshot().dropped_chunks == 1

    def test_the_dropped_chunk_count_starts_over_with_a_new_source(self) -> None:
        env = make_env(ingest_capacity=2)
        env.claim("s1")
        release = park_the_worker(env)
        env.runtime.post_set_spec(SPEC_PLAIN)
        env.deliver("s1", plain(1), plain(2), plain(3))
        release.set()
        snapshot_where(env, lambda s: s.dropped_chunks == 1)
        env.claim("s2")
        env.deliver("s2", plain(7))
        snapshot = snapshot_where(env, lambda s: s.source.source_id == "s2" and s.total == 1)
        assert snapshot.dropped_chunks == 0  # nothing of this stream was lost
        assert snapshot.error is None

    def test_the_dropped_chunk_count_starts_over_with_a_loaded_file(self) -> None:
        env = make_env(ingest_capacity=2, files={"/data/a.bin": plain(1) + plain(2) + plain(3)})
        env.claim("s1")
        release = park_the_worker(env)
        env.runtime.post_set_spec(SPEC_PLAIN)
        env.deliver("s1", plain(1), plain(2), plain(3))
        release.set()
        snapshot_where(env, lambda s: s.dropped_chunks == 1)
        env.runtime.post_load("/data/a.bin")
        snapshot = snapshot_where(env, lambda s: not s.loading and s.total == 3)
        assert snapshot.dropped_chunks == 0 and snapshot.error is None

    def test_the_dropped_chunk_count_starts_over_with_a_clear(self) -> None:
        env = make_env(ingest_capacity=2)
        env.claim("s1")
        release = park_the_worker(env)
        env.runtime.post_set_spec(SPEC_PLAIN)
        env.deliver("s1", plain(1), plain(2), plain(3))
        release.set()
        snapshot_where(env, lambda s: s.dropped_chunks == 1)
        before = env.current_snapshot().revision
        env.runtime.post_clear()
        snapshot = snapshot_where(env, lambda s: s.revision > before and s.total == 0)
        assert snapshot.dropped_chunks == 0 and snapshot.error is None

    def test_binary_idle_flush_releases_the_held_back_frame(self) -> None:
        env = make_env(idle_flush_s=0.05, notice_interval_s=0.01)
        env.claim("s1")
        env.runtime.post_set_spec(SPEC)
        snapshot_where(env, lambda s: s.spec == SPEC)
        env.deliver("s1", frame(1))
        env.drained()
        assert env.current_snapshot().total == 0  # the look-ahead holds the frame back
        snapshot_where(env, lambda s: s.total == 1, timeout_s=1.0)
        assert env.read_cells(0)[1] == [1.0, 0.0, 0.0, 0.0]

    def test_the_worker_comes_to_rest_with_the_next_frame_half_buffered(self) -> None:
        # After the idle flush released the last whole frame, the beginning of
        # the next one is all that is left: nothing more can come out until
        # more bytes arrive. Polling for it anyway was a full busy loop.
        env = make_env(idle_flush_s=0.05)
        env.claim("s1")
        env.runtime.post_set_spec(SPEC)
        snapshot_where(env, lambda s: s.spec == SPEC)
        env.deliver("s1", frame(1) + frame(2)[:2])
        snapshot_where(env, lambda s: s.total == 1)  # frame 1 passed the look-ahead
        time.sleep(0.1)
        loops = env.runtime.loops
        time.sleep(0.4)
        assert env.runtime.loops - loops < 5  # at rest: no deadlines left
        env.deliver("s1", frame(2)[2:])  # the half frame is not lost
        snapshot_where(env, lambda s: s.total == 2)


# ---- frame numbering and restarts --------------------------------------------------------


class TestDrops:
    def test_a_command_between_drops_does_not_split_one_hole(self) -> None:
        env = make_env(ingest_capacity=1)
        env.claim("s1")
        release = park_the_worker(env)
        env.deliver("s1", plain(1))  # queued: the one slot
        env.deliver("s1", plain(2))  # dropped
        env.runtime.post(lambda: None)  # carries no bytes
        env.deliver("s1", plain(3))  # dropped: the same physical hole
        release.set()
        snapshot = snapshot_where(env, lambda s: s.dropped_chunks == 2)
        assert snapshot.gaps == 1
        env.drained()


class TestRetentionBound:
    def test_the_retention_limit_is_reported_when_it_drops_bytes(self) -> None:
        env = make_env(retained_bytes=16)
        env.claim("s1")
        for _ in range(5):
            env.deliver("s1", b"\x00" * 8)
        env.drained()
        snapshot = env.current_snapshot()
        assert snapshot.retained_dropped_bytes == 24  # 40 bytes in, 16 held
        assert env.runtime.read_frame(0) is not None


class TestFrameNumbering:
    def test_set_spec_renumbers_from_zero_and_re_splits_the_retained_bytes(self) -> None:
        env = make_env()
        env.claim("s1")
        env.runtime.post_set_spec(SPEC_PLAIN)
        snapshot_where(env, lambda s: s.spec == SPEC_PLAIN)
        # Eight bytes: two 4-byte frames for SPEC_PLAIN, one 8-byte frame for SPEC_WIDE.
        env.deliver("s1", plain(1) + plain(2))
        snapshot_where(env, lambda s: s.total == 2)
        env.runtime.post_set_spec(SPEC_WIDE)
        snapshot = snapshot_where(env, lambda s: s.spec == SPEC_WIDE)
        assert snapshot.total == 1  # the same bytes, split differently, numbered from 0
        stored, cells = env.read_cells(0)
        assert stored.index == 0
        assert cells == [1.0, 0.0, 2.0, 0.0]  # the values read by the new spec
        assert stored.timestamp_ns == snapshot.latest_timestamp_ns

    def test_set_spec_renumbers_without_new_data(self) -> None:
        env = make_env()
        env.claim("s1")
        env.runtime.post_set_spec(SPEC)
        snapshot_where(env, lambda s: s.spec == SPEC)
        env.deliver("s1", frame(1) + frame(2))
        snapshot_where(env, lambda s: s.total == 2)
        env.runtime.post_set_spec(SPEC_U16)
        snapshot_where(env, lambda s: s.spec == SPEC_U16)
        stored, _layout = env.runtime.read_frame(0)
        assert stored is not None and stored.index == 0
        assert env.current_snapshot().total == 2  # the same bytes, split the same way

    def test_a_frame_spec_that_applies_clears_the_last_failure(self) -> None:
        # ``HeatmapSnapshot.error`` is kept until the next action succeeds.
        env = make_env()
        env.claim("s1")
        env.runtime.post_set_spec(SPEC_PLAIN)
        snapshot_where(env, lambda s: s.spec == SPEC_PLAIN)
        env.deliver("s1", plain(1) + plain(2))
        snapshot_where(env, lambda s: s.total == 2)
        assert env.serial is not None
        env.serial.emit_changed(
            SourceInfo("s1", SourceKind.SERIAL, "dev", is_open=False, error="设备已拔出")
        )
        snapshot_where(env, lambda s: s.error == "设备已拔出")
        before = env.current_snapshot().revision
        env.runtime.post_set_spec(SPEC_PLAIN)  # applied again: the same bytes, the same frames
        snapshot = snapshot_where(
            env, lambda s: s.revision > before and s.spec == SPEC_PLAIN and s.error is None
        )
        assert snapshot.total == 2

    def test_clear_forgets_the_frames_and_keeps_the_source(self) -> None:
        env = make_env()
        env.claim("s1")
        env.runtime.post_set_spec(SPEC_PLAIN)
        snapshot_where(env, lambda s: s.spec == SPEC_PLAIN)
        env.deliver("s1", plain(1) + plain(2))
        snapshot_where(env, lambda s: s.total == 2)
        before = env.current_snapshot().revision
        env.runtime.post_clear()
        snapshot = snapshot_where(env, lambda s: s.revision > before and s.total == 0)
        assert snapshot.source is not None and snapshot.source.source_id == "s1"
        assert snapshot.error is None
        assert env.runtime.read_frame(0) == (None, None)
        env.deliver("s1", plain(9))
        snapshot_where(env, lambda s: s.total == 1)  # the stream starts again at 0
        stored, _cells = env.read_cells(0)
        assert stored.index == 0

    def test_a_new_source_renumbers_from_zero(self) -> None:
        env = make_env()
        env.runtime.post_set_spec(SPEC_PLAIN)
        snapshot_where(env, lambda s: s.spec == SPEC_PLAIN)
        env.claim("s1")
        env.deliver("s1", plain(1) + plain(2))
        snapshot_where(env, lambda s: s.total == 2)
        env.claim("s2")
        env.deliver("s2", plain(7))
        snapshot = snapshot_where(
            env, lambda s: s.source is not None and s.source.source_id == "s2" and s.total == 1
        )
        assert snapshot.first_index == 0
        stored, _cells = env.read_cells(0)
        assert stored.index == 0 and stored.data == plain(7)


class TestSnapshotBeforeNotice:
    """After a restart of the numbering the snapshot must arrive before the notice."""

    def _restart_order(self, env: Env, restart) -> list[str]:
        env.claim("s1")
        env.runtime.post_set_spec(SPEC_PLAIN)
        snapshot_where(env, lambda s: s.spec == SPEC_PLAIN and s.total == 0)
        env.deliver("s1", plain(1) + plain(2))
        snapshot_where(env, lambda s: s.total == 2)
        env.listener.clear()
        restart()
        env.drained()
        env.deliver("s1", plain(3) + plain(4))
        env.listener.wait_for(lambda rec: len(rec.notices()) >= 1)
        events = env.listener.events()
        kinds = [kind for kind, _payload, _at in events]
        assert "frames" in kinds, kinds
        first_notice_at = kinds.index("frames")
        # The snapshot that says "renumbered" precedes the first notice of the
        # new numbering; the notice starts at frame 0 again.
        assert "snapshot" in kinds[:first_notice_at], kinds
        assert events[first_notice_at][1].first_index == 0
        return kinds

    def test_after_a_set_spec(self) -> None:
        env = make_env(notice_interval_s=0.0)
        # The rebuild re-split the retained 8 bytes into two uint16 pairs; the
        # two chunks delivered after it make four.
        kinds = self._restart_order(env, lambda: env.runtime.post_set_spec(SPEC_PLAIN_U16))
        assert "snapshot" in kinds[: kinds.index("frames")]

    def test_after_a_clear(self) -> None:
        env = make_env(notice_interval_s=0.0)
        kinds = self._restart_order(env, env.runtime.post_clear)
        assert "snapshot" in kinds[: kinds.index("frames")]


# ---- source switches and info events ------------------------------------------------------


class TestSourceSwitch:
    def test_the_switch_snapshot_precedes_the_frames_of_the_new_source(self) -> None:
        env = make_env()
        env.claim("s1")
        env.runtime.post_set_spec(SPEC)
        snapshot_where(env, lambda s: s.spec == SPEC)
        env.deliver("s1", frame(1) + frame(2))
        snapshot_where(env, lambda s: s.total == 2)
        env.runtime.claim_source(
            "s2", SourceInfo("s2", SourceKind.SERIAL, "device-b", is_open=True), owned=False
        )
        env.deliver("s2", frame(7))
        snapshot_where(env, lambda s: s.source is not None and s.total == 1)
        events = env.listener.events()
        switch_at = next(
            index
            for index, (kind, payload, _at) in enumerate(events)
            if kind == "snapshot"
            and payload.source is not None
            and payload.source.source_id == "s2"
        )
        assert events[switch_at][1].total == 0  # the reset snapshot arrives first
        notice_at = next(
            index
            for index, (kind, _payload, _at) in enumerate(events)
            if kind == "frames" and index > switch_at
        )
        assert events[notice_at][1].total == 1  # new numbering, announced after the snapshot

    def test_a_source_error_keeps_the_frames_readable(self) -> None:
        env = make_env()
        env.claim("s1")
        env.runtime.post_set_spec(SPEC_PLAIN)
        snapshot_where(env, lambda s: s.spec == SPEC_PLAIN)
        env.deliver("s1", plain(1) + plain(2))
        snapshot_where(env, lambda s: s.total == 2)
        assert env.serial is not None
        env.serial.emit_changed(
            SourceInfo("s1", SourceKind.SERIAL, "dev", is_open=False, error="设备已拔出")
        )
        snapshot = snapshot_where(env, lambda s: s.error == "设备已拔出")
        assert snapshot.total == 2
        assert env.runtime.read_frame(0) != (None, None)

    def test_a_source_closed_reports_the_sentence_and_keeps_the_frames(self) -> None:
        env = make_env()
        env.claim("s1")
        env.runtime.post_set_spec(SPEC)
        snapshot_where(env, lambda s: s.spec == SPEC)
        env.deliver("s1", frame(1) + frame(2))
        snapshot_where(env, lambda s: s.total == 2)
        assert env.serial is not None
        env.serial.emit_changed(SourceInfo("s1", SourceKind.SERIAL, "dev-x", is_open=False))
        snapshot = snapshot_where(env, lambda s: s.error == source_closed("dev-x"))
        assert snapshot.total == 2

    def test_the_sources_list_refreshes_after_on_source_changed(self) -> None:
        env = make_env()
        assert env.serial is not None
        info = env.serial.add_session("sess-a", display_name="/dev/cu.a")
        env.serial.emit_changed(info)
        snapshot_where(env, lambda s: any(item.source_id == "sess-a" for item in s.sources))
        assert any(item.source_id == "sess-a" for item in env.current_snapshot().sources)

    def test_an_event_of_another_session_leaves_the_current_source_alone(self) -> None:
        env = make_env()
        env.claim("s1")
        env.runtime.post_set_spec(SPEC_PLAIN)
        snapshot_where(env, lambda s: s.spec == SPEC_PLAIN)
        env.deliver("s1", plain(1))
        snapshot_where(env, lambda s: s.total == 1)
        assert env.serial is not None
        # Another session of the serial tool dies while s1 is being read. Taken
        # for ours, it would announce itself as the source and bring its error.
        env.serial.emit_changed(
            SourceInfo("s2", SourceKind.SERIAL, "s2", is_open=False, error="设备丢失")
        )
        env.deliver("s1", plain(2))
        snapshot = snapshot_where(env, lambda s: s.total == 2)
        assert snapshot.source.source_id == "s1" and snapshot.error is None

    def test_a_reopened_source_clears_the_stale_error(self) -> None:
        env = make_env()
        env.claim("s1", is_open=False)
        assert env.serial is not None
        env.serial.emit_changed(SourceInfo("s1", SourceKind.SERIAL, "s1", is_open=False, error="x"))
        snapshot_where(env, lambda s: s.error == "x")
        env.serial.emit_changed(SourceInfo("s1", SourceKind.SERIAL, "s1", is_open=True))
        snapshot_where(env, lambda s: s.error is None)


# ---- file loading ---------------------------------------------------------------------


class TestSourceSwitchHeldFrames:
    def test_detach_releases_the_last_held_frame(self) -> None:
        env = make_env(idle_flush_s=10.0)  # no idle release for the test
        env.claim("s1")
        env.runtime.post_set_spec(SPEC)
        snapshot_where(env, lambda s: s.spec == SPEC)
        env.deliver("s1", frame(1))
        env.drained()
        assert env.current_snapshot().total == 0  # held for a look-ahead that will not come
        env.runtime.post_detach()
        env.drained()
        snapshot = env.current_snapshot()
        assert snapshot.total == 1  # the stream ended: what arrived is a frame
        stored, _layout = env.runtime.read_frame(0)
        assert stored is not None

    def test_set_spec_releases_the_last_frame_of_an_idle_stream(self) -> None:
        env = make_env(idle_flush_s=0.05)
        env.claim("s1")
        env.runtime.post_set_spec(SPEC)
        snapshot_where(env, lambda s: s.spec == SPEC)
        env.deliver("s1", frame(1))
        snapshot_where(env, lambda s: s.total == 1)  # the idle flush released it
        env.runtime.post_set_spec(SPEC_U16)
        after = snapshot_where(env, lambda s: s.spec == SPEC_U16).revision
        # A *new* snapshot, not the one from before the re-split (which had the frame).
        snapshot = snapshot_where(env, lambda s: s.revision > after and s.total == 1, timeout_s=1.0)
        assert snapshot.total == 1  # the rebuild holds it again - and releases it again
        stored, _layout = env.runtime.read_frame(0)
        assert stored is not None

    def test_a_claim_installs_the_latest_report_at_once(self) -> None:
        # Before the worker applies the switch, a pull already reflects the
        # claim: a session reported failed must not read as "opening" there.
        env = make_env()
        release = park_the_worker(env)
        try:
            failed = SourceInfo("s1", SourceKind.SERIAL, "s1", is_open=False, error="设备已拔出")
            env.runtime.on_source_changed(failed)  # remembered at once, switch not applied yet
            env.runtime.claim_source(
                "s1", SourceInfo("s1", SourceKind.SERIAL, "s1", is_open=True), owned=True
            )
            snapshot = env.runtime.snapshot()
            assert snapshot.source is not None and snapshot.source.is_open is False
            assert snapshot.error == "设备已拔出"
        finally:
            release.set()
        env.drained()

    def test_a_failure_delivered_before_the_claim_is_not_lost(self) -> None:
        # The serial service may report an open failure before open_serial's
        # caller gets to claim the id; the claim must not overwrite that report.
        env = make_env()
        failed = SourceInfo("s1", SourceKind.SERIAL, "s1", is_open=False, error="设备已拔出")
        env.runtime.on_source_changed(failed)
        env.drained()  # processed while no such source was current: still remembered
        env.runtime.claim_source(
            "s1", SourceInfo("s1", SourceKind.SERIAL, "s1", is_open=True), owned=True
        )
        env.drained()
        snapshot = env.current_snapshot()
        assert snapshot.source is not None and snapshot.source.is_open is False
        assert snapshot.error == "设备已拔出"


class TestFileLoad:
    def test_frames_flow_during_the_load_and_loading_toggles(self) -> None:
        gate = threading.Event()

        def block_on_third_chunk(index: int) -> None:
            if index == 2:
                gate.wait(3.0)

        data = b"".join(plain(n) for n in range(30))  # 30 frames of four bytes
        env = make_env(files={"/data/a.bin": data}, chunk_size=8)
        env.files.on_chunk = block_on_third_chunk
        env.runtime.post_set_spec(SPEC_PLAIN)
        snapshot_where(env, lambda s: s.spec == SPEC_PLAIN)
        env.runtime.post_load("/data/a.bin")
        snapshot_where(env, lambda s: s.loading)
        loading = env.current_snapshot()
        assert loading.source is not None and loading.source.kind is SourceKind.FILE
        gate.set()
        snapshot_where(env, lambda s: s.total == 30)
        events = env.listener.events()
        loading_at = next(
            index
            for index, (kind, payload, _at) in enumerate(events)
            if kind == "snapshot" and payload.loading
        )
        notice_at = next(
            index for index, (kind, _payload, _at) in enumerate(events) if kind == "frames"
        )
        done_at = min(
            index
            for index, (kind, payload, _at) in enumerate(events)
            if kind == "snapshot" and not payload.loading and index > notice_at
        )
        assert loading_at < notice_at < done_at  # frames flowed while the file was read

    def test_a_file_is_read_to_its_last_frame(self) -> None:
        # One frame: unsynced, the decoder holds it back for a successor that
        # never comes - only the end of the file releases it.
        env = make_env(files={"/data/a.bin": frame(1)})
        env.runtime.post_set_spec(SPEC)
        snapshot_where(env, lambda s: s.spec == SPEC)
        env.runtime.post_load("/data/a.bin")
        snapshot = snapshot_where(env, lambda s: not s.loading and s.total == 1)
        assert snapshot.error is None
        assert env.read_cells(0)[1] == [1.0, 0.0, 0.0, 0.0]

    def test_a_file_missing_is_reported(self) -> None:
        env = make_env()
        env.runtime.post_load("/data/missing.bin")
        snapshot = snapshot_where(env, lambda s: s.error is not None)
        assert snapshot.loading is False
        assert "不存在" in (snapshot.error or "")

    def test_an_empty_file_is_reported(self) -> None:
        env = make_env(files={"/data/empty.bin": b""})
        env.runtime.post_load("/data/empty.bin")
        snapshot = snapshot_where(env, lambda s: "空" in (s.error or ""))
        assert snapshot.total == 0

    def test_an_oversized_file_is_refused_before_it_is_read(self) -> None:
        env = make_env(files={"/data/big.bin": plain(1) * 100}, max_file_bytes=16)
        env.runtime.post_load("/data/big.bin")
        snapshot = snapshot_where(env, lambda s: "过大" in (s.error or ""))
        assert snapshot.loading is False
        assert env.files.yielded_chunks == 0  # nothing was read

    def test_a_source_error_from_the_adapter_becomes_the_snapshot_error(self) -> None:
        env = make_env(files={"/data/x.bin": plain(1) * 10})
        env.files.fail_size = True
        env.runtime.post_load("/data/x.bin")
        snapshot_where(env, lambda s: s.error is not None)
        assert "size probe failed" in (env.current_snapshot().error or "")

    def test_a_read_error_becomes_the_snapshot_error(self) -> None:
        env = make_env(files={"/data/x.bin": plain(1) * 10})
        env.files.fail_read = True
        env.runtime.post_load("/data/x.bin")
        snapshot_where(env, lambda s: s.error is not None)
        assert "read failed" in (env.current_snapshot().error or "")

    def test_a_failure_in_the_middle_of_a_file_keeps_what_was_decoded(self) -> None:
        # Sixteen frames in, the read fails: the frames already decoded stay
        # readable, the failure is reported, and the load is over.
        env = make_env(files={"/data/x.bin": plain(1) * 64}, chunk_size=64)
        env.files.fail_after_chunks = 2  # two 64-byte chunks - two 8 x 8 frames - then the error
        env.runtime.post_load("/data/x.bin")
        snapshot = snapshot_where(env, lambda s: s.error is not None)
        assert "mid-file" in (snapshot.error or "")
        assert snapshot.loading is False
        assert snapshot.total == 2
        stored, _layout = env.runtime.read_frame(0)
        assert stored is not None

    def test_an_os_error_becomes_the_snapshot_error(self) -> None:
        env = make_env(files={"/data/x.bin": plain(1) * 10})
        env.files.fail_os = True
        env.runtime.post_load("/data/x.bin")
        snapshot_where(env, lambda s: s.error is not None)
        assert "disk error" in (env.current_snapshot().error or "")

    def test_a_switch_queued_ahead_skips_the_load_entirely(self) -> None:
        env = make_env(files={"/data/big.bin": plain(1) * 200})
        release = park_the_worker(env)
        env.runtime.post_load("/data/big.bin")
        env.runtime.claim_source(
            "s2", SourceInfo("s2", SourceKind.SERIAL, "s2", is_open=True), owned=False
        )
        release.set()
        snapshot_where(env, lambda s: s.source is not None and s.source.source_id == "s2")
        env.drained()
        assert env.files.yielded_chunks == 0  # the file was never opened

    def test_a_clear_queued_ahead_skips_the_load_entirely(self) -> None:
        env = make_env(files={"/data/big.bin": plain(1) * 200})
        release = park_the_worker(env)
        env.runtime.post_load("/data/big.bin")
        env.runtime.post_clear()
        release.set()
        env.drained()
        assert env.files.yielded_chunks == 0

    def test_a_failed_close_is_published_when_a_file_replaces_the_session(self) -> None:
        env = make_env(files={"/data/a.bin": plain(1)})
        env.serial.close_error = RuntimeError("driver refused")  # type: ignore[union-attr]
        env.claim("owned-1", owned=True)
        env.runtime.post_load("/data/a.bin")
        snapshot = snapshot_where(
            env, lambda s: s.source is not None and s.source.kind is SourceKind.FILE
        )
        assert snapshot.source is not None and snapshot.source.kind is SourceKind.FILE
        assert "关闭热图打开的串口会话失败" in (snapshot.error or "")
        assert "driver refused" in (snapshot.error or "")

    def test_a_load_is_cancelled_when_the_source_switches(self) -> None:
        gate = threading.Event()

        def block_on_fourth_chunk(index: int) -> None:
            if index == 3:
                gate.wait(3.0)

        env = make_env(files={"/data/big.bin": plain(1) * 200}, chunk_size=32)
        env.files.on_chunk = block_on_fourth_chunk
        env.runtime.post_load("/data/big.bin")
        snapshot_where(env, lambda s: s.loading)
        env.runtime.claim_source(
            "s9", SourceInfo("s9", SourceKind.SERIAL, "s9", is_open=True), owned=False
        )
        gate.set()
        snapshot = snapshot_where(
            env, lambda s: s.source is not None and s.source.source_id == "s9"
        )
        env.drained()
        assert snapshot.loading is False
        assert snapshot.error is None  # a clean cancellation, not a failure
        assert snapshot.total < 200  # the load stopped early
        assert env.files.yielded_chunks <= 4

    def test_a_detach_queued_during_a_load_stops_the_load_at_the_next_chunk(self) -> None:
        gate = threading.Event()

        def block_on_fourth_chunk(index: int) -> None:
            if index == 3:
                gate.wait(3.0)

        env = make_env(files={"/data/big.bin": plain(1) * 200}, chunk_size=32)
        env.files.on_chunk = block_on_fourth_chunk
        env.runtime.post_load("/data/big.bin")
        snapshot_where(env, lambda s: s.loading)
        env.runtime.post_detach()  # queued while the worker sits inside the load
        gate.set()
        snapshot_where(env, lambda s: s.source is None and not s.loading)
        env.drained()
        assert env.files.yielded_chunks <= 5  # the read stopped early: about 50 chunks
        assert env.current_snapshot().error is None  # stopping is not a failure
        assert env.current_snapshot().total > 0  # what was read before the stop stays

    def test_bytes_of_the_replaced_session_queued_behind_the_load_stay_out(
        self,
    ) -> None:
        env = make_env(files={"/data/a.bin": plain(100) + plain(101)})
        env.claim("s1")
        env.runtime.post_set_spec(SPEC_PLAIN)
        snapshot_where(env, lambda s: s.spec == SPEC_PLAIN)
        env.deliver("s1", plain(1))
        snapshot_where(env, lambda s: s.total == 1)
        release = park_the_worker(env)
        env.runtime.post_load("/data/a.bin")
        env.deliver("s1", plain(2))  # still the current session until the worker acts
        release.set()
        snapshot = snapshot_where(env, lambda s: not s.loading and s.total == 2)
        assert env.read_cells(0)[1] == [100.0, 0.0, 0.0, 0.0]
        assert env.read_cells(1)[1] == [101.0, 0.0, 0.0, 0.0]
        assert snapshot.source.kind is SourceKind.FILE


# ---- sessions the tool opened -----------------------------------------------------------


class TestOwnedSessions:
    """A session the tool asked for is closed as soon as the tool stops reading it."""

    def test_it_is_closed_when_another_session_replaces_it(self) -> None:
        env = make_env()
        env.runtime.claim_source("mine", SourceInfo("mine", SourceKind.SERIAL, "COM9"), owned=True)
        env.wait_source("mine")
        assert env.serial is not None
        env.serial.add_session("other")
        env.claim("other")
        env.drained()
        assert env.serial.closed == ["mine"]
        snapshot = env.current_snapshot()
        assert snapshot.owned is False and snapshot.error is None

    def test_it_is_closed_when_a_file_replaces_it(self) -> None:
        env = make_env(files={"/data/a.bin": plain(1) * 3})
        env.runtime.claim_source("mine", SourceInfo("mine", SourceKind.SERIAL, "COM9"), owned=True)
        env.wait_source("mine")
        env.runtime.post_set_spec(SPEC_PLAIN)
        snapshot_where(env, lambda s: s.spec == SPEC_PLAIN)
        env.runtime.post_load("/data/a.bin")
        snapshot_where(env, lambda s: not s.loading and s.total == 3)
        assert env.serial is not None
        assert env.serial.closed == ["mine"]

    def test_it_is_closed_at_detach(self) -> None:
        env = make_env()
        env.runtime.claim_source("mine", SourceInfo("mine", SourceKind.SERIAL, "COM9"), owned=True)
        env.wait_source("mine")
        env.runtime.post_detach()
        snapshot_where(env, lambda s: s.source is None)
        assert env.serial is not None
        assert env.serial.closed == ["mine"]
        snapshot = env.current_snapshot()
        assert snapshot.total == 0 and snapshot.owned is False

    def test_re_attaching_the_tools_own_session_keeps_it_owned(self) -> None:
        env = make_env()
        env.runtime.claim_source("mine", SourceInfo("mine", SourceKind.SERIAL, "COM9"), owned=True)
        env.wait_source("mine")
        env.claim("mine")  # the same id, now like any other session
        env.drained()
        assert env.current_snapshot().owned is True  # still ours: detach will close it
        env.runtime.post_detach()
        snapshot_where(env, lambda s: s.source is None)
        assert env.serial is not None
        assert env.serial.closed == ["mine"]

    def test_a_failed_close_is_published_not_only_logged(
        self, caplog: pytest.LogCaptureFixture
    ) -> None:
        env = make_env()
        env.runtime.claim_source("mine", SourceInfo("mine", SourceKind.SERIAL, "COM9"), owned=True)
        env.wait_source("mine")
        assert env.serial is not None
        env.serial.close_error = RuntimeError("driver refused")
        with caplog.at_level(logging.ERROR):
            env.runtime.post_detach()
        snapshot_where(env, lambda s: s.source is None)
        error = env.current_snapshot().error
        assert error is not None and "关闭热图打开的串口会话失败" in error
        assert "COM9" in error and "driver refused" in error
        assert any("关闭热图打开的串口会话失败" in record.getMessage() for record in caplog.records)

    def test_a_failed_close_of_a_replaced_session_is_published_with_the_new_source(
        self,
    ) -> None:
        env = make_env()
        env.runtime.claim_source("mine", SourceInfo("mine", SourceKind.SERIAL, "COM9"), owned=True)
        env.wait_source("mine")
        assert env.serial is not None
        env.serial.close_error = RuntimeError("driver refused")
        env.claim("other")
        env.drained()
        assert env.serial.closed == ["mine"]
        snapshot = env.current_snapshot()
        assert snapshot.source is not None and snapshot.source.source_id == "other"
        assert snapshot.error is not None and "关闭热图打开的串口会话失败" in snapshot.error

    def test_stop_hands_the_still_owned_session_to_take_releases(self) -> None:
        env = make_env()
        env.runtime.claim_source("mine", SourceInfo("mine", SourceKind.SERIAL, "COM9"), owned=True)
        env.wait_source("mine")
        assert env.runtime.stop(2.0) is True
        releases = env.runtime.take_releases()
        assert [(item.source_id, item.display_name) for item in releases] == [("mine", "COM9")]
        assert env.runtime.take_releases() == []  # handed over exactly once


# ---- listeners and shutdown -----------------------------------------------------------


class TestListenersAndStop:
    def test_a_raising_listener_does_not_stop_the_worker_or_the_others(self) -> None:
        env = make_env()
        failing = FailingListener()
        env.runtime.add_listener(failing)
        env.claim("s1")
        env.runtime.post_set_spec(SPEC_PLAIN)
        snapshot_where(env, lambda s: s.spec == SPEC_PLAIN)
        env.deliver("s1", plain(1) + plain(2))
        env.listener.wait_for(lambda rec: len(rec.notices()) >= 1)
        assert failing.calls >= 1
        env.deliver("s1", plain(3))  # the worker keeps delivering to the healthy listener
        wait_until(lambda: env.current_snapshot().total == 3)  # growth alone is no event

    def test_pending_source_changes_are_coalesced_per_session(self) -> None:
        # A long file load keeps the worker away from the queue: a hundred
        # events for one session must not be a hundred entries.
        env = make_env()
        release = park_the_worker(env)
        try:
            for _ in range(100):
                env.runtime.on_source_changed(
                    SourceInfo("s1", SourceKind.SERIAL, "s1", is_open=True)
                )
            assert len(env.runtime._pending_infos) == 1  # noqa: SLF001 - the newest wins
        finally:
            release.set()
        env.drained()
        wait_until(lambda: env.runtime._pending_infos == {})  # noqa: SLF001 - applied, cleared

    def test_stats_arrive_throttled_while_frames_arrive(self) -> None:
        env = make_env(stats_interval_s=0.05, notice_interval_s=0.05)
        env.claim("s1")
        env.runtime.post_set_spec(SPEC_PLAIN)
        snapshot_where(env, lambda s: s.spec == SPEC_PLAIN)
        for number in range(8):
            env.deliver("s1", plain(number))
            time.sleep(0.03)  # the stimulus: a slow device, not a synchronization sleep
        # The last stats event must already carry every fed frame: the stimulus is done then.
        env.listener.wait_for(
            lambda rec: len(rec.stats_events()) >= 2 and rec.stats_events()[-1].total == 8
        )
        times = [at for (kind, _payload, at) in env.listener.events() if kind == "stats"]
        gaps = [later - earlier for earlier, later in zip(times, times[1:], strict=False)]
        assert all(gap >= 0.035 * 1_000_000_000 for gap in gaps)
        last = env.listener.stats_events()[-1]
        assert last.total == 8 and last.skipped_bytes == 0

    def test_read_frame_refuses_bad_indices_and_answers_none_out_of_range(self) -> None:
        env = make_env()
        env.claim("s1")
        for bad in (-1, -100, True, 1.5, "0", None):
            with pytest.raises(ValueError):
                env.runtime.read_frame(bad)
        assert env.runtime.read_frame(0) == (None, None)

    def test_read_frame_hands_out_the_layout_that_split_the_frame(self) -> None:
        env = make_env()
        env.claim("s1")
        env.runtime.post_set_spec(SPEC)
        snapshot_where(env, lambda s: s.spec == SPEC)
        env.deliver("s1", frame(1) + frame(2))
        snapshot_where(env, lambda s: s.total == 2)
        stored, layout = env.runtime.read_frame(1)
        assert stored is not None and stored.index == 1
        assert (layout.rows, layout.cols, layout.cell_format) == (2, 2, "B")
        env.runtime.post_set_spec(SPEC_U16)
        snapshot_where(env, lambda s: s.spec == SPEC_U16)
        _stored, layout = env.runtime.read_frame(1)
        assert (layout.rows, layout.cols, layout.cell_format) == (2, 1, "H")

    def test_no_lock_is_held_while_a_listener_runs(self) -> None:
        """A listener is read back from another thread: nothing of the runtime's may block it.

        The runtime's lock is deliberately not re-entrant, so taking it around
        a callback deadlocks the worker at once. Should the lock ever become
        re-entrant, this is the test that still says so - and quickly.
        """
        env = make_env()
        env.claim("s1")
        blocked: list[str] = []

        class ReadingListener:
            def _read_back(self, where: str) -> None:
                done = threading.Event()

                def read() -> None:
                    env.runtime.snapshot()
                    env.runtime.read_frame(0)
                    done.set()

                threading.Thread(target=read, daemon=True).start()
                if not done.wait(1.0):  # the runtime's lock is held around this callback
                    blocked.append(where)

            def on_frames(self, notice) -> None:  # noqa: ANN001 - HeatmapListener
                self._read_back("frames")

            def on_snapshot(self, snapshot) -> None:  # noqa: ANN001 - HeatmapListener
                self._read_back("snapshot")

            def on_stats(self, snapshot) -> None:  # noqa: ANN001 - HeatmapListener
                self._read_back("stats")

        env.runtime.add_listener(ReadingListener())
        env.runtime.post_set_spec(SPEC_PLAIN)
        snapshot_where(env, lambda s: s.spec == SPEC_PLAIN)
        env.deliver("s1", plain(1), plain(2))
        snapshot_where(env, lambda s: s.total == 2)
        env.drained()
        assert blocked == []

    def test_the_serial_source_is_never_asked_anything_under_the_runtimes_lock(self) -> None:
        """The serial service calls its listeners holding its own lock.

        Were the runtime to call into it holding its own, each thread could be
        waiting for the other's. So while the worker talks to the serial source,
        another thread must still get the runtime's lock.
        """
        env = make_env()
        assert env.serial is not None
        env.claim("s1", owned=True)
        blocked: list[str] = []

        def guarded(name: str):  # noqa: ANN202 - a wrapper around a fake's method
            original = getattr(env.serial, name)

            def call(*args, **kwargs):  # noqa: ANN002, ANN003, ANN202 - passes through
                done = threading.Event()

                def read() -> None:
                    env.runtime.snapshot()
                    done.set()

                threading.Thread(target=read, daemon=True).start()
                if not done.wait(1.0):  # the runtime's lock is held around this call
                    blocked.append(name)
                return original(*args, **kwargs)

            return call

        for name in ("sessions", "close"):
            setattr(env.serial, name, guarded(name))
        env.claim("s2")  # releases s1: the worker closes it through the serial source
        env.runtime.refresh_sources()  # the worker asks the serial source for its sessions
        env.drained()
        assert env.serial.closed == ["s1"]  # both calls really happened
        assert blocked == []

    def test_bug_in_the_worker_is_contained(self, caplog: pytest.LogCaptureFixture) -> None:
        env = make_env()
        env.claim("s1")
        env.runtime.post_set_spec(SPEC_PLAIN)
        snapshot_where(env, lambda s: s.spec == SPEC_PLAIN)

        def explode() -> None:
            raise RuntimeError("poison command")

        with caplog.at_level(logging.ERROR):
            env.runtime.post(explode)
        snapshot_where(env, lambda s: s.error is not None and "poison command" in s.error)
        assert any("heatmap worker" in record.getMessage() for record in caplog.records)
        # The worker keeps serving commands afterwards.
        env.deliver("s1", plain(1))
        snapshot_where(env, lambda s: s.total == 1)

    def test_a_bug_during_ingest_does_not_kill_half_decoded_state(self) -> None:
        env = make_env()
        env.claim("s1")
        env.runtime.post_set_spec(SPEC_PLAIN)
        snapshot_where(env, lambda s: s.spec == SPEC_PLAIN)
        env.deliver("s1", plain(1))
        snapshot_where(env, lambda s: s.total == 1)

        class ExplodingChunk:
            source_id = "s1"
            timestamp_ns = 0

            @property
            def data(self) -> bytes:
                raise RuntimeError("bad chunk")

            def __len__(self) -> int:
                return 0

        env.runtime.on_chunks([ExplodingChunk()])  # type: ignore[list-item]
        snapshot_where(env, lambda s: s.error is not None and "bad chunk" in s.error)
        env.drained()
        env.deliver("s1", plain(2))
        snapshot_where(env, lambda s: s.total == 2)  # the worker went on
