"""PlotRuntime tests: one real worker thread, driven deterministically.

The fakes stand in for the serial tool's worker threads; every wait goes
through polling helpers (``RecordingListener.wait_for``, ``wait_until``) and
worker-pause events - never through fixed sleeps used as synchronization.
"""

from __future__ import annotations

import logging
import math
import threading
import time
from dataclasses import dataclass, field

import pytest

from egt.tools.plot.application.dtos import PlotSnapshot, RawChunk, SourceInfo, SourceKind
from egt.tools.plot.application.facade import READ_CHUNK_ROWS
from egt.tools.plot.application.messages import source_closed
from egt.tools.plot.application.runtime import PlotRuntime
from egt.tools.plot.domain.spec import ParseKind, ParserSpec

from .fakes import (
    FailingListener,
    FakeFileSource,
    FakeSerialSource,
    RecordingListener,
    wait_until,
)

_LINE = b"T=%d\n"


@dataclass
class Env:
    runtime: PlotRuntime
    serial: FakeSerialSource | None
    files: FakeFileSource
    listener: RecordingListener
    extra_listeners: list[object] = field(default_factory=list)

    def deliver(self, source_id: str, *parts: bytes) -> None:
        assert self.serial is not None
        self.serial.deliver_chunks(source_id, list(parts))

    def claim(
        self,
        source_id: str,
        *,
        is_open: bool = True,
        owned: bool = False,
        line_framed: bool = True,
    ) -> SourceInfo:
        """Attach to ``source_id`` (whole lines by default, as the serial tool frames them)."""
        info = SourceInfo(
            source_id, SourceKind.SERIAL, source_id, is_open=is_open, line_framed=line_framed
        )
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

    def current_snapshot(self) -> PlotSnapshot:
        return self.runtime.snapshot()


_ACTIVE_RUNTIMES: list[PlotRuntime] = []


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
    runtime = PlotRuntime(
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


def lines(count: int) -> bytes:
    return b"".join(_LINE % number for number in range(count))


def snapshot_where(env: Env, predicate, timeout_s: float = 2.0) -> PlotSnapshot:
    """Wait until some published snapshot satisfies ``predicate``; return the latest."""
    env.listener.wait_for(lambda rec: any(predicate(item) for item in rec.snapshots()), timeout_s)
    return env.current_snapshot()


def overflow_the_queue(env: Env, source_id: str) -> None:
    """Park the worker so a burst of three chunks hits the two-slot queue at once."""
    parked, release = threading.Event(), threading.Event()
    env.runtime.post(lambda: (parked.set(), release.wait(2.0)))
    assert parked.wait(1.0)
    env.deliver(source_id, _LINE % 1, _LINE % 2, _LINE % 3)
    release.set()
    snapshot_where(env, lambda s: s.parse.dropped_chunks == 1)


# ---- idle and events ----------------------------------------------------------------


class TestIdleWorker:
    def test_idle_worker_does_not_spin(self) -> None:
        env = make_env()
        env.drained()
        loops = env.runtime.loops
        time.sleep(0.5)  # the measurement window: an idle worker must not wake here
        assert env.runtime.loops - loops < 20

    def test_row_batch_arrives_quickly(self) -> None:
        env = make_env()
        env.claim("s1")
        started = time.monotonic()
        env.deliver("s1", b"T=1\nT=2\n")
        env.listener.wait_for(lambda rec: bool(rec.batches()))
        assert time.monotonic() - started < 0.4

    def test_initial_snapshot_is_empty(self) -> None:
        env = make_env()
        snapshot = env.runtime.snapshot()
        assert snapshot.revision == 0
        assert snapshot.source is None
        assert snapshot.rows == 0
        assert snapshot.sources == ()

    def test_stop_ends_the_thread(self) -> None:
        env = make_env()
        assert env.runtime.stop(2.0) is True


class TestIngest:
    def test_chunks_of_a_foreign_source_are_ignored_without_counting(self) -> None:
        env = make_env()
        env.claim("s1")
        env.deliver("other", b"T=1\n")
        env.drained()
        snapshot = env.current_snapshot()
        assert snapshot.rows == 0
        assert snapshot.parse.dropped_chunks == 0
        assert env.runtime.read_rows(0, 10) is None

    def test_ingest_overflow_drops_chunks_breaks_the_curve_keeps_indices(self) -> None:
        env = make_env(ingest_capacity=2)
        env.claim("s1")
        # Park the worker so the whole burst hits the bounded queue at once.
        parked, release = threading.Event(), threading.Event()
        env.runtime.post(lambda: (parked.set(), release.wait(2.0)))
        assert parked.wait(1.0)
        env.deliver("s1", _LINE % 1, _LINE % 2, _LINE % 3, _LINE % 4, _LINE % 5)
        release.set()
        snapshot_where(env, lambda s: s.rows == 2)
        assert env.current_snapshot().parse.dropped_chunks == 3
        # After the drop, the very next line is sacrificed to the resync.
        env.deliver("s1", _LINE % 7, _LINE % 8)
        wait_until(lambda: env.current_snapshot().rows == 4)  # row growth alone is no event
        batch = env.runtime.read_rows(0, 10)
        assert batch is not None and len(batch) == 4
        # the gap row keeps index 2 (the batch carries raw NaN, the reader maps it to None)
        values = list(batch.values[0])
        assert values[0] == 1.0 and values[1] == 2.0 and math.isnan(values[2]) and values[3] == 8.0
        assert env.current_snapshot().error is not None  # the drop is reported

    def test_a_series_past_the_stores_limit_is_not_kept_and_it_is_said(self) -> None:
        # A device that prints a new key on every line would otherwise open a
        # series per line, each a column over every row.
        env = make_env()
        env.claim("s1")
        env.deliver("s1", "".join(f"k{index}=1\n" for index in range(40)).encode())
        snapshot = snapshot_where(env, lambda s: s.rows == 40 and s.undrawn_values == 8)
        assert len(snapshot.series) == 32  # the store's limit; k32 .. k39 are not in it
        assert snapshot.error is not None and "曲线数量超过上限 32" in snapshot.error

    def test_the_dropped_chunk_count_starts_over_with_a_new_source(self) -> None:
        env = make_env(ingest_capacity=2)
        env.claim("s1")
        overflow_the_queue(env, "s1")
        env.claim("s2")
        env.deliver("s2", _LINE % 7)
        snapshot = snapshot_where(env, lambda s: s.source.source_id == "s2" and s.rows == 1)
        assert snapshot.parse.dropped_chunks == 0  # nothing of this stream was lost
        assert snapshot.error is None

    def test_the_dropped_chunk_count_starts_over_with_a_loaded_file(self) -> None:
        env = make_env(ingest_capacity=2, files={"/data/a.log": lines(3)})
        env.claim("s1")
        overflow_the_queue(env, "s1")
        env.runtime.post_load("/data/a.log", "utf-8")
        snapshot = snapshot_where(env, lambda s: not s.loading and s.rows == 3)
        assert snapshot.parse.dropped_chunks == 0 and snapshot.error is None

    def test_the_dropped_chunk_count_starts_over_with_a_clear(self) -> None:
        env = make_env(ingest_capacity=2)
        env.claim("s1")
        overflow_the_queue(env, "s1")
        before = env.current_snapshot().revision
        env.runtime.post_clear()
        snapshot = snapshot_where(env, lambda s: s.revision > before and s.rows == 0)
        assert snapshot.parse.dropped_chunks == 0 and snapshot.error is None

    def test_the_dropped_chunk_count_belongs_to_the_stream_not_to_the_source(self) -> None:
        # Re-parsing and detaching do not bring the lost bytes back: what this
        # stream lost stays counted until a new stream starts.
        env = make_env(ingest_capacity=2)
        env.claim("s1")
        overflow_the_queue(env, "s1")
        env.runtime.post_set_parser(ParserSpec(kind=ParseKind.KEY_VALUE))
        env.runtime.post_detach()
        env.drained()
        assert env.current_snapshot().parse.dropped_chunks == 1

    def test_binary_idle_flush_releases_the_held_back_frame(self) -> None:
        env = make_env(idle_flush_s=0.05, batch_interval_s=0.01)
        env.claim("s1")
        spec = ParserSpec.binary(frame_header_hex="AA 55", frame_length=4, field_format="H")
        env.runtime.post_set_parser(spec)
        snapshot_where(env, lambda s: s.parser.is_binary)
        frame = b"\xaa\x55" + (1).to_bytes(2, "little")
        env.deliver("s1", frame)
        env.drained()
        assert env.current_snapshot().rows == 0  # look-ahead holds the frame back
        snapshot_where(env, lambda s: s.rows == 1, timeout_s=1.0)


# ---- source switches and info events --------------------------------------------------


class TestIdleAfterFlush:
    def test_the_worker_comes_to_rest_with_half_a_frame_buffered(self) -> None:
        # After the idle flush released the last whole frame, the beginning of
        # the next one is all that is left: nothing more can come out until
        # more bytes arrive. Polling for it anyway was a full busy loop.
        spec = ParserSpec.binary(frame_header_hex="AA 55", frame_length=4, field_format="H")
        env = make_env(idle_flush_s=0.05)
        env.claim("s1")
        env.runtime.post_set_parser(spec)
        snapshot_where(env, lambda s: s.parser.kind is ParseKind.BINARY)
        env.deliver("s1", b"\xaa\x55\x01\x00" + b"\xaa\x55\x02")
        snapshot_where(env, lambda s: s.rows == 1)  # released by the idle flush
        time.sleep(0.1)
        loops = env.runtime.loops
        time.sleep(0.4)
        assert env.runtime.loops - loops < 5
        # The half frame is not lost: the rest of it completes it.
        env.deliver("s1", b"\x00")
        wait_until(lambda: env.current_snapshot().rows == 2)  # again after the idle flush


class TestSourceSwitch:
    def test_switch_resets_rows_and_the_snapshot_precedes_the_batches(self) -> None:
        env = make_env()
        env.claim("s1")
        env.deliver("s1", b"T=1\nT=2\n")
        snapshot_where(env, lambda s: s.rows == 2)
        info_b = SourceInfo("s2", SourceKind.SERIAL, "device-b", is_open=True, line_framed=True)
        env.runtime.claim_source("s2", info_b, owned=False)
        env.deliver("s2", b"T=7\n")  # accepted for the new source, after the reset
        snapshot_where(env, lambda s: s.source is not None and s.rows == 1)
        events = env.listener.events()
        switch_at = next(
            index
            for index, (kind, payload, _at) in enumerate(events)
            if kind == "snapshot"
            and payload.source is not None
            and payload.source.source_id == "s2"
        )
        assert events[switch_at][1].rows == 0  # the reset snapshot arrives first
        batch_at = next(
            index
            for index, (kind, payload, _at) in enumerate(events)
            if kind == "rows" and index > switch_at
        )
        assert events[batch_at][1].start_index == 0  # new numbering, announced before

    def test_source_error_keeps_the_rows(self) -> None:
        env = make_env()
        env.claim("s1")
        env.deliver("s1", b"T=1\nT=2\n")
        snapshot_where(env, lambda s: s.rows == 2)
        assert env.serial is not None
        env.serial.emit_changed(
            SourceInfo("s1", SourceKind.SERIAL, "dev", is_open=False, error="设备已拔出")
        )
        snapshot_where(env, lambda s: s.error == "设备已拔出")
        snapshot = env.current_snapshot()
        assert snapshot.rows == 2
        assert env.runtime.read_rows(0, 2) is not None

    def test_source_closed_reports_the_sentence_and_keeps_the_rows(self) -> None:
        env = make_env()
        env.claim("s1")
        env.deliver("s1", b"T=1\n")
        snapshot_where(env, lambda s: s.rows == 1)
        assert env.serial is not None
        env.serial.emit_changed(SourceInfo("s1", SourceKind.SERIAL, "dev-x", is_open=False))
        snapshot_where(env, lambda s: s.error == source_closed("dev-x"))
        assert env.current_snapshot().rows == 1

    def test_sources_list_refreshes_after_on_source_changed(self) -> None:
        env = make_env()
        assert env.serial is not None
        info = env.serial.add_session("sess-a", display_name="/dev/cu.a")
        env.serial.emit_changed(info)
        snapshot_where(env, lambda s: any(item.source_id == "sess-a" for item in s.sources))
        assert any(item.source_id == "sess-a" for item in env.current_snapshot().sources)

    def test_an_event_of_another_session_leaves_the_current_source_alone(self) -> None:
        env = make_env()
        env.claim("s1")
        env.deliver("s1", _LINE % 1)
        snapshot_where(env, lambda s: s.rows == 1)
        assert env.serial is not None
        # Another session of the serial tool dies while s1 is being read. Taken
        # for ours, it would announce itself as the source, bring its error and
        # switch the decoding of s1's bytes to its encoding.
        env.serial.emit_changed(
            SourceInfo(
                "s2",
                SourceKind.SERIAL,
                "s2",
                is_open=False,
                encoding="latin-1",
                error="设备丢失",
            )
        )
        env.deliver("s1", _LINE % 2)
        snapshot = snapshot_where(env, lambda s: s.rows == 2)
        assert snapshot.source.source_id == "s1" and snapshot.error is None
        assert tuple(stats.name for stats in snapshot.series) == ("T",)

    def test_reopened_source_clears_the_stale_error(self) -> None:
        env = make_env()
        env.claim("s1", is_open=False)
        assert env.serial is not None
        env.serial.emit_changed(SourceInfo("s1", SourceKind.SERIAL, "s1", is_open=False, error="x"))
        snapshot_where(env, lambda s: s.error == "x")
        env.serial.emit_changed(SourceInfo("s1", SourceKind.SERIAL, "s1", is_open=True))
        snapshot_where(env, lambda s: s.error is None)


# ---- file loading ---------------------------------------------------------------------


class TestFileLoad:
    def test_rows_flow_during_the_load_and_loading_toggles(self) -> None:
        gate = threading.Event()

        def block_on_third_chunk(index: int) -> None:
            if index == 2:
                gate.wait(3.0)

        env = make_env(files={"/data/a.log": lines(30)}, chunk_size=8)
        env.files.on_chunk = block_on_third_chunk
        env.runtime.post_load("/data/a.log", "utf-8")
        snapshot_where(env, lambda s: s.loading)
        loading = env.current_snapshot()
        assert loading.source is not None and loading.source.kind is SourceKind.FILE
        gate.set()
        snapshot_where(env, lambda s: s.rows == 30)
        events = env.listener.events()
        loading_at = next(
            index
            for index, (kind, payload, _at) in enumerate(events)
            if kind == "snapshot" and payload.loading
        )
        rows_at = next(
            index for index, (kind, _payload, _at) in enumerate(events) if kind == "rows"
        )
        done_at = min(
            index
            for index, (kind, payload, _at) in enumerate(events)
            if kind == "snapshot" and not payload.loading and index > rows_at
        )
        assert loading_at < rows_at < done_at  # batches flowed while the file was read

    def test_file_not_found_is_reported(self) -> None:
        env = make_env()
        env.runtime.post_load("/data/missing.log", "utf-8")
        snapshot_where(env, lambda s: s.error is not None)
        snapshot = env.current_snapshot()
        assert snapshot.loading is False
        assert "不存在" in (snapshot.error or "")

    def test_empty_file_is_reported(self) -> None:
        env = make_env(files={"/data/empty.log": b""})
        env.runtime.post_load("/data/empty.log", "utf-8")
        snapshot_where(env, lambda s: "空" in (s.error or ""))
        assert env.current_snapshot().rows == 0

    def test_oversized_file_is_reported(self) -> None:
        env = make_env(files={"/data/big.log": lines(100)}, max_file_bytes=16)
        env.runtime.post_load("/data/big.log", "utf-8")
        snapshot_where(env, lambda s: "过大" in (s.error or ""))

    def test_source_error_from_the_adapter_becomes_the_snapshot_error(self) -> None:
        env = make_env(files={"/data/x.log": lines(10)})
        env.files.fail_read = True
        env.runtime.post_load("/data/x.log", "utf-8")
        snapshot_where(env, lambda s: s.error is not None)
        assert "read failed" in (env.current_snapshot().error or "")

    def test_os_error_becomes_the_snapshot_error(self) -> None:
        env = make_env(files={"/data/x.log": lines(10)})
        env.files.fail_os = True
        env.runtime.post_load("/data/x.log", "utf-8")
        snapshot_where(env, lambda s: s.error is not None)
        assert "disk error" in (env.current_snapshot().error or "")

    def test_bytes_of_the_replaced_session_queued_behind_the_load_stay_out_of_the_file(
        self,
    ) -> None:
        env = make_env(files={"/data/a.log": b"T=100\nT=101\n"})
        env.claim("s1")
        env.deliver("s1", b"T=1\n")
        snapshot_where(env, lambda s: s.rows == 1)
        parked, release = threading.Event(), threading.Event()
        env.runtime.post(lambda: (parked.set(), release.wait(5.0)))
        assert parked.wait(1.0)
        env.runtime.post_load("/data/a.log", "utf-8")
        env.deliver("s1", b"T=2\n")  # still the current session until the worker acts
        release.set()
        snapshot_where(env, lambda s: not s.loading and s.rows == 2)
        batch = env.runtime.read_rows(0, 10)
        assert batch is not None and list(batch.values[0]) == [100.0, 101.0]

    def test_other_sessions_data_never_crowds_the_ingest_queue(self) -> None:
        # Every other open session streams through on_chunks as well. Turned
        # away only when the worker gets to them, they would fill the bounded
        # queue and push out the bytes of the source actually read.
        env = make_env(ingest_capacity=2)
        env.claim("s1")
        parked, release = threading.Event(), threading.Event()
        env.runtime.post(lambda: (parked.set(), release.wait(5.0)))
        assert parked.wait(1.0)
        env.deliver("s2", b"T=1\n", b"T=2\n", b"T=3\n")  # another session, streaming
        env.deliver("s1", b"T=4\n", b"T=5\n")  # ours: the queue must still have room
        release.set()
        snapshot_where(env, lambda s: s.rows == 2)
        snapshot = env.current_snapshot()
        assert snapshot.parse.dropped_chunks == 0 and snapshot.error is None
        batch = env.runtime.read_rows(0, 10)
        assert batch is not None and list(batch.values[0]) == [4.0, 5.0]

    def test_an_overflow_of_a_detached_session_leaves_no_hole_and_no_notice(self) -> None:
        env = make_env(ingest_capacity=2)
        env.claim("s1")
        env.deliver("s1", b"T=1\n")
        snapshot_where(env, lambda s: s.rows == 1)
        parked, release = threading.Event(), threading.Event()
        env.runtime.post(lambda: (parked.set(), release.wait(5.0)))
        assert parked.wait(1.0)
        env.runtime.post_detach()
        env.deliver("s1", b"T=2\n", b"T=3\n", b"T=4\n", b"T=5\n")  # two fit, two are dropped
        release.set()
        snapshot_where(env, lambda s: s.source is None)
        env.drained()
        snapshot = env.current_snapshot()
        assert snapshot.parse.dropped_chunks == 0  # a stream nobody reads cannot overflow
        assert snapshot.error is None
        assert snapshot.rows == 1

    def test_bytes_queued_behind_a_detach_are_not_parsed(self) -> None:
        env = make_env()
        env.claim("s1")
        env.deliver("s1", b"T=1\n")
        snapshot_where(env, lambda s: s.rows == 1)
        parked, release = threading.Event(), threading.Event()
        env.runtime.post(lambda: (parked.set(), release.wait(5.0)))
        assert parked.wait(1.0)
        env.runtime.post_detach()
        env.deliver("s1", b"T=2\n")
        release.set()
        snapshot_where(env, lambda s: s.source is None)
        env.drained()
        assert env.current_snapshot().rows == 1  # only what arrived before the detach

    def test_the_last_line_without_a_terminator_is_loaded(self) -> None:
        env = make_env(files={"/data/a.log": b"T=0\nT=1\nT=2"})  # no newline at the end
        env.runtime.post_load("/data/a.log", "utf-8")
        snapshot_where(env, lambda s: not s.loading and s.rows == 3)
        assert env.current_snapshot().error is None

    def test_the_last_line_survives_a_rebuild(self) -> None:
        env = make_env(files={"/data/a.log": b"T=0\nT=1\nT=2"})
        env.runtime.post_load("/data/a.log", "utf-8")
        snapshot_where(env, lambda s: not s.loading and s.rows == 3)
        env.runtime.post_set_parser(ParserSpec(kind=ParseKind.REGEX, pattern=r"T=(?P<T>\d+)"))
        snapshot_where(env, lambda s: s.parser.kind is ParseKind.REGEX and s.rows == 3)
        assert env.current_snapshot().error is None

    def test_the_last_frame_of_a_binary_file_is_loaded(self) -> None:
        spec = ParserSpec.binary(frame_header_hex="AA 55", frame_length=4, field_format="H")
        # One frame: unsynced, the decoder holds it back for a successor that
        # never comes - only the end of the file releases it.
        stream = b"\xaa\x55\x01\x00"
        env = make_env(files={"/data/a.bin": stream})
        env.runtime.post_load("/data/a.bin", "utf-8")
        snapshot_where(env, lambda s: not s.loading)
        env.runtime.post_set_parser(spec)  # a rebuild ends the stream the same way
        snapshot_where(env, lambda s: s.parser.kind is ParseKind.BINARY and s.rows == 1)

    def test_a_load_is_cancelled_when_the_source_switches(self) -> None:
        gate = threading.Event()

        def block_on_fourth_chunk(index: int) -> None:
            if index == 3:
                gate.wait(3.0)

        env = make_env(files={"/data/big.log": lines(200)}, chunk_size=32)
        env.files.on_chunk = block_on_fourth_chunk
        env.runtime.post_load("/data/big.log", "utf-8")
        snapshot_where(env, lambda s: s.loading)
        info = SourceInfo("s9", SourceKind.SERIAL, "s9", is_open=True)
        env.runtime.claim_source("s9", info, owned=False)  # bumps the generation
        gate.set()
        snapshot_where(env, lambda s: s.source is not None and s.source.source_id == "s9")
        env.drained()
        snapshot = env.current_snapshot()
        assert snapshot.loading is False
        assert snapshot.error is None  # a clean cancellation, not a failure
        assert snapshot.rows < 200  # the load stopped early
        assert env.files.yielded_chunks <= 4

    def test_a_detach_queued_during_a_load_stops_the_load_at_the_next_chunk(self) -> None:
        gate = threading.Event()

        def block_on_fourth_chunk(index: int) -> None:
            if index == 3:
                gate.wait(3.0)

        env = make_env(files={"/data/big.log": lines(200)}, chunk_size=32)
        env.files.on_chunk = block_on_fourth_chunk
        env.runtime.post_load("/data/big.log", "utf-8")
        snapshot_where(env, lambda s: s.loading)
        env.runtime.post_detach()  # queued while the worker sits inside the load
        gate.set()
        snapshot_where(env, lambda s: s.source is None and not s.loading)
        env.drained()
        assert env.files.yielded_chunks <= 5  # read on to the end: about 47 chunks
        assert env.current_snapshot().error is None  # stopping is not a failure


# ---- sessions the tool opened ----------------------------------------------------------


class TestParserMemoryAcrossSources:
    """A line parser remembers a header; the next source must not inherit it."""

    def test_a_switch_to_a_csv_session_with_another_header_takes_that_header(self) -> None:
        env = make_env()
        env.runtime.post_set_parser(ParserSpec(kind=ParseKind.DELIMITED))
        snapshot_where(env, lambda s: s.parser.kind is ParseKind.DELIMITED)
        env.claim("a")
        env.deliver("a", b"a1,a2\n1,2\n")
        snapshot_where(env, lambda s: s.rows == 1)
        env.claim("b")
        env.deliver("b", b"b1,b2\n3,4\n")
        snapshot_where(
            env, lambda s: s.source is not None and s.source.source_id == "b" and s.rows == 1
        )
        assert tuple(stats.name for stats in env.current_snapshot().series) == ("b1", "b2")
        assert env.current_snapshot().parse.unparsed == 0

    def test_a_second_file_is_loaded_with_its_own_header(self) -> None:
        env = make_env(files={"/data/a.csv": b"a1,a2\n1,2\n", "/data/b.csv": b"b1,b2\n3,4\n"})
        env.runtime.post_set_parser(ParserSpec(kind=ParseKind.DELIMITED))
        snapshot_where(env, lambda s: s.parser.kind is ParseKind.DELIMITED)
        env.runtime.post_load("/data/a.csv", "utf-8")
        snapshot_where(env, lambda s: not s.loading and s.rows == 1)
        first = env.current_snapshot().revision
        env.runtime.post_load("/data/b.csv", "utf-8")
        snapshot_where(env, lambda s: s.revision > first and not s.loading and s.rows == 1)
        snapshot = env.current_snapshot()
        assert tuple(stats.name for stats in snapshot.series) == ("b1", "b2")
        assert snapshot.parse.unparsed == 0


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
        env = make_env(files={"/data/a.log": lines(3)})
        env.runtime.claim_source("mine", SourceInfo("mine", SourceKind.SERIAL, "COM9"), owned=True)
        env.wait_source("mine")
        env.runtime.post_load("/data/a.log", "utf-8")
        snapshot_where(env, lambda s: not s.loading and s.rows == 3)
        assert env.serial is not None
        assert env.serial.closed == ["mine"]

    def test_re_attaching_the_tools_own_session_keeps_it_owned(self) -> None:
        env = make_env()
        mine = env.runtime.claim_source(
            "mine", SourceInfo("mine", SourceKind.SERIAL, "COM9"), owned=True
        )
        env.wait_source("mine")
        env.claim("mine")  # the same id, now like any other session
        env.drained()
        assert env.current_snapshot().owned is True  # still ours: detach will close it
        env.runtime.post_detach()
        snapshot_where(env, lambda s: s.source is None)
        assert env.serial is not None
        assert env.serial.closed == ["mine"]
        del mine

    def test_a_failed_close_is_published_not_only_logged(self) -> None:
        env = make_env()
        env.runtime.claim_source("mine", SourceInfo("mine", SourceKind.SERIAL, "COM9"), owned=True)
        env.wait_source("mine")
        assert env.serial is not None
        env.serial.close_error = RuntimeError("driver refused")
        env.runtime.post_detach()
        snapshot_where(env, lambda s: s.source is None)
        error = env.current_snapshot().error
        assert error is not None and "关闭绘图打开的串口会话失败" in error
        assert "COM9" in error and "driver refused" in error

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
        assert snapshot.error is not None and "关闭绘图打开的串口会话失败" in snapshot.error


# ---- set_parser / clear ---------------------------------------------------------------


class TestProcessingCommands:
    def test_a_chunk_framed_session_read_from_now_on_skips_its_first_partial_line(self) -> None:
        # Attached mid-stream, in chunks: what comes before the first terminator
        # is the tail of a line that began earlier - never parsed as a value,
        # neither live nor after a rebuild.
        env = make_env()
        env.claim("s1", line_framed=False)
        env.deliver("s1", b"T=1\nT=2\n")
        snapshot_where(env, lambda s: s.rows == 1)
        assert env.current_snapshot().parse.skipped_bytes == len(b"T=1")  # not the terminator
        batch = env.runtime.read_rows(0, 10)
        assert batch is not None and list(batch.values[0]) == [2.0]
        env.runtime.post_set_parser(ParserSpec(kind=ParseKind.REGEX, pattern=r"T=(?P<T>\d+)"))
        snapshot_where(env, lambda s: s.parser.kind is ParseKind.REGEX)
        batch = env.runtime.read_rows(0, 10)
        assert batch is not None
        assert batch.start_index == 0  # rows are numbered from 0 again
        assert list(batch.values[0]) == [2.0]  # the torn head was trimmed at the rebuild

    def test_a_torn_first_line_of_delimited_data_never_lands_in_the_wrong_columns(self) -> None:
        # "25.3,61.2" cut after the comma: the rest "61.2\n" would read as column 1.
        env = make_env()
        env.claim("s1", line_framed=False)
        env.deliver("s1", b"61.2\n25.3,61.2\n")
        snapshot_where(env, lambda s: s.rows == 1)
        batch = env.runtime.read_rows(0, 10)
        assert batch is not None
        assert list(batch.values[0]) == [25.3] and list(batch.values[1]) == [61.2]

    def test_after_a_rebuild_the_snapshot_precedes_the_rebuilt_rows_in_one_flush(self) -> None:
        # The display drops its copy when the snapshot says "renumbered"; the
        # rebuilt rows must not reach it first (they would be taken for rows
        # it already has). No batch interval: both go out in the same flush.
        env = make_env(batch_interval_s=0.0)
        env.claim("s1")
        env.deliver("s1", b"T=1\nT=2\n")
        snapshot_where(env, lambda s: s.rows == 2)
        env.listener.clear()
        env.runtime.post_set_parser(ParserSpec(kind=ParseKind.REGEX, pattern=r"T=(?P<T>\d+)"))
        env.drained()
        kinds = [kind for kind, _payload, _at in env.listener.events()]
        assert "rows" in kinds, kinds
        assert "snapshot" in kinds[: kinds.index("rows")]
        announced = next(
            payload for kind, payload, _at in env.listener.events() if kind == "snapshot"
        )
        assert announced.parser.kind is ParseKind.REGEX and announced.rows == 2

    def test_a_line_framed_session_keeps_its_first_line_and_so_does_a_rebuild(self) -> None:
        env = make_env()  # claim() models the serial tool's default framing: whole lines
        env.claim("s1")
        env.deliver("s1", b"T=1\nT=2\n")
        snapshot_where(env, lambda s: s.rows == 2)
        env.runtime.post_set_parser(ParserSpec(kind=ParseKind.REGEX, pattern=r"T=(?P<T>\d+)"))
        snapshot_where(env, lambda s: s.parser.kind is ParseKind.REGEX)
        batch = env.runtime.read_rows(0, 10)
        assert batch is not None and list(batch.values[0]) == [1.0, 2.0]

    def test_set_parser_keeps_everything_for_a_stream_seen_from_its_start(self) -> None:
        env = make_env()
        info = SourceInfo("s1", SourceKind.SERIAL, "s1", is_open=True)
        env.runtime.claim_source("s1", info, owned=False, stream_complete=True)
        env.wait_source("s1")
        env.deliver("s1", b"T=1\nT=2\n")
        snapshot_where(env, lambda s: s.rows == 2)
        env.runtime.post_set_parser(ParserSpec(kind=ParseKind.REGEX, pattern=r"T=(?P<T>\d+)"))
        snapshot_where(env, lambda s: s.parser.kind is ParseKind.REGEX)
        wait_until(lambda: env.current_snapshot().rows == 2)
        batch = env.runtime.read_rows(0, 10)
        assert batch is not None and batch.start_index == 0
        assert list(batch.values[0]) == [1.0, 2.0]

    def test_clear_forgets_rows_and_keeps_the_source(self) -> None:
        env = make_env()
        env.claim("s1")
        env.deliver("s1", b"T=1\nT=2\n")
        snapshot_where(env, lambda s: s.rows == 2)
        env.runtime.post_clear()
        snapshot_where(env, lambda s: s.rows == 0)
        snapshot = env.current_snapshot()
        assert snapshot.source is not None and snapshot.source.source_id == "s1"
        assert snapshot.error is None


# ---- listeners and shutdown -----------------------------------------------------------


class TestListenersAndStop:
    def test_a_raising_listener_does_not_stop_the_worker_or_the_others(self) -> None:
        env = make_env()
        failing = FailingListener()
        env.runtime.add_listener(failing)
        env.claim("s1")
        env.deliver("s1", b"T=1\nT=2\n")
        env.listener.wait_for(lambda rec: len(rec.batches()) >= 1)
        assert failing.calls >= 1
        env.deliver("s1", b"T=3\n")  # the worker keeps delivering to the healthy listener
        wait_until(lambda: env.current_snapshot().rows == 3)  # row growth alone is no event

    def test_stats_arrive_throttled_while_rows_arrive(self) -> None:
        env = make_env(stats_interval_s=0.05)
        env.claim("s1")
        for number in range(8):
            env.deliver("s1", _LINE % number)
            time.sleep(0.03)  # the stimulus: a slow device, not a synchronization sleep
        # The last stats event must already carry every fed row: the stimulus is done then.
        env.listener.wait_for(
            lambda rec: len(rec.stats_events()) >= 2 and rec.stats_events()[-1].rows == 8
        )
        times = [at for (kind, _payload, at) in env.listener.events() if kind == "stats"]
        gaps = [later - earlier for earlier, later in zip(times, times[1:], strict=False)]
        assert all(gap >= 0.035 * 1_000_000_000 for gap in gaps)
        last = env.listener.stats_events()[-1]
        assert last.rows >= 8
        assert last.series[0].minimum == 0.0
        assert last.series[0].maximum == 7.0
        assert last.series[0].last == 7.0

    def test_read_rows_caps_the_chunk_size(self) -> None:
        env = make_env()
        env.claim("s1")
        env.deliver("s1", lines(READ_CHUNK_ROWS + 50))
        snapshot_where(env, lambda s: s.rows == READ_CHUNK_ROWS + 50)
        first = env.runtime.read_rows(0, READ_CHUNK_ROWS + 50)
        assert first is not None and len(first) == READ_CHUNK_ROWS
        rest = env.runtime.read_rows(READ_CHUNK_ROWS, READ_CHUNK_ROWS + 50)
        assert rest is not None and len(rest) == 50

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
                    env.runtime.read_rows(0, 10)
                    done.set()

                threading.Thread(target=read, daemon=True).start()
                if not done.wait(1.0):  # the runtime's lock is held around this callback
                    blocked.append(where)

            def on_rows(self, batch) -> None:  # noqa: ANN001 - PlotListener
                self._read_back("rows")

            def on_snapshot(self, snapshot) -> None:  # noqa: ANN001 - PlotListener
                self._read_back("snapshot")

            def on_stats(self, snapshot) -> None:  # noqa: ANN001 - PlotListener
                self._read_back("stats")

        env.runtime.add_listener(ReadingListener())
        env.deliver("s1", _LINE % 1, _LINE % 2)
        snapshot_where(env, lambda s: s.rows == 2)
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

        def explode() -> None:
            raise RuntimeError("poison command")

        with caplog.at_level(logging.ERROR):
            env.runtime.post(explode)
        snapshot_where(env, lambda s: s.error is not None and "poison command" in s.error)
        assert any("plot worker" in record.getMessage() for record in caplog.records)
        # The worker keeps serving commands afterwards.
        env.deliver("s1", b"T=1\n")
        snapshot_where(env, lambda s: s.rows == 1)


def test_raw_chunk_len_matches_data() -> None:
    chunk = RawChunk("s", 5, b"abc")
    assert len(chunk) == 3
