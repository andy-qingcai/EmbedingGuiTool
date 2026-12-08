"""Ppk2Service tests: state machine, safety guards, capture lifecycle, failures.

Threading: the runner is a real thread, but the fake gateway + manual clock
make every observation deterministic - no fixed sleeps, only bounded polling
(``wait_until``) on real time. The autouse fixture shuts every service down so
no worker thread leaks between tests.
"""

from __future__ import annotations

import logging
import re
import threading
import time
from dataclasses import dataclass

import pytest

from egt.shared.clock import ManualClock
from egt.tools.ppk2.application.dtos import ProbeSnapshot, ProbeState
from egt.tools.ppk2.application.ports import CaptureError, GatewayError, GatewayErrorKind
from egt.tools.ppk2.application.service import Ppk2Service
from egt.tools.ppk2.domain.model import (
    ConfirmationRequired,
    InvalidSessionState,
    MeasurementMode,
    PowerStats,
)
from tests.support.fake_probe import (
    DEFAULT_IDENTITY,
    FailingProbeListener,
    FakeCaptureRepository,
    FakeProbeGateway,
    RecordingProbeListener,
    encode_stream,
    wait_until,
)

PORT = "/dev/cu.fakeA"
CAPTURE_ID_RE = re.compile(r"^cap_\d{8}_\d{6}_[0-9a-f]{6}$")

_ACTIVE_SERVICES: list[Ppk2Service] = []


@pytest.fixture(autouse=True)
def _join_workers_after_each_test() -> None:
    """No probe worker may leak out of a test (daemon threads idling forever)."""
    yield
    while _ACTIVE_SERVICES:
        service = _ACTIVE_SERVICES.pop()
        # A short npz budget too: a test that parked ``finalize`` must not hang the teardown.
        service.shutdown(2.0, finalize_timeout_s=2.0)


@dataclass
class Env:
    service: Ppk2Service
    gateway: FakeProbeGateway
    repo: FakeCaptureRepository | None
    listener: RecordingProbeListener
    clock: ManualClock


def make_env(
    *,
    capture: bool = True,
    fail_on_capture: str | None = None,
    fail_on_create: bool = False,
    stats_interval_s: float = 0.05,
) -> Env:
    clock = ManualClock()
    gateway = FakeProbeGateway(clock=clock)
    repo = None
    if capture:
        repo = FakeCaptureRepository(fail_on_create=fail_on_create, fail_on=fail_on_capture)
    service = Ppk2Service(
        gateway,
        repo,
        clock,
        stats_interval_s=stats_interval_s,
    )
    listener = RecordingProbeListener()
    service.subscribe(listener)
    _ACTIVE_SERVICES.append(service)
    return Env(service, gateway, repo, listener, clock)


def wait_connected(env: Env) -> None:
    env.service.connect(PORT)
    env.listener.wait_for_state(ProbeState.CONNECTED, 2.0)


def wait_snapshot(predicate, env: Env, timeout_s: float = 2.0) -> ProbeSnapshot:
    wait_until(lambda: predicate(env.service.snapshot()), timeout_s)
    return env.service.snapshot()


def script_and_wait_samples(env: Env, data: bytes, total_samples: int) -> None:
    """Script stream bytes and wait until the service has processed them all."""
    env.gateway.script_stream(data)
    wait_snapshot(lambda s: s.stats.n_samples >= total_samples, env)


def wait_command(env: Env, name: str, values=None, timeout_s: float = 2.0) -> list[object]:
    """Wait until the worker executed gateway command ``name`` (worker-side truth).

    ``values`` pins the exact recorded arguments; without it, one occurrence
    is enough.
    """
    if values is None:
        wait_until(lambda: name in env.gateway.command_names(), timeout_s)
    else:
        wait_until(lambda: env.gateway.commands_of(name) == values, timeout_s)
    return env.gateway.commands_of(name)


# ---- connection ---------------------------------------------------------------


class TestConnection:
    def test_connect_success_publishes_connecting_then_connected(self) -> None:
        env = make_env()
        env.service.connect(PORT)
        env.listener.wait_for_state(ProbeState.CONNECTED, 2.0)
        assert env.listener.states()[0] == "connecting"
        assert "connected" in env.listener.states()
        snapshot = env.service.snapshot()
        assert snapshot.state is ProbeState.CONNECTED
        assert snapshot.port == PORT
        assert snapshot.identity is DEFAULT_IDENTITY
        assert snapshot.is_calibrated is False
        assert env.gateway.command_names()[0] == "open"
        assert env.gateway.commands_of("open") == [PORT]

    def test_connect_failure_goes_to_error_and_allows_retry(self) -> None:
        env = make_env()
        env.gateway.open_error = GatewayError(GatewayErrorKind.OPEN_FAILED, "端口被占用")
        env.service.connect(PORT)
        env.listener.wait_for_state(ProbeState.ERROR, 2.0)
        snapshot = env.service.snapshot()
        assert snapshot.state is ProbeState.ERROR
        assert snapshot.error is not None
        assert snapshot.error.kind == "open_failed"
        assert "端口被占用" in snapshot.error.message
        # A retry from ERROR works: this time the fake device answers.
        env.gateway.open_error = None
        env.service.connect(PORT)
        env.listener.wait_for_state(ProbeState.CONNECTED, 2.0)
        assert env.service.snapshot().state is ProbeState.CONNECTED

    def test_connect_while_connected_is_rejected(self) -> None:
        env = make_env()
        wait_connected(env)
        with pytest.raises(InvalidSessionState):
            env.service.connect(PORT)

    def test_connect_after_shutdown_raises_runtime_error(self) -> None:
        env = make_env()
        env.service.shutdown(2.0)
        with pytest.raises(RuntimeError, match="服务已关闭"):
            env.service.connect(PORT)

    def test_shutdown_is_idempotent_and_joins_the_worker(self) -> None:
        env = make_env()
        thread = env.service._runner.thread
        env.service.shutdown(2.0)
        env.service.shutdown(2.0)  # second call is a no-op, not a crash
        assert thread is not None and not thread.is_alive()

    def test_disconnect_is_idempotent_and_closes_the_gateway(self) -> None:
        env = make_env()
        env.service.disconnect()  # disconnect while disconnected: no crash
        assert env.service.snapshot().state is ProbeState.DISCONNECTED
        wait_connected(env)
        env.service.disconnect()
        env.listener.wait_for_state(ProbeState.DISCONNECTED, 2.0)
        wait_until(lambda: env.gateway.close_calls >= 1)  # worker-side truth
        assert env.gateway.close_calls >= 1
        snapshot = env.service.snapshot()
        assert snapshot.state is ProbeState.DISCONNECTED
        assert snapshot.port is None
        assert snapshot.identity is None
        assert snapshot.dut_power is False  # configuration resets with the session

    def test_device_error_is_recoverable_via_disconnect_and_reconnect(self) -> None:
        env = make_env()
        wait_connected(env)
        env.gateway.close()  # simulated unplug behind the runner's back
        env.service.set_mode(MeasurementMode.AMPERE)
        env.service.start_measurement()
        # The stream is dead: the first read raises DEVICE_LOST -> ERROR.
        env.listener.wait_for_state(ProbeState.ERROR, 2.0)
        snapshot = env.service.snapshot()
        assert snapshot.error is not None
        assert snapshot.error.kind == "device_lost"
        env.service.disconnect()
        env.listener.wait_for_state(ProbeState.DISCONNECTED, 2.0)
        env.service.connect(PORT)
        env.listener.wait_for_state(ProbeState.CONNECTED, 2.0)


class TestShutdownWhileLive:
    """``shutdown`` promises "stop measuring, close the probe" from every state.

    It is the application's quit path. A measurement still streaming when it
    runs is the one that loses its npz if the worker simply walks out: the
    spool stays unpromoted, the port stays open and the device keeps streaming.
    """

    def _measure(self, env: Env, samples: int = 4) -> None:
        wait_connected(env)
        env.service.set_mode(MeasurementMode.AMPERE)
        env.service.start_measurement()
        env.listener.wait_for_state(ProbeState.STREAMING, 2.0)
        script_and_wait_samples(env, encode_stream(list(range(100, 100 + samples))), samples)

    def test_shutdown_while_measuring_finalises_the_capture_and_closes_the_probe(self) -> None:
        env = make_env()
        self._measure(env)
        env.service.shutdown(2.0)
        writer = env.repo.last_writer
        assert writer is not None
        assert writer.finalize_calls == 1 and writer.abort_calls == 0
        assert env.gateway.stop_stream_calls == 1
        assert env.gateway.close_calls == 1
        assert env.gateway.is_connected is False
        final = env.service.snapshot()
        assert final.state is ProbeState.DISCONNECTED
        assert final.capture_active is False
        assert final.port is None and final.identity is None
        assert final.stats.n_samples == 4
        # the measurement's deliverable is still reported to whoever asks after the fact
        assert final.capture_path == writer.finalized_path

    def test_the_final_state_reaches_the_listeners(self) -> None:
        env = make_env()
        self._measure(env)
        env.service.shutdown(2.0)
        assert env.listener.states()[-1] == "disconnected"
        assert env.listener.latest_snapshot().capture_path is not None

    def test_shutdown_while_connected_closes_the_probe_and_forgets_the_session(self) -> None:
        env = make_env()
        wait_connected(env)
        env.service.set_mode(MeasurementMode.AMPERE)
        env.service.shutdown(2.0)
        assert env.gateway.close_calls == 1 and env.gateway.is_connected is False
        final = env.service.snapshot()
        assert final.state is ProbeState.DISCONNECTED
        assert final.port is None and final.identity is None and final.mode is None

    def test_shutdown_keeps_saying_the_supply_may_persist(self) -> None:
        env = make_env()
        wait_connected(env)
        env.service.set_dut_power(True, confirmed=True)
        wait_command(env, "set_dut_power", [True])
        env.service.shutdown(2.0)
        final = env.service.snapshot()
        assert final.state is ProbeState.DISCONNECTED
        assert final.dut_power is False
        assert final.dut_power_may_persist is True  # closing the port never cut the output

    def test_shutdown_waits_for_a_long_capture_to_be_written(self) -> None:
        env = make_env()
        self._measure(env)
        writer = env.repo.last_writer
        assert writer is not None
        gate = threading.Event()
        writer.finalize_gate = gate
        done = threading.Event()

        def quit_application() -> None:
            env.service.shutdown(0.2)
            done.set()

        threading.Thread(target=quit_application, daemon=True).start()
        wait_until(lambda: writer.finalize_calls == 1, 2.0)  # the worker is inside finalize
        assert not done.wait(0.6)  # well past the 0.2 s timeout: the npz write is awaited
        gate.set()
        assert done.wait(2.0)
        assert env.service.snapshot().capture_path == writer.finalized_path

    def test_shutdown_gives_up_on_a_capture_that_never_finishes_writing(
        self, caplog: pytest.LogCaptureFixture
    ) -> None:
        env = make_env()
        self._measure(env)
        writer = env.repo.last_writer
        assert writer is not None
        gate = threading.Event()
        writer.finalize_gate = gate
        try:
            with caplog.at_level(logging.WARNING, logger="egt.tools.ppk2"):
                env.service.shutdown(0.2, finalize_timeout_s=0.2)
            # Honest: the npz was not written, the snapshot does not pretend it
            # was, and the log says so.
            stuck = env.service.snapshot()
            assert stuck.capture_path is None
            assert stuck.capture_active is True
            assert "未完结" in " ".join(record.getMessage() for record in caplog.records)
        finally:
            gate.set()
            env.service._runner.join(2.0)
        assert env.service.snapshot().state is ProbeState.DISCONNECTED

    def test_shutdown_does_not_hang_on_a_worker_that_never_gets_to_the_close(self) -> None:
        env = make_env()
        gate = threading.Event()
        env.gateway.open_gate = gate  # the "device" parks the worker inside open()
        env.service.connect(PORT)
        started = time.monotonic()
        try:
            env.service.shutdown(0.2)
            assert time.monotonic() - started < 2.0
            assert env.service.snapshot().state is ProbeState.CONNECTING  # not faked as closed
        finally:
            gate.set()
        env.service._runner.join(2.0)
        # The close was queued all along: once the worker is free it still runs.
        assert env.gateway.is_connected is False
        assert env.service.snapshot().state is ProbeState.DISCONNECTED


class TestDiscoveryWhileMeasuring:
    """Discovery runs on the one thread that also reads the stream.

    Offered mid-measurement it would stop the reads for most of a second per
    candidate (the device buffer overflows: lost samples) - and probe ports
    with open + flush + 0x19 while a session is live.
    """

    def _measure(self, env: Env) -> None:
        wait_connected(env)
        env.service.set_mode(MeasurementMode.AMPERE)
        env.service.start_measurement()
        env.listener.wait_for_state(ProbeState.STREAMING, 2.0)

    def test_list_devices_is_refused_while_measuring(self) -> None:
        env = make_env()
        self._measure(env)
        with pytest.raises(InvalidSessionState, match="测量"):
            env.service.list_devices()
        assert env.service.snapshot().state is ProbeState.STREAMING  # the measurement is untouched
        # Let the worker drain everything that was queued before this point.
        env.service.stop_measurement()
        env.listener.wait_for_state(ProbeState.CONNECTED, 2.0)
        assert "discover" not in env.gateway.command_names()

    def test_list_devices_still_works_while_merely_connected(self) -> None:
        env = make_env()
        wait_connected(env)
        assert [info.device for info in env.service.list_devices()] == [
            "/dev/cu.fakeA",
            "/dev/cu.fakeB",
        ]
        assert env.service.snapshot().state is ProbeState.CONNECTED


# ---- configuration ------------------------------------------------------------


class TestConfiguration:
    def test_configuration_requires_connection(self) -> None:
        env = make_env()
        with pytest.raises(InvalidSessionState):
            env.service.set_mode(MeasurementMode.AMPERE)
        with pytest.raises(InvalidSessionState):
            env.service.set_source_voltage(3300, confirmed=True)
        with pytest.raises(InvalidSessionState):
            env.service.set_dut_power(True, confirmed=True)
        with pytest.raises(InvalidSessionState):
            env.service.set_resistor_range(2)
        with pytest.raises(InvalidSessionState):
            env.service.set_spike_filtering(False)
        with pytest.raises(InvalidSessionState):
            env.service.set_vdd(3300)
        assert env.gateway.commands == []  # nothing reached the device

    def test_set_mode_reaches_the_device_and_the_snapshot(self) -> None:
        env = make_env()
        wait_connected(env)
        env.service.set_mode(MeasurementMode.SOURCE)
        assert wait_command(env, "set_mode") == [MeasurementMode.SOURCE]
        snapshot = env.service.snapshot()
        assert snapshot.mode is MeasurementMode.SOURCE

    def test_set_resistor_range_validates_the_domain(self) -> None:
        env = make_env()
        wait_connected(env)
        with pytest.raises(ValueError):
            env.service.set_resistor_range(5)
        with pytest.raises(ValueError):
            env.service.set_resistor_range(-1)
        env.service.set_resistor_range(2)
        assert wait_command(env, "set_resistor_range") == [2]
        assert env.service.snapshot().resistor_range == 2

    def test_set_vdd_updates_the_conversion_estimate(self) -> None:
        env = make_env()
        wait_connected(env)
        env.service.set_vdd(2700)
        # set_vdd is a software-only state (it feeds the conversion): it never
        # issues a device command, and the snapshot reflects it deterministically.
        assert env.gateway.commands_of("set_vdd") == []
        assert env.service.snapshot().vdd_mv == 2700


# ---- hardware safety guards -----------------------------------------------------


class TestSafetyGuards:
    def test_dut_power_on_requires_confirmation(self) -> None:
        env = make_env()
        wait_connected(env)
        with pytest.raises(ConfirmationRequired, match="confirmed"):
            env.service.set_dut_power(True)
        assert env.gateway.commands_of("set_dut_power") == []  # nothing reached the device
        assert env.service.snapshot().dut_power is False

    def test_dut_power_on_with_confirmation_reaches_the_device(self) -> None:
        env = make_env()
        wait_connected(env)
        env.service.set_dut_power(True, confirmed=True)
        assert wait_command(env, "set_dut_power") == [True]
        assert env.service.snapshot().dut_power is True

    def test_dut_power_off_needs_no_confirmation(self) -> None:
        env = make_env()
        wait_connected(env)
        env.service.set_dut_power(True, confirmed=True)
        env.service.set_dut_power(False)  # powering off is safe
        assert wait_command(env, "set_dut_power", values=[True, False]) == [True, False]
        assert env.service.snapshot().dut_power is False

    def test_source_voltage_while_powered_requires_confirmation(self) -> None:
        env = make_env()
        wait_connected(env)
        env.service.set_dut_power(True, confirmed=True)
        wait_command(env, "set_dut_power")
        with pytest.raises(ConfirmationRequired, match="带电"):
            env.service.set_source_voltage(3300)
        assert env.gateway.commands_of("set_source_voltage") == []

    def test_source_voltage_with_confirmation_and_clamping(self) -> None:
        env = make_env()
        wait_connected(env)
        env.service.set_dut_power(True, confirmed=True)
        wait_command(env, "set_dut_power")
        env.service.set_source_voltage(9999, confirmed=True)  # clamped to 5000
        sent = wait_command(env, "set_source_voltage")
        assert sent == [5000]
        snapshot = env.service.snapshot()
        assert snapshot.source_mv == 5000
        assert snapshot.vdd_mv == 5000  # regulator voltage becomes the conversion VDD


# ---- measurement lifecycle -------------------------------------------------------


class TestMeasurementLifecycle:
    def test_start_requires_connection_and_mode(self) -> None:
        env = make_env()
        with pytest.raises(InvalidSessionState):
            env.service.start_measurement()  # disconnected
        wait_connected(env)
        with pytest.raises(InvalidSessionState):
            env.service.start_measurement()  # connected but no mode

    def test_source_mode_requires_a_voltage_before_starting(self) -> None:
        env = make_env()
        wait_connected(env)
        env.service.set_mode(MeasurementMode.SOURCE)
        wait_snapshot(lambda s: s.mode is MeasurementMode.SOURCE, env)
        with pytest.raises(InvalidSessionState):
            env.service.start_measurement()
        env.service.set_source_voltage(3300, confirmed=True)
        env.gateway.script_stream(encode_stream(range(10)))
        env.service.start_measurement()
        env.listener.wait_for_state(ProbeState.STREAMING, 2.0)
        assert env.service.snapshot().mode is MeasurementMode.SOURCE

    def test_start_without_repository_raises_capture_error(self) -> None:
        env = make_env(capture=False)
        wait_connected(env)
        env.service.set_mode(MeasurementMode.AMPERE)
        wait_snapshot(lambda s: s.mode is MeasurementMode.AMPERE, env)
        with pytest.raises(CaptureError, match="落盘不可用"):
            env.service.start_measurement()
        assert env.service.snapshot().state is ProbeState.CONNECTED

    def test_start_and_stop_produce_the_full_capture_meta(self) -> None:
        env = make_env()
        wait_connected(env)
        env.service.set_mode(MeasurementMode.AMPERE)
        wait_snapshot(lambda s: s.mode is MeasurementMode.AMPERE, env)
        env.service.set_vdd(3300)
        wait_snapshot(lambda s: s.vdd_mv == 3300, env)

        data = b"".join(
            encode_stream(range(40 * i, 40 * i + 40), start_counter=40 * i) for i in range(3)
        )
        env.gateway.script_stream(data)
        env.service.start_measurement()
        env.listener.wait_for_state(ProbeState.STREAMING, 2.0)
        assert env.gateway.start_stream_calls == 1
        snapshot = wait_snapshot(lambda s: s.stats.n_samples == 120, env)
        assert snapshot.capture_active is True
        assert snapshot.capture_id is not None
        assert CAPTURE_ID_RE.match(snapshot.capture_id or "")
        assert snapshot.capture_path is None  # not finalised yet

        env.service.stop_measurement()
        env.listener.wait_for_state(ProbeState.CONNECTED, 2.0)
        assert env.gateway.stop_stream_calls == 1
        writer = env.repo.last_writer
        assert writer is not None and writer.finalize_calls == 1
        meta = writer.finalized_meta
        assert meta is not None
        assert CAPTURE_ID_RE.match(meta.capture_id)
        assert meta.mode == "AMPERE"
        assert meta.vdd_mv == 3300
        assert meta.calibrated is False
        assert meta.hw_code == 45299
        assert meta.n_samples == 120
        assert meta.missed_samples == 0
        assert meta.duration_s == pytest.approx(120 / 100000.0, abs=1e-6)
        assert 0.0 < meta.sample_rate <= 100000.1  # measured rate, honestly bounded
        assert meta.started_at > 0

        final = env.service.snapshot()
        assert final.state is ProbeState.CONNECTED
        assert final.capture_path == writer.finalized_path
        assert final.capture_active is False
        assert final.stats.n_samples == 120
        assert final.stats.missed_samples == 0
        assert final.stats.duration_s == pytest.approx(120 / 100000.0, abs=1e-6)

    def test_stop_requires_streaming(self) -> None:
        env = make_env()
        wait_connected(env)
        with pytest.raises(InvalidSessionState):
            env.service.stop_measurement()

    def test_stats_events_are_throttled_but_delivered(self) -> None:
        env = make_env(stats_interval_s=0.05)
        wait_connected(env)
        env.service.set_mode(MeasurementMode.AMPERE)
        wait_snapshot(lambda s: s.mode is MeasurementMode.AMPERE, env)
        env.service.start_measurement()
        env.listener.wait_for_state(ProbeState.STREAMING, 2.0)
        script_and_wait_samples(env, encode_stream(range(200)), 200)
        assert len(env.listener.stats_snapshots()) >= 1
        stats = env.listener.stats_snapshots()[-1].stats
        assert stats.n_samples >= 200
        assert isinstance(stats, PowerStats)
        env.service.stop_measurement()
        env.listener.wait_for_state(ProbeState.CONNECTED, 2.0)

    def test_disconnect_while_streaming_stops_and_finalises(self) -> None:
        env = make_env()
        wait_connected(env)
        env.service.set_mode(MeasurementMode.AMPERE)
        wait_snapshot(lambda s: s.mode is MeasurementMode.AMPERE, env)
        env.gateway.script_stream(encode_stream(range(30)))
        env.service.start_measurement()
        env.listener.wait_for_state(ProbeState.STREAMING, 2.0)
        wait_snapshot(lambda s: s.stats.n_samples == 30, env)
        env.service.disconnect()
        env.listener.wait_for_state(ProbeState.DISCONNECTED, 2.0)
        writer = env.repo.last_writer
        assert writer is not None
        wait_until(lambda: writer.finalize_calls == 1)  # data got saved before close
        assert env.gateway.stop_stream_calls == 1
        wait_until(lambda: env.gateway.close_calls >= 1)
        assert env.service.snapshot().capture_active is False


# ---- failures ---------------------------------------------------------------------


class TestFailures:
    def test_capture_append_failure_stops_capture_but_not_the_measurement(self) -> None:
        env = make_env(fail_on_capture="append")
        wait_connected(env)
        env.service.set_mode(MeasurementMode.AMPERE)
        wait_snapshot(lambda s: s.mode is MeasurementMode.AMPERE, env)
        env.gateway.script_stream(encode_stream(range(20)))
        env.service.start_measurement()
        env.listener.wait_for_state(ProbeState.STREAMING, 2.0)
        wait_snapshot(lambda s: s.error is not None and s.error.kind == "capture_failed", env)
        writer = env.repo.last_writer
        assert writer is not None and writer.aborted

        # The measurement continues: more samples still arrive at the listener.
        # The second chunk keeps counter continuity (20 -> 59), so 20 + 40 = 60.
        env.gateway.script_stream(encode_stream(range(100, 140), start_counter=20))
        wait_snapshot(lambda s: s.stats.n_samples == 60, env)
        assert env.service.snapshot().state is ProbeState.STREAMING
        assert len(env.listener.batches()) >= 2

        env.service.stop_measurement()
        env.listener.wait_for_state(ProbeState.CONNECTED, 2.0)
        assert writer.finalize_calls == 0  # capture was abandoned, honestly
        assert env.service.snapshot().capture_path is None

    def test_a_capture_whose_metadata_cannot_be_handed_over_is_not_finalised(self) -> None:
        """Finalising without the measured facts would write an npz whose
        sample_rate is 0 and missed_samples is 0 - placeholders, in a file other
        tools read as true - and the pane would say "已保存"."""
        env = make_env(fail_on_capture="update_meta")
        wait_connected(env)
        env.service.set_mode(MeasurementMode.AMPERE)
        wait_snapshot(lambda s: s.mode is MeasurementMode.AMPERE, env)
        env.gateway.script_stream(encode_stream(range(20)))
        env.service.start_measurement()
        env.listener.wait_for_state(ProbeState.STREAMING, 2.0)
        wait_snapshot(lambda s: s.stats.n_samples == 20, env)
        env.service.stop_measurement()
        env.listener.wait_for_state(ProbeState.CONNECTED, 2.0)
        writer = env.repo.last_writer
        assert writer is not None
        assert writer.finalize_calls == 0  # no npz carrying known-wrong metadata
        assert writer.abort_calls == 1  # the spool stays: the 20 samples are recoverable
        snapshot = env.service.snapshot()
        assert snapshot.capture_path is None  # nothing claims the capture was saved
        assert snapshot.error is not None and snapshot.error.kind == "capture_failed"
        assert "元数据" in snapshot.error.message

    def test_read_failure_while_streaming_goes_to_error(self) -> None:
        env = make_env()
        wait_connected(env)
        env.service.set_mode(MeasurementMode.AMPERE)
        wait_snapshot(lambda s: s.mode is MeasurementMode.AMPERE, env)
        env.gateway.script_stream(encode_stream(range(10)))
        env.service.start_measurement()
        env.listener.wait_for_state(ProbeState.STREAMING, 2.0)
        wait_snapshot(lambda s: s.stats.n_samples == 10, env)
        env.gateway.fail_reads_after(
            0, GatewayError(GatewayErrorKind.DEVICE_LOST, "USB 已拔出")
        )
        env.listener.wait_for_state(ProbeState.ERROR, 2.0)
        snapshot = env.service.snapshot()
        assert snapshot.error is not None
        assert snapshot.error.kind == "device_lost"
        assert "USB 已拔出" in snapshot.error.message
        assert snapshot.capture_active is False
        assert not env.gateway.is_connected  # the runner closed the gateway

    def test_listener_exceptions_are_isolated(self) -> None:
        env = make_env()
        failing = FailingProbeListener()
        env.service.subscribe(failing)
        wait_connected(env)
        assert failing.calls >= 1  # snapshots keep flowing despite the failing listener
        env.service.set_mode(MeasurementMode.AMPERE)
        wait_snapshot(lambda s: s.mode is MeasurementMode.AMPERE, env)
        env.gateway.script_stream(encode_stream(range(10)))
        env.service.start_measurement()
        env.listener.wait_for_state(ProbeState.STREAMING, 2.0)
        wait_snapshot(lambda s: s.stats.n_samples == 10, env)
        env.service.stop_measurement()
        env.listener.wait_for_state(ProbeState.CONNECTED, 2.0)
        # The healthy listener received the full session, including samples.
        assert len(env.listener.batches()) >= 1

    def test_start_failure_when_capture_cannot_be_created(self) -> None:
        env = make_env(fail_on_create=True)
        wait_connected(env)
        env.service.set_mode(MeasurementMode.AMPERE)
        wait_snapshot(lambda s: s.mode is MeasurementMode.AMPERE, env)
        env.service.start_measurement()
        # The measurement does not start; the device stays connected.
        wait_snapshot(lambda s: s.error is not None and s.error.kind == "capture_failed", env)
        assert env.service.snapshot().state is ProbeState.CONNECTED
        assert env.gateway.start_stream_calls == 0

    def test_command_failure_is_a_device_error(self) -> None:
        env = make_env()
        wait_connected(env)
        env.gateway.fail_command(
            "set_mode", GatewayError(GatewayErrorKind.IO, "写入失败")
        )
        env.service.set_mode(MeasurementMode.AMPERE)
        env.listener.wait_for_state(ProbeState.ERROR, 2.0)
        snapshot = env.service.snapshot()
        assert snapshot.error is not None
        assert snapshot.error.kind == "io"
        assert not env.gateway.is_connected


# ---- discovery ---------------------------------------------------------------------


class TestDiscovery:
    def test_list_devices_returns_the_preset_ports(self) -> None:
        env = make_env()
        devices = env.service.list_devices()
        assert [d.device for d in devices] == ["/dev/cu.fakeA", "/dev/cu.fakeB"]

    def test_list_devices_runs_on_the_worker_thread(self) -> None:
        env = make_env()
        env.service.list_devices()
        discover_idents = {
            thread
            for thread, (name, _) in zip(
                env.gateway.command_threads, env.gateway.commands, strict=False
            )
            if name == "discover"
        }
        assert discover_idents  # discovery really ran through the gateway
        main_ident = threading.main_thread().ident
        assert main_ident not in discover_idents  # not on the caller's thread

    def test_list_devices_wraps_discovery_errors(self) -> None:
        env = make_env()
        env.gateway.discover_error = GatewayError(GatewayErrorKind.IO, "枚举失败")
        with pytest.raises(GatewayError):
            env.service.list_devices()


class TestDutPowerKnowledge:
    """What we claim about the DUT supply must be something we actually know.

    Closing the serial port does not cut the PPK2's output, and the device
    gives no acknowledgement beyond "the write did not fail" - so the service
    may never claim "unpowered" merely because it is disconnected.
    """

    def _powered(self, env: Env) -> None:
        wait_connected(env)
        env.service.set_dut_power(True, confirmed=True)
        assert wait_command(env, "set_dut_power") == [True]

    def test_power_can_be_toggled_while_measuring(self) -> None:
        """A boot profile is captured by measuring first and powering the DUT after."""
        env = make_env()
        wait_connected(env)
        env.service.set_mode(MeasurementMode.SOURCE)
        env.service.set_source_voltage(3000)
        env.service.start_measurement()
        env.listener.wait_for_state(ProbeState.STREAMING, 2.0)

        env.service.set_dut_power(True, confirmed=True)
        env.service.set_dut_power(False)
        assert wait_command(env, "set_dut_power", values=[True, False]) == [True, False]
        assert env.service.snapshot().state is ProbeState.STREAMING  # measurement untouched

    def test_power_control_still_needs_a_connection(self) -> None:
        env = make_env()
        with pytest.raises(InvalidSessionState):
            env.service.set_dut_power(True, confirmed=True)  # never connected
        env.gateway.open_error = GatewayError(GatewayErrorKind.OPEN_FAILED, "打不开")
        env.service.connect(PORT)
        env.listener.wait_for_state(ProbeState.ERROR, 2.0)
        with pytest.raises(InvalidSessionState):
            env.service.set_dut_power(True, confirmed=True)  # in ERROR
        assert env.gateway.commands_of("set_dut_power") == []  # nothing reached a device
        assert env.service.snapshot().dut_power is False

    def test_powering_on_while_measuring_still_needs_confirmation(self) -> None:
        env = make_env()
        wait_connected(env)
        env.service.set_mode(MeasurementMode.AMPERE)
        env.service.start_measurement()
        env.listener.wait_for_state(ProbeState.STREAMING, 2.0)
        with pytest.raises(ConfirmationRequired):
            env.service.set_dut_power(True)
        assert env.gateway.commands_of("set_dut_power") == []

    def test_disconnecting_while_powered_says_the_supply_may_persist(self) -> None:
        env = make_env()
        self._powered(env)
        env.service.disconnect()
        snapshot = env.service.snapshot()
        assert snapshot.state is ProbeState.DISCONNECTED
        assert snapshot.dut_power is False  # we no longer drive it...
        assert snapshot.dut_power_may_persist is True  # ...but we never turned it off

    def test_disconnecting_while_unpowered_raises_no_doubt(self) -> None:
        env = make_env()
        wait_connected(env)
        env.service.disconnect()
        assert env.service.snapshot().dut_power_may_persist is False

    def test_the_doubt_survives_a_reconnect_until_a_power_command_is_taken(self) -> None:
        env = make_env()
        self._powered(env)
        env.service.disconnect()
        wait_connected(env)  # a fresh connection knows nothing about the supply either
        assert env.service.snapshot().dut_power_may_persist is True
        env.service.set_dut_power(False)
        assert wait_command(env, "set_dut_power", values=[True, False]) == [True, False]
        cleared = wait_snapshot(lambda s: not s.dut_power_may_persist, env)
        assert cleared.dut_power is False

    def test_power_off_queued_ahead_of_a_disconnect_is_sent_before_the_close(self) -> None:
        """What "power off first, then disconnect" does - the worker keeps the order."""
        env = make_env()
        self._powered(env)
        env.service.set_dut_power(False)
        env.service.disconnect()
        assert env.service.snapshot().dut_power_may_persist is True  # provisional, not yet sent
        wait_until(
            lambda: env.gateway.command_names()[-2:] == ["set_dut_power", "close"], 2.0
        )
        assert wait_snapshot(lambda s: not s.dut_power_may_persist, env).error is None

    def test_a_power_off_that_never_reached_the_probe_is_reported_not_swallowed(self) -> None:
        env = make_env()
        self._powered(env)
        env.gateway.fail_command("set_dut_power", GatewayError(GatewayErrorKind.IO, "写入失败"))
        env.service.set_dut_power(False)
        env.service.disconnect()
        snapshot = wait_snapshot(lambda s: s.error is not None, env)
        assert snapshot.state is ProbeState.DISCONNECTED  # the user did ask to disconnect
        assert snapshot.error is not None and "仍带电" in snapshot.error.message
        assert snapshot.error.kind == "io"
        assert snapshot.dut_power_may_persist is True  # and is told the DUT may still be powered

    def test_a_failed_power_off_while_connected_is_an_error_that_names_the_risk(self) -> None:
        env = make_env()
        self._powered(env)
        env.gateway.fail_command("set_dut_power", GatewayError(GatewayErrorKind.IO, "写入失败"))
        env.service.set_dut_power(False)
        env.listener.wait_for_state(ProbeState.ERROR, 2.0)
        snapshot = env.service.snapshot()
        assert snapshot.error is not None and "仍带电" in snapshot.error.message
        assert snapshot.dut_power_may_persist is True

    def test_losing_the_probe_while_powered_keeps_the_doubt(self) -> None:
        env = make_env()
        self._powered(env)
        env.gateway.fail_command("set_mode", GatewayError(GatewayErrorKind.DEVICE_LOST, "拔了"))
        env.service.set_mode(MeasurementMode.AMPERE)
        env.listener.wait_for_state(ProbeState.ERROR, 2.0)
        assert env.service.snapshot().dut_power_may_persist is True
        env.service.disconnect()
        assert env.service.snapshot().dut_power_may_persist is True  # still nothing confirmed

    def test_a_fresh_service_claims_nothing(self) -> None:
        snapshot = make_env().service.snapshot()
        assert snapshot.dut_power is False and snapshot.dut_power_may_persist is False
