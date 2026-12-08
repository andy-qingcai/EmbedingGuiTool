"""The PPK2 application facade: state machine, safety guards, listener fan-out.

Implements :class:`Ppk2Api`. Threading model (same shape as the serial tool):

* One probe worker thread (``ProbeRunner``) exclusively owns the gateway, the
  capture writer, the pipeline and the statistics. The service only enqueues
  commands and receives outcome hooks - which all run on the worker thread.
* State preconditions are checked synchronously (raising ``InvalidSessionState``
  / ``ConfirmationRequired``); the device I/O happens on the worker, and the
  outcome arrives through the listener.
* The service lock guards the state machine, the snapshot cache and the
  listener table. No I/O happens inside it; listeners are dispatched after it
  is released.
* ``list_devices`` executes ``gateway.discover()`` on the worker thread (the
  gateway stays single-owned) and blocks the caller until the reply; callers
  should put it on a background thread themselves.
"""

from __future__ import annotations

import logging
import threading
from pathlib import Path

from egt.shared.clock import Clock, SystemClock
from egt.tools.ppk2.application.dtos import (
    ProbeErrorInfo,
    ProbeInfo,
    ProbeSnapshot,
    ProbeState,
    SampleBatch,
)
from egt.tools.ppk2.application.facade import ProbeListener, Unsubscribe
from egt.tools.ppk2.application.messages import (
    capture_unavailable,
    config_wrong_state,
    connect_wrong_state,
    discover_timeout,
    discover_while_measuring,
    dut_power_needs_confirmation,
    mode_required,
    power_off_unconfirmed,
    resistor_range_invalid,
    service_closed,
    shutdown_capture_unfinished,
    shutdown_worker_busy,
    source_voltage_needs_confirmation,
    source_voltage_required,
    stop_wrong_state,
    vdd_wrong_state,
)
from egt.tools.ppk2.application.ports import (
    CaptureError,
    CaptureRepository,
    GatewayError,
    GatewayErrorKind,
    ProbeGateway,
)
from egt.tools.ppk2.application.runtime import DISCOVER_TIMEOUT_S, ProbeRunner, RunnerHooks
from egt.tools.ppk2.application.stats import DEFAULT_VDD_MV
from egt.tools.ppk2.domain.model import (
    ConfirmationRequired,
    DeviceIdentity,
    InvalidSessionState,
    MeasurementMode,
    SourceVoltage,
)

_LOG = logging.getLogger(__name__)


class Ppk2Service:
    """Owns the probe session state, the safety guards and listener fan-out."""

    def __init__(
        self,
        gateway: ProbeGateway,
        capture_repository: CaptureRepository | None,
        clock: Clock | None = None,
        *,
        stats_interval_s: float = 0.25,
        read_timeout_s: float = 0.05,
        read_chunk_bytes: int = 65536,
    ) -> None:
        _require_positive_number(stats_interval_s, "stats_interval_s")
        _require_non_negative_number(read_timeout_s, "read_timeout_s")
        if not isinstance(read_chunk_bytes, int) or isinstance(read_chunk_bytes, bool):
            raise ValueError(f"read_chunk_bytes must be an int, got {read_chunk_bytes!r}")
        if read_chunk_bytes <= 0:
            raise ValueError(f"read_chunk_bytes must be positive, got {read_chunk_bytes!r}")
        self._gateway = gateway
        self._capture_repository = capture_repository
        self._clock = clock if clock is not None else SystemClock()
        self._stats_interval_s = float(stats_interval_s)
        self._read_timeout_s = float(read_timeout_s)
        self._read_chunk_bytes = int(read_chunk_bytes)
        self._lock = threading.RLock()
        self._listeners: list[ProbeListener] = []
        self._shut_down = False
        self._revision = 0
        # session state (guarded by the lock)
        self._state = ProbeState.DISCONNECTED
        self._port: str | None = None
        self._pending_port: str | None = None
        self._identity: DeviceIdentity | None = None
        self._mode: MeasurementMode | None = None
        self._source_mv: int | None = None
        self._dut_power = False
        self._power_off_pending = False  # a power-off is queued but not known to be sent yet
        self._dut_power_may_persist = False  # nothing confirms the DUT is unpowered
        self._resistor_range: int | None = None
        self._spike_filtering = True
        self._vdd_mv = DEFAULT_VDD_MV
        self._error: ProbeErrorInfo | None = None
        self._capture_path: Path | None = None
        runner_hooks = RunnerHooks(
            on_open_ok=self._on_open_ok,
            on_open_failed=self._on_open_failed,
            on_device_error=self._on_device_error,
            on_soft_error=self._on_soft_error,
            on_started=self._on_started,
            on_stopped=self._on_stopped,
            on_samples=self._dispatch_samples,
            publish_state=self._publish_state,
            publish_stats=self._publish_stats,
            on_power_command_sent=self._on_power_command_sent,
            on_closed=self._on_closed,
        )
        self._runner = ProbeRunner(
            gateway,
            capture_repository,
            self._clock,
            runner_hooks,
            stats_interval_s=self._stats_interval_s,
            read_timeout_s=self._read_timeout_s,
            read_chunk_bytes=self._read_chunk_bytes,
        )
        self._runner.start()

    # ---- discovery and connection -------------------------------------------

    def list_devices(self) -> list[ProbeInfo]:
        """Run ``gateway.discover()`` on the worker thread; blocks the caller.

        The gateway stays single-owned, so discovery is a command like any
        other. Callers that care about their own latency should call this from
        a background thread (the facade contract says so).

        Refused while measuring: discovery would run on the thread that reads
        the stream, so the device buffer would overflow for most of a second
        per candidate port - samples lost for a list nobody can act on.
        """
        with self._lock:
            self._require_running()
            if self._state is ProbeState.STREAMING:
                raise InvalidSessionState(discover_while_measuring())
        exchange = self._runner.new_discover()
        self._runner.enqueue_discover(exchange)
        if not exchange.done.wait(DISCOVER_TIMEOUT_S):
            raise GatewayError(GatewayErrorKind.TIMEOUT, discover_timeout())
        if exchange.error is not None:
            raise exchange.error
        return [ProbeInfo(device=port) for port in exchange.ports or []]

    def connect(self, port: str) -> None:
        port = str(port)
        with self._lock:
            self._require_running()
            if self._state not in (ProbeState.DISCONNECTED, ProbeState.ERROR):
                raise InvalidSessionState(connect_wrong_state(self._state.value))
            self._state = ProbeState.CONNECTING
            self._pending_port = port
            self._error = None
            snapshot = self._build_snapshot()
        self._dispatch_snapshot(snapshot)
        self._runner.enqueue_connect(port)

    def disconnect(self) -> None:
        """Stop any measurement and close the probe. Idempotent; safe when shut down."""
        needs_close: bool
        with self._lock:
            if self._shut_down:
                return  # the worker is gone; nothing left to close
            needs_close = self._state in (
                ProbeState.CONNECTING,
                ProbeState.CONNECTED,
                ProbeState.STREAMING,
            )
            self._forget_session_locked(keep_capture_path=False)
            snapshot = self._build_snapshot()
        self._dispatch_snapshot(snapshot)
        if needs_close:
            self._runner.enqueue_disconnect()

    # ---- device configuration (requires CONNECTED) ---------------------------

    def set_mode(self, mode: MeasurementMode) -> None:
        mode = MeasurementMode(mode)  # unknown values raise here, synchronously
        with self._lock:
            self._require_running()
            self._require_connected("设置测量模式")
            self._mode = mode
        self._runner.enqueue_set_mode(mode)

    def set_source_voltage(self, millivolts: int, *, confirmed: bool = False) -> None:
        voltage = SourceVoltage(int(millivolts))  # clamped to 800-5000 mV
        with self._lock:
            self._require_running()
            self._require_connected("设置输出电压")
            if self._dut_power and not confirmed:
                raise ConfirmationRequired(
                    source_voltage_needs_confirmation(voltage.millivolts)
                )
            self._source_mv = voltage.millivolts
            self._vdd_mv = voltage.millivolts  # the regulator voltage IS the VDD in SOURCE mode
        self._runner.enqueue_set_source_voltage(voltage)

    def set_dut_power(self, on: bool, *, confirmed: bool = False) -> None:
        """Switch the DUT supply; allowed while measuring (that is how a boot
        profile is captured: measure first, power the DUT afterwards)."""
        on = bool(on)
        with self._lock:
            self._require_running()
            if self._state not in (ProbeState.CONNECTED, ProbeState.STREAMING):
                raise InvalidSessionState(config_wrong_state("切换 DUT 电源", self._state.value))
            if on and not confirmed:
                raise ConfirmationRequired(dut_power_needs_confirmation())
            self._dut_power = on
            self._power_off_pending = not on
        self._runner.enqueue_set_dut_power(on)

    def set_resistor_range(self, rng: int | None) -> None:
        if rng is not None:
            rng = int(rng)
            if not 0 <= rng <= 4:
                raise ValueError(resistor_range_invalid(rng))
        with self._lock:
            self._require_running()
            self._require_connected("设置量程")
            self._resistor_range = rng
        self._runner.enqueue_set_resistor_range(rng)

    def set_spike_filtering(self, on: bool) -> None:
        on = bool(on)
        with self._lock:
            self._require_running()
            self._require_connected("设置尖峰滤波")
            self._spike_filtering = on
        self._runner.enqueue_set_spike_filtering(on)

    def set_vdd(self, millivolts: int) -> None:
        vdd_mv = SourceVoltage(int(millivolts)).millivolts  # clamped estimate
        with self._lock:
            self._require_running()
            if self._state not in (ProbeState.CONNECTED, ProbeState.STREAMING):
                raise InvalidSessionState(vdd_wrong_state(self._state.value))
            self._vdd_mv = vdd_mv
        self._runner.enqueue_set_vdd(vdd_mv)

    # ---- measurement -----------------------------------------------------------

    def start_measurement(self) -> None:
        with self._lock:
            self._require_running()
            if self._state is not ProbeState.CONNECTED:
                raise InvalidSessionState(config_wrong_state("开始测量", self._state.value))
            if self._mode is None:
                raise InvalidSessionState(mode_required())
            if self._mode is MeasurementMode.SOURCE and self._source_mv is None:
                raise InvalidSessionState(source_voltage_required())
            if self._capture_repository is None:
                raise CaptureError(capture_unavailable())
            self._capture_path = None  # a new measurement owns the capture-path display
            mode, vdd_mv = self._mode, self._vdd_mv
        self._runner.enqueue_start(mode, vdd_mv)

    def stop_measurement(self) -> None:
        with self._lock:
            self._require_running()
            if self._state is not ProbeState.STREAMING:
                raise InvalidSessionState(stop_wrong_state())
        self._runner.enqueue_stop()

    # ---- observation -----------------------------------------------------------

    def snapshot(self) -> ProbeSnapshot:
        with self._lock:
            return self._build_snapshot()

    def subscribe(self, listener: ProbeListener) -> Unsubscribe:
        with self._lock:
            self._listeners.append(listener)

        def _unsubscribe() -> None:
            with self._lock:
                try:
                    self._listeners.remove(listener)
                except ValueError:
                    pass  # already removed: unsubscribing twice is not an error

        return _unsubscribe

    def shutdown(self, timeout_s: float = 3.0, *, finalize_timeout_s: float = 600.0) -> None:
        """Stop measuring (writing the capture's npz), close the probe, join the worker.

        Idempotent. ``timeout_s`` bounds the whole wait while no capture is
        live. While one is - the worker still has to write its npz, local work
        that grows with the measurement (about 10 ms per second captured) - the
        wait is extended by ``finalize_timeout_s``, so a long capture is not
        cut off by the application quitting. A worker that outlives its budget
        stays alive as a daemon thread (honesty over fake success: the snapshot
        keeps saying what is still true) and the log says which case it was.
        """
        with self._lock:
            first_call = not self._shut_down
            self._shut_down = True
        if first_call:
            self._runner.enqueue_close()
        budget = max(timeout_s, 0.0)
        capture_live = self._runner.capture_active
        if capture_live:
            budget += max(finalize_timeout_s, 0.0)
        if not self._runner.join(budget):
            if capture_live:
                _LOG.warning(shutdown_capture_unfinished(budget))
            else:
                _LOG.warning(shutdown_worker_busy(budget))

    # ---- worker-thread hooks (outcome handling; the lock is taken here) --------

    def _on_open_ok(self) -> None:
        with self._lock:
            if self._state is not ProbeState.CONNECTING:
                return  # stale event (e.g. disconnect won the race)
            self._state = ProbeState.CONNECTED
            self._port = self._pending_port
            self._identity = self._runner.identity
            self._error = None
            snapshot = self._build_snapshot()
        self._dispatch_snapshot(snapshot)

    def _on_open_failed(self, kind: str, message: str) -> None:
        with self._lock:
            if self._state is not ProbeState.CONNECTING:
                return
            self._state = ProbeState.ERROR
            self._port = self._pending_port
            self._error = ProbeErrorInfo(kind, message, self._clock.now_ns())
            snapshot = self._build_snapshot()
        self._dispatch_snapshot(snapshot)

    def _on_power_command_sent(self, on: bool) -> None:
        """The probe took a power command: the supply state is known again."""
        with self._lock:
            self._power_off_pending = False
            self._dut_power_may_persist = False
        # the runner publishes a state snapshot right after this hook

    def _on_device_error(self, kind: str, message: str) -> None:
        with self._lock:
            power_off_failed = self._power_off_pending
            self._power_off_pending = False
            if power_off_failed or self._dut_power:
                # Nothing confirms the DUT was powered off, and the probe keeps
                # its output across a lost connection.
                self._dut_power_may_persist = True
            text = power_off_unconfirmed(message) if power_off_failed else message
            if self._state in (ProbeState.CONNECTED, ProbeState.STREAMING):
                self._state = ProbeState.ERROR
            elif self._state is ProbeState.DISCONNECTED and power_off_failed:
                # The power-off queued ahead of the user's disconnect never
                # reached the probe. Reporting it is the whole point of having
                # offered "power off first"; staying silent would read as done.
                pass
            else:
                return  # already in ERROR or disconnected: the first failure counts
            self._error = ProbeErrorInfo(kind, text, self._clock.now_ns())
            snapshot = self._build_snapshot()
        self._dispatch_snapshot(snapshot)

    def _on_soft_error(self, kind: str, message: str) -> None:
        with self._lock:
            self._error = ProbeErrorInfo(kind, message, self._clock.now_ns())
            snapshot = self._build_snapshot()
        self._dispatch_snapshot(snapshot)

    def _on_started(self, capture_id: str) -> None:
        with self._lock:
            if self._state is not ProbeState.CONNECTED:
                return
            self._state = ProbeState.STREAMING
            self._error = None  # a fresh measurement clears an old soft-error badge
            snapshot = self._build_snapshot()
        self._dispatch_snapshot(snapshot)

    def _on_stopped(self, path: Path | None) -> None:
        with self._lock:
            if self._state is ProbeState.STREAMING:
                self._state = ProbeState.CONNECTED
            self._capture_path = path
            snapshot = self._build_snapshot()
        self._dispatch_snapshot(snapshot)

    def _on_closed(self) -> None:
        """The worker closed the gateway and is exiting: the session is over.

        The capture path is kept - after ``shutdown`` it is the only place the
        finished npz is reported - and so is ``dut_power_may_persist``: closing
        the port never cut the PPK2's output.
        """
        with self._lock:
            self._forget_session_locked(keep_capture_path=True)
            snapshot = self._build_snapshot()
        self._dispatch_snapshot(snapshot)

    def _publish_state(self) -> None:
        with self._lock:
            snapshot = self._build_snapshot()
        self._dispatch_snapshot(snapshot)

    def _publish_stats(self) -> None:
        with self._lock:
            snapshot = self._build_snapshot()
        self._dispatch_stats(snapshot)

    # ---- snapshot assembly (the lock guards state + cache, never I/O) -----------

    def _build_snapshot(self) -> ProbeSnapshot:
        self._revision += 1
        return ProbeSnapshot(
            revision=self._revision,
            state=self._state,
            port=self._port,
            identity=self._identity,
            mode=self._mode,
            source_mv=self._source_mv,
            dut_power=self._dut_power,
            resistor_range=self._resistor_range,
            spike_filtering=self._spike_filtering,
            vdd_mv=self._vdd_mv,
            stats=self._runner.latest_stats,
            capture_path=self._capture_path,
            capture_active=self._runner.capture_active,
            capture_id=self._runner.capture_id,
            error=self._error,
            dut_power_may_persist=self._dut_power_may_persist,
        )

    # ---- guards ------------------------------------------------------------------

    def _require_running(self) -> None:
        if self._shut_down:
            raise RuntimeError(service_closed())

    def _forget_session_locked(self, *, keep_capture_path: bool) -> None:
        """Drop the session (the port is closing or closed); hold the supply knowledge.

        Closing the port does not cut the supply, so while DUT power is on -
        or a power-off is merely queued - nothing confirms the DUT is unpowered
        and later snapshots say so. The confirmation clears it, a failure keeps
        it (and is reported).
        """
        if self._dut_power or self._power_off_pending:
            self._dut_power_may_persist = True
        self._state = ProbeState.DISCONNECTED
        self._port = None
        self._pending_port = None
        self._identity = None
        self._mode = None
        self._source_mv = None
        self._dut_power = False
        self._resistor_range = None
        self._spike_filtering = True
        self._vdd_mv = DEFAULT_VDD_MV
        if not keep_capture_path:
            self._capture_path = None

    def _require_connected(self, action: str) -> None:
        if self._state is not ProbeState.CONNECTED:
            raise InvalidSessionState(config_wrong_state(action, self._state.value))

    # ---- listener fan-out (outside the lock; one bad listener never spreads) ------

    def _dispatch_samples(self, batch: SampleBatch) -> None:
        with self._lock:
            listeners = tuple(self._listeners)
        for listener in listeners:
            try:
                listener.on_samples(batch)
            except Exception:
                _LOG.exception("listener on_samples failed")

    def _dispatch_snapshot(self, snapshot: ProbeSnapshot) -> None:
        with self._lock:
            listeners = tuple(self._listeners)
        for listener in listeners:
            try:
                listener.on_snapshot(snapshot)
            except Exception:
                _LOG.exception("listener on_snapshot failed")

    def _dispatch_stats(self, snapshot: ProbeSnapshot) -> None:
        with self._lock:
            listeners = tuple(self._listeners)
        for listener in listeners:
            try:
                listener.on_stats(snapshot)
            except Exception:
                _LOG.exception("listener on_stats failed")


def _require_positive_number(value: object, name: str) -> None:
    if isinstance(value, bool) or not isinstance(value, (int, float)):
        raise ValueError(f"{name} must be a number, got {value!r}")
    if value <= 0:
        raise ValueError(f"{name} must be positive, got {value!r}")


def _require_non_negative_number(value: object, name: str) -> None:
    if isinstance(value, bool) or not isinstance(value, (int, float)):
        raise ValueError(f"{name} must be a number, got {value!r}")
    if value < 0:
        raise ValueError(f"{name} must be non-negative, got {value!r}")
