"""End-to-end: scripted FakeProbeGateway -> service/runner -> listener batches.

Drives the whole LOAD -> PROCESS -> DISPLAY chain of one measurement with a
known byte stream (including a counter gap and a range switch) and asserts:
the delivered sample currents equal a directly-driven ``SampleConverter``, the
capture writer saw exactly the listener's batches, and the final capture
metadata matches the running statistics.
"""

from __future__ import annotations

import threading
from dataclasses import dataclass

import pytest

from egt.shared.clock import ManualClock
from egt.tools.ppk2.application.dtos import ProbeState, SampleBatch
from egt.tools.ppk2.application.service import Ppk2Service
from egt.tools.ppk2.domain.converter import SampleConverter
from egt.tools.ppk2.domain.model import CalibrationTable, MeasurementMode, SampleWord, counter_gap
from tests.support.fake_probe import (
    FakeCaptureRepository,
    FakeProbeGateway,
    RecordingProbeListener,
    encode_stream,
    wait_until,
)

PORT = "/dev/cu.fakeA"
VDD_MV = 3300
CAL = CalibrationTable()

_ACTIVE_SERVICES: list[Ppk2Service] = []


@pytest.fixture(autouse=True)
def _join_workers_after_each_test() -> None:
    """No probe worker may leak out of a test."""
    yield
    while _ACTIVE_SERVICES:
        service = _ACTIVE_SERVICES.pop()
        service.shutdown(2.0)


@dataclass
class Env:
    service: Ppk2Service
    gateway: FakeProbeGateway
    repo: FakeCaptureRepository
    listener: RecordingProbeListener
    clock: ManualClock


def make_env() -> Env:
    clock = ManualClock()
    gateway = FakeProbeGateway(clock=clock)
    repo = FakeCaptureRepository()
    service = Ppk2Service(gateway, repo, clock, stats_interval_s=0.05)
    listener = RecordingProbeListener()
    service.subscribe(listener)
    _ACTIVE_SERVICES.append(service)
    return Env(service, gateway, repo, listener, clock)


def run_measurement_until(env: Env, data: bytes, total_samples: int) -> None:
    env.service.connect(PORT)
    env.listener.wait_for_state(ProbeState.CONNECTED, 2.0)
    env.service.set_mode(MeasurementMode.AMPERE)
    wait_until(lambda: env.service.snapshot().mode is MeasurementMode.AMPERE)
    env.service.start_measurement()
    env.listener.wait_for_state(ProbeState.STREAMING, 2.0)
    env.gateway.script_stream(data)
    wait_until(lambda: env.service.snapshot().stats.n_samples >= total_samples)


def expected_currents(data: bytes, vdd_mv: int = VDD_MV) -> list[float]:
    """Ground truth: direct conversion with NaN placeholders at counter gaps."""
    converter = SampleConverter(CAL, vdd_mv)
    expected: list[float] = []
    previous: int | None = None
    for i in range(0, len(data) - len(data) % 4, 4):
        word = SampleWord.from_uint32(int.from_bytes(data[i : i + 4], "little"))
        gap = counter_gap(previous, word.counter)
        previous = word.counter
        expected.extend([float("nan")] * gap)
        expected.append(converter.convert(word))
    return expected


def assert_currents_equal(actual: list[float], expected: list[float]) -> None:
    assert len(actual) == len(expected)
    for a, b in zip(actual, expected, strict=False):
        if a != a:
            assert b != b  # NaN placeholders at identical positions
        else:
            assert a == pytest.approx(b, rel=1e-5, abs=1e-9)


def test_stream_delivered_to_the_listener_matches_direct_conversion() -> None:
    env = make_env()
    # Chunk 1: 100 samples, a range switch in the middle. Chunk 2: 20 samples
    # whose counter stalls first (counter 99 -> 40 = 4 lost samples).
    chunk1 = encode_stream(range(100), ranges=[0] * 50 + [1] * 50)
    chunk2 = encode_stream(range(100, 120), counters=[40 + i for i in range(20)])
    total = 100 + 4 + 20

    run_measurement_until(env, chunk1, 100)
    env.gateway.script_stream(chunk2)
    wait_until(lambda: env.service.snapshot().stats.n_samples == total)

    env.service.stop_measurement()
    env.listener.wait_for_state(ProbeState.CONNECTED, 2.0)

    # -- the display stream equals the ground truth term by term ---------------
    merged: list[float] = []
    batches: list[SampleBatch] = env.listener.batches()
    for batch in batches:
        merged.extend(batch.current_ua)
    assert_currents_equal(merged, expected_currents(chunk1 + chunk2))

    # -- batch continuity: start_index tiles the sample timeline ---------------
    expected_start = 0
    for batch in batches:
        assert batch.start_index == expected_start
        expected_start += len(batch)
    assert expected_start == total

    # -- the NaN placeholders sit exactly at the counter gap -------------------
    gap_start = 100
    nan_positions = [i for i, value in enumerate(merged) if value != value]
    assert nan_positions == list(range(gap_start, gap_start + 4))

    # -- capture saw exactly what the display saw, in stream order -------------
    writer = env.repo.last_writer
    assert writer is not None
    assert [len(b) for b in writer.appended] == [len(b) for b in batches]
    assert writer.finalize_calls == 1
    meta = writer.finalized_meta
    assert meta is not None
    assert meta.n_samples == total
    assert meta.missed_samples == 4
    assert meta.duration_s == pytest.approx(total / 100000.0, abs=1e-6)
    assert meta.mode == "AMPERE"
    assert meta.vdd_mv == 5000  # no set_vdd call in this scenario
    assert meta.hw_code == 45299
    assert meta.calibrated is False

    final = env.service.snapshot()
    assert final.stats.n_samples == total
    assert final.stats.missed_samples == 4
    # n_samples holds the 4 NaN placeholders too, so the share is 4 of 124 - the
    # verified ppk2_mcp definition (it was 4 of 128: the lost ones counted twice).
    assert final.stats.missed_ratio == pytest.approx(4 / total)
    assert final.capture_path == writer.finalized_path


def test_callbacks_all_arrive_on_the_worker_thread() -> None:
    env = make_env()
    run_measurement_until(env, encode_stream(range(50)), 50)
    env.service.stop_measurement()
    env.listener.wait_for_state(ProbeState.CONNECTED, 2.0)

    main_ident = threading.main_thread().ident
    # Samples and stats are worker-only; snapshots may additionally arrive on
    # the caller thread (the synchronous CONNECTING publish).
    sample_idents = {e.thread_ident for e in env.listener.events if e.kind == "samples"}
    assert sample_idents
    assert main_ident not in sample_idents
    for kind in ("samples", "stats"):
        idents = {e.thread_ident for e in env.listener.events if e.kind == kind}
        assert len(idents) == 1  # every event of a kind came from one thread
    snapshot_idents = {e.thread_ident for e in env.listener.events if e.kind == "snapshot"}
    assert snapshot_idents - {main_ident}  # worker published snapshots too


def test_set_vdd_mid_stream_changes_subsequent_conversion() -> None:
    env = make_env()
    chunk1 = encode_stream(range(40))
    run_measurement_until(env, chunk1, 40)

    # set_vdd is allowed while STREAMING; the runner applies it to the pipeline.
    env.service.set_vdd(2000)
    wait_until(lambda: env.service.snapshot().vdd_mv == 2000)

    chunk2 = encode_stream(range(100, 140), start_counter=40)
    env.gateway.script_stream(chunk2)
    wait_until(lambda: env.service.snapshot().stats.n_samples == 80)
    env.service.stop_measurement()
    env.listener.wait_for_state(ProbeState.CONNECTED, 2.0)

    batches = env.listener.batches()
    assert len(batches) >= 2
    after = []
    for batch in batches:
        if batch.start_index >= 40:
            after.extend(batch.current_ua)
    # The tail was converted with VDD 2000 mV (converter state carried over).
    converter = SampleConverter(CAL, VDD_MV)
    head_reference = [converter.convert(w) for w in _words(chunk1)]
    converter.update_vdd(2000)
    tail_reference = [converter.convert(w) for w in _words(chunk2)]
    head: list[float] = []
    for batch in batches:
        if batch.start_index < 40:
            head.extend(batch.current_ua)
    assert_currents_equal(head, head_reference)
    assert_currents_equal(after, tail_reference)


def _words(data: bytes) -> list[SampleWord]:
    return [
        SampleWord.from_uint32(int.from_bytes(data[i : i + 4], "little"))
        for i in range(0, len(data) - len(data) % 4, 4)
    ]
