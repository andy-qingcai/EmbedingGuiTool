"""The probe worker runtime: one thread that owns everything device-side.

Ownership model - the runner *exclusively* owns the gateway, the capture
writer, the processing pipeline and the running statistics. No other thread
touches them, so none of them need locks. Commands enter through a queue;
outcomes flow out through service-injected hooks (the runner never sees
listeners). The gateway is *opened* on the worker thread because ``open()``
probes for metadata and may block for seconds.

Failure model - every ``GatewayError`` / ``CaptureError`` is caught inside the
loop and converted into a session event; the thread never dies silently. A
device failure puts the session into ERROR (gateway closed, thread alive and
waiting for commands). A capture write failure is *not* a device error:
capture is stopped, the measurement continues.

Facts the service assembles into snapshots are exposed as mirrors
(``latest_stats``, ``capture_active``, ...) that the runner re-publishes with
single attribute assignments (GIL-atomic reads on the service side).
"""

from __future__ import annotations

import logging
import queue
import threading
import time
import uuid
from collections.abc import Callable
from dataclasses import dataclass
from pathlib import Path

from egt.shared.clock import Clock
from egt.tools.ppk2.application.dtos import SampleBatch
from egt.tools.ppk2.application.messages import (
    capture_failed,
    capture_start_failed,
    command_failed,
    device_lost,
    discover_failed,
    internal_error,
    open_failed,
    read_failed,
)
from egt.tools.ppk2.application.pipeline import SamplePipeline
from egt.tools.ppk2.application.ports import (
    CaptureError,
    CaptureRepository,
    CaptureWriter,
    GatewayError,
    GatewayErrorKind,
    ProbeGateway,
)
from egt.tools.ppk2.application.stats import RunningStats
from egt.tools.ppk2.domain.model import (
    CaptureMeta,
    DeviceIdentity,
    MeasurementMode,
    PowerStats,
    SourceVoltage,
)

_LOG = logging.getLogger(__name__)

#: Command poll budget (seconds) used as the drain-read timeout at stop.
STOP_DRAIN_TIMEOUT_S = 0.05
#: Wall-clock cap for a blocking ``list_devices`` round-trip (the caller gave
#: the facade contract "up to a few seconds"; the cap only fires if the worker
#: is wedged, and surfaces honestly instead of blocking forever).
DISCOVER_TIMEOUT_S = 10.0


# -- commands (caller thread -> worker thread, via queue) ----------------------


@dataclass(frozen=True, slots=True)
class _Connect:
    port: str


@dataclass(frozen=True, slots=True)
class _Disconnect:
    pass


@dataclass(frozen=True, slots=True)
class _SetMode:
    mode: MeasurementMode


@dataclass(frozen=True, slots=True)
class _SetSourceVoltage:
    voltage: SourceVoltage


@dataclass(frozen=True, slots=True)
class _SetDutPower:
    on: bool


@dataclass(frozen=True, slots=True)
class _SetResistorRange:
    rng: int | None


@dataclass(frozen=True, slots=True)
class _SetSpikeFiltering:
    on: bool


@dataclass(frozen=True, slots=True)
class _SetVdd:
    vdd_mv: int


@dataclass(frozen=True, slots=True)
class _Start:
    mode: MeasurementMode
    vdd_mv: int


@dataclass(frozen=True, slots=True)
class _Stop:
    pass


@dataclass(frozen=True, slots=True)
class _Close:
    pass


@dataclass(slots=True)
class _Discover:
    """Blocking-discovery exchange: the caller waits on ``done``."""

    done: threading.Event
    ports: list[str] | None = None
    error: GatewayError | None = None


def _note_power_command_sent(on: bool) -> None:  # noqa: ARG001 - default no-op
    return None


def _note_closed() -> None:
    return None


@dataclass(frozen=True, slots=True)
class RunnerHooks:
    """Outbound callbacks, injected by the service (called on the worker thread)."""

    on_open_ok: Callable[[], None]
    on_open_failed: Callable[[str, str], None]  # kind, message
    on_device_error: Callable[[str, str], None]  # kind, message
    on_soft_error: Callable[[str, str], None]  # kind, message - no state change
    on_started: Callable[[str], None]  # capture_id
    on_stopped: Callable[[Path | None], None]  # final .npz path (None = not saved)
    on_samples: Callable[[SampleBatch], None]
    publish_state: Callable[[], None]
    publish_stats: Callable[[], None]
    #: The probe took a DUT power command without a gateway error - the only
    #: confirmation the device gives. ``(on)`` is what was sent.
    on_power_command_sent: Callable[[bool], None] = _note_power_command_sent
    #: The worker closed the gateway and is about to exit: the session is over
    #: whatever state it was in. Always the last hook a worker delivers.
    on_closed: Callable[[], None] = _note_closed


class ProbeRunner:
    """One probe's worker thread and its exclusively owned state."""

    def __init__(
        self,
        gateway: ProbeGateway,
        capture_repository: CaptureRepository | None,
        clock: Clock,
        hooks: RunnerHooks,
        *,
        stats_interval_s: float = 0.25,
        read_timeout_s: float = 0.05,
        read_chunk_bytes: int = 65536,
    ) -> None:
        self._gateway = gateway
        self._capture_repository = capture_repository
        self._clock = clock
        self._hooks = hooks
        self._stats_interval_ns = int(stats_interval_s * 1_000_000_000)
        self._read_timeout_s = float(read_timeout_s)
        self._read_chunk_bytes = int(read_chunk_bytes)
        self._commands: queue.Queue[object] = queue.Queue()
        self._thread: threading.Thread | None = None
        self._measuring = False
        self._parked = False  # an unexpected bug stopped the loop; keep serving commands
        # measurement-owned state (worker thread only)
        self._pipeline: SamplePipeline | None = None
        self._stats: RunningStats | None = None
        self._writer: CaptureWriter | None = None
        self._capture_meta: CaptureMeta | None = None
        self._vdd_mv = 5000
        self._last_stats_mono = clock.monotonic_ns()
        self._data_since_stats = False
        # mirrors for the service (single-assignment publishes, GIL-atomic reads)
        self._identity: DeviceIdentity | None = None
        self._latest_stats = PowerStats()
        self._capture_active = False
        self._capture_id: str | None = None

    # -- service-facing surface (safe from any thread; queue-only) ----------

    @property
    def thread(self) -> threading.Thread | None:
        return self._thread

    @property
    def identity(self) -> DeviceIdentity | None:
        return self._identity

    @property
    def latest_stats(self) -> PowerStats:
        return self._latest_stats

    @property
    def capture_active(self) -> bool:
        return self._capture_active

    @property
    def capture_id(self) -> str | None:
        return self._capture_id

    def enqueue_connect(self, port: str) -> None:
        self._commands.put(_Connect(port))

    def enqueue_disconnect(self) -> None:
        self._commands.put(_Disconnect())

    def enqueue_set_mode(self, mode: MeasurementMode) -> None:
        self._commands.put(_SetMode(mode))

    def enqueue_set_source_voltage(self, voltage: SourceVoltage) -> None:
        self._commands.put(_SetSourceVoltage(voltage))

    def enqueue_set_dut_power(self, on: bool) -> None:
        self._commands.put(_SetDutPower(on))

    def enqueue_set_resistor_range(self, rng: int | None) -> None:
        self._commands.put(_SetResistorRange(rng))

    def enqueue_set_spike_filtering(self, on: bool) -> None:
        self._commands.put(_SetSpikeFiltering(on))

    def enqueue_set_vdd(self, vdd_mv: int) -> None:
        self._commands.put(_SetVdd(vdd_mv))

    def enqueue_start(self, mode: MeasurementMode, vdd_mv: int) -> None:
        self._commands.put(_Start(mode, vdd_mv))

    def enqueue_stop(self) -> None:
        self._commands.put(_Stop())

    def new_discover(self) -> _Discover:
        """A fresh discovery exchange (caller waits on ``exchange.done``)."""
        return _Discover(done=threading.Event())

    def enqueue_discover(self, command: _Discover) -> None:
        self._commands.put(command)

    def enqueue_close(self) -> None:
        self._commands.put(_Close())

    def start(self) -> None:
        """Spawn the worker thread (named ``ppk2-probe``, daemon)."""
        self._thread = threading.Thread(target=self._run, name="ppk2-probe", daemon=True)
        self._thread.start()

    def join(self, timeout_s: float) -> bool:
        """Wait for the worker to exit; True once it is gone, False if still alive."""
        thread = self._thread
        if thread is None:
            return True
        thread.join(timeout_s)
        return not thread.is_alive()

    # -- worker thread (from here on: this object is single-threaded) -------

    def _run(self) -> None:
        while True:
            try:
                if self._step():
                    return
            except Exception:
                _LOG.exception("ppk2 probe: unexpected worker failure")
                self._park_after_bug()

    def _step(self) -> bool:
        """One loop iteration; True when the runner should exit (after close)."""
        if self._parked or not self._measuring:
            return self._command_step(block=True)
        if self._command_step(block=False):
            return True
        self._measure_step()
        return False

    def _command_step(self, *, block: bool) -> bool:
        """Process queued commands; waits for the first one when ``block``. True = close."""
        while True:
            try:
                if block:
                    command = self._commands.get()
                    block = False  # first wait blocks; drain the rest without waiting
                else:
                    command = self._commands.get_nowait()
            except queue.Empty:
                return False
            if isinstance(command, _Close):
                self._close_flow()
                return True
            try:
                self._handle_command(command)
            except Exception:
                _LOG.exception("ppk2 probe: command %r failed", command)
                self._hooks.on_soft_error("internal", internal_error("命令处理异常"))

    def _close_flow(self) -> None:
        """The worker's last act, whatever the state it was caught in.

        A measurement still running is stopped and its capture finalised - the
        npz is the deliverable, and ``shutdown`` promised to stop and
        disconnect. Walking out instead would leave the spool unpromoted, the
        port open and the device streaming. Each stage is guarded: a failure in
        one must not skip the gateway close, nor leave the service believing
        the session lives on.
        """
        if self._measuring:
            try:
                self._stop_measurement(finalize=True)
            except Exception:
                _LOG.exception("ppk2 probe: stopping the measurement at close failed")
                self._measuring = False
                self._abort_capture_quietly()
                self._pipeline = None
                self._stats = None
                self._capture_id = None
        self._close_gateway_quietly()
        self._identity = None
        try:
            self._hooks.on_closed()
        except Exception:
            _LOG.exception("ppk2 probe: on_closed hook failed")

    def _handle_command(self, command: object) -> None:
        if isinstance(command, _Connect):
            self._connect(command)
        elif isinstance(command, _Disconnect):
            self._disconnect()
        elif isinstance(command, _SetMode):
            if self._gateway_op("设置模式", lambda: self._gateway.set_mode(command.mode)):
                self._hooks.publish_state()
        elif isinstance(command, _SetSourceVoltage):
            voltage = command.voltage
            if self._gateway_op("设置输出电压", lambda: self._gateway.set_source_voltage(voltage)):
                self._vdd_mv = voltage.millivolts
                self._hooks.publish_state()
        elif isinstance(command, _SetDutPower):
            if self._gateway_op("切换 DUT 电源", lambda: self._gateway.set_dut_power(command.on)):
                self._hooks.on_power_command_sent(command.on)
                self._hooks.publish_state()
        elif isinstance(command, _SetResistorRange):
            rng = command.rng
            if self._gateway_op("设置量程", lambda: self._gateway.set_resistor_range(rng)):
                self._hooks.publish_state()
        elif isinstance(command, _SetSpikeFiltering):
            if self._gateway_op(
                "设置尖峰滤波", lambda: self._gateway.set_spike_filtering(command.on)
            ):
                self._hooks.publish_state()
        elif isinstance(command, _SetVdd):
            self._vdd_mv = command.vdd_mv
            if self._pipeline is not None:
                self._pipeline.set_vdd_mv(command.vdd_mv)
            if self._stats is not None:
                self._stats.set_vdd_mv(command.vdd_mv)
            self._hooks.publish_state()
        elif isinstance(command, _Start):
            self._start(command)
        elif isinstance(command, _Stop):
            self._stop_measurement(finalize=True)
        elif isinstance(command, _Discover):
            self._discover(command)
        else:
            raise AssertionError(f"unknown command: {command!r}")

    # -- connect / disconnect --------------------------------------------------

    def _connect(self, command: _Connect) -> None:
        try:
            self._gateway.open(command.port)
        except GatewayError as exc:
            self._hooks.on_open_failed(exc.kind.value, open_failed(command.port, exc.message))
            return
        except Exception as exc:  # adapter bug surfaced as an open failure, never a crash
            _LOG.exception("ppk2 probe: gateway.open crashed")
            self._hooks.on_open_failed(
                GatewayErrorKind.OPEN_FAILED.value,
                open_failed(command.port, internal_error(str(exc))),
            )
            return
        self._identity = self._gateway.identity
        self._hooks.on_open_ok()

    def _disconnect(self) -> None:
        if self._measuring:
            self._stop_measurement(finalize=True)
        self._close_gateway_quietly()
        self._identity = None
        self._hooks.publish_state()

    # -- measurement -----------------------------------------------------------

    def _start(self, command: _Start) -> None:
        self._vdd_mv = command.vdd_mv
        # New pipeline/converter per measurement = the official AVERAGE_START reset.
        try:
            calibration = self._gateway.calibration
        except GatewayError as exc:
            self._device_failed("读取校准参数", exc)
            return
        except Exception as exc:
            _LOG.exception("ppk2 probe: reading calibration crashed")
            self._device_error("internal", internal_error(str(exc)))
            return
        pipeline = SamplePipeline(calibration, command.vdd_mv)
        stats = RunningStats(self._clock, command.vdd_mv)
        meta = CaptureMeta(
            capture_id=f"cap_{time.strftime('%Y%m%d_%H%M%S')}_{uuid.uuid4().hex[:6]}",
            mode=command.mode.name,
            vdd_mv=command.vdd_mv,
            sample_rate=0.0,
            n_samples=0,
            started_at=self._clock.now_ns() / 1e9,
            duration_s=0.0,
            missed_samples=0,
            calibrated=self._identity.calibrated if self._identity else False,
            hw_code=self._identity.hw_code if self._identity else None,
        )
        repository = self._capture_repository
        if repository is None:
            self._hooks.on_soft_error(
                "capture_failed", capture_start_failed("未配置存储后端")
            )
            return
        try:
            writer = repository.start(meta)
        except CaptureError as exc:
            self._hooks.on_soft_error("capture_failed", capture_start_failed(str(exc)))
            return
        except Exception as exc:
            _LOG.exception("ppk2 probe: capture repository crashed")
            self._hooks.on_soft_error(
                "capture_failed", capture_start_failed(internal_error(str(exc)))
            )
            return
        try:
            self._gateway.start_stream()
        except GatewayError as exc:
            self._abort_writer_quietly(writer)
            self._device_failed("启动测量", exc)
            return
        except Exception as exc:
            _LOG.exception("ppk2 probe: gateway.start_stream crashed")
            self._abort_writer_quietly(writer)
            self._device_failed("启动测量", GatewayError(GatewayErrorKind.IO, str(exc)))
            return
        self._pipeline = pipeline
        self._stats = stats
        self._writer = writer
        self._capture_meta = meta
        self._capture_active = True
        self._capture_id = meta.capture_id
        self._latest_stats = PowerStats()
        self._measuring = True
        self._last_stats_mono = self._clock.monotonic_ns()
        self._data_since_stats = False
        self._hooks.on_started(meta.capture_id)

    def _measure_step(self) -> None:
        try:
            data = self._gateway.read_stream(self._read_chunk_bytes, self._read_timeout_s)
        except GatewayError as exc:
            if exc.kind is GatewayErrorKind.DEVICE_LOST:
                self._device_error(exc.kind.value, device_lost(exc.message))
            else:
                self._device_error(exc.kind.value, read_failed(exc.message))
            return
        except Exception as exc:
            _LOG.exception("ppk2 probe: gateway.read_stream crashed")
            self._device_error(
                GatewayErrorKind.IO.value, read_failed(internal_error(str(exc)))
            )
            return
        if data:
            self._ingest(data)
        self._stats_step()

    def _ingest(self, data: bytes) -> None:
        """bytes -> SampleBatch -> stats + capture + display callback, in order."""
        pipeline = self._pipeline
        stats = self._stats
        if pipeline is None or stats is None:
            return
        batch = pipeline.feed(data, self._clock.now_ns())
        if not len(batch):
            return  # only a partial word so far
        stats.add(batch)
        self._latest_stats = stats.snapshot()
        self._data_since_stats = True
        writer = self._writer
        if writer is not None:
            try:
                writer.append(batch)
            except Exception as exc:
                self._capture_soft_failed(writer, exc)
        self._hooks.on_samples(batch)

    def _stats_step(self) -> None:
        if not self._data_since_stats:
            return
        now_mono = self._clock.monotonic_ns()
        if now_mono - self._last_stats_mono < self._stats_interval_ns:
            return
        self._last_stats_mono = now_mono
        self._data_since_stats = False
        self._hooks.publish_stats()

    def _stop_measurement(self, *, finalize: bool) -> None:
        """Stop the stream, drain the residual, finalise the capture."""
        if not self._measuring:
            self._hooks.publish_state()
            return
        self._measuring = False
        device_error: tuple[str, str] | None = None
        try:
            self._gateway.stop_stream()
        except GatewayError as exc:
            device_error = (exc.kind.value, command_failed("停止测量", exc.message))
        except Exception as exc:
            _LOG.exception("ppk2 probe: gateway.stop_stream crashed")
            device_error = (
                GatewayErrorKind.IO.value,
                command_failed("停止测量", internal_error(str(exc))),
            )
        if device_error is None:
            # One bounded read flushes the parser's tail; leftovers < 4 bytes
            # (a torn final word) are dropped by design.
            try:
                residual = self._gateway.read_stream(
                    self._read_chunk_bytes, STOP_DRAIN_TIMEOUT_S
                )
            except GatewayError as exc:
                device_error = (exc.kind.value, read_failed(exc.message))
            except Exception as exc:
                _LOG.exception("ppk2 probe: drain read crashed")
                device_error = (GatewayErrorKind.IO.value, read_failed(internal_error(str(exc))))
            else:
                if residual:
                    try:
                        self._ingest(residual)
                    except Exception:
                        _LOG.exception("ppk2 probe: ingesting the residual failed")
        path: Path | None = None
        if finalize:
            path = self._finalize_capture()
        else:
            self._abort_capture_quietly()
        self._writer = None
        self._capture_active = False
        self._capture_id = None
        self._pipeline = None
        self._stats = None
        if device_error is not None:
            self._close_gateway_quietly()
            self._hooks.on_device_error(*device_error)
        else:
            self._hooks.on_stopped(path)

    def _finalize_capture(self) -> Path | None:
        """Hand the authoritative metadata to the writer and finalise.

        The writer owns ``n_samples`` / ``duration_s`` (derived from what is
        actually on disk); the application delivers the facts only it knows:
        the measured sample rate (monotonic time from the first byte), the
        missed-sample total, and the final mode / VDD / calibration flags.
        """
        writer = self._writer
        if writer is None:
            return None
        stats = self._stats.snapshot() if self._stats is not None else PowerStats()
        self._latest_stats = stats
        try:
            writer.update_meta(
                sample_rate=round(stats.measured_rate_hz, 1),
                missed_samples=stats.missed_samples,
                mode=self._capture_meta.mode if self._capture_meta else "?",
                vdd_mv=self._vdd_mv,
                calibrated=self._identity.calibrated if self._identity else False,
                hw_code=self._identity.hw_code if self._identity else None,
            )
        except Exception:
            # The facts could not be handed over. Finalising anyway would write
            # an npz whose sample_rate and missed_samples are still the start
            # placeholders - metadata known to be wrong, in a file other tools
            # read as true. The spool stays: the samples themselves are intact.
            _LOG.exception("ppk2 probe: capture update_meta failed")
            self._abort_writer_quietly(writer)
            self._record_capture_error(capture_failed(internal_error("写入采集元数据失败")))
            return None
        try:
            return writer.finalize()
        except CaptureError as exc:
            self._record_capture_error(capture_failed(str(exc)))
        except Exception as exc:
            _LOG.exception("ppk2 probe: capture finalize crashed")
            self._record_capture_error(capture_failed(internal_error(str(exc))))
        return None

    # -- capture failures (soft: measurement continues) -------------------------

    def _capture_soft_failed(self, writer: CaptureWriter, exc: Exception) -> None:
        """Stop capture on a write failure; keep measuring (never a device error)."""
        _LOG.warning("ppk2 probe: capture append failed: %s", exc)
        if self._writer is writer:
            self._writer = None
        self._capture_active = False
        self._abort_writer_quietly(writer)
        reason = str(exc) or exc.__class__.__name__
        self._hooks.on_soft_error("capture_failed", capture_failed(reason))

    def _record_capture_error(self, message: str) -> None:
        self._capture_active = False
        self._hooks.on_soft_error("capture_failed", message)

    def _abort_capture_quietly(self) -> None:
        writer, self._writer = self._writer, None
        self._capture_active = False
        if writer is not None:
            self._abort_writer_quietly(writer)

    def _abort_writer_quietly(self, writer: CaptureWriter) -> None:
        try:
            writer.abort()
        except Exception:
            _LOG.exception("ppk2 probe: capture abort failed")

    # -- failures / close --------------------------------------------------------

    def _gateway_op(self, action: str, call: Callable[[], None]) -> bool:
        """Run one gateway command; a failure is a device error (ERROR state)."""
        try:
            call()
        except GatewayError as exc:
            self._device_failed(action, exc)
            return False
        except Exception as exc:
            _LOG.exception("ppk2 probe: gateway %s crashed", action)
            self._hooks.on_device_error(
                GatewayErrorKind.IO.value, command_failed(action, internal_error(str(exc)))
            )
            self._close_gateway_quietly()
            return False
        return True

    def _device_failed(self, action: str, exc: GatewayError) -> None:
        self._device_error(exc.kind.value, command_failed(action, exc.message))

    def _device_error(self, kind: str, message: str) -> None:
        """Device-level failure: stop measuring, close the gateway, report ERROR."""
        self._measuring = False
        self._abort_capture_quietly()
        self._pipeline = None
        self._stats = None
        self._capture_id = None
        self._close_gateway_quietly()
        self._hooks.on_device_error(kind, message)

    def _close_gateway_quietly(self) -> None:
        try:
            self._gateway.close()
        except Exception:
            _LOG.exception("ppk2 probe: gateway close failed")

    def _discover(self, command: _Discover) -> None:
        try:
            command.ports = list(self._gateway.discover())
        except GatewayError as exc:
            command.error = exc
        except Exception as exc:
            _LOG.exception("ppk2 probe: gateway.discover crashed")
            command.error = GatewayError(
                GatewayErrorKind.IO, discover_failed(str(exc)), cause=exc
            )
        finally:
            command.done.set()

    def _park_after_bug(self) -> None:
        """Stop the read loop after an unexpected bug; keep serving commands."""
        self._parked = True
        try:
            self._device_error("internal", internal_error("工作线程异常，已停止读取"))
        except Exception:
            _LOG.exception("ppk2 probe: parking after bug failed")
