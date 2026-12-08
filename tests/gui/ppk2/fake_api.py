"""In-memory ``Ppk2Api`` for GUI tests - no USB, no threads of its own.

Listeners are invoked synchronously on the *caller's* thread, exactly like the
real service: calling ``emit_batch`` from a ``threading.Thread`` exercises the
same cross-thread path the bridge must survive. Configurable knobs per test:

* ``devices`` / ``list_devices_error`` / ``list_devices_delay_s``: what
  ``list_devices`` returns or raises.
* ``connect_behavior``: ``"connected"`` (CONNECTING -> CONNECTED immediately),
  ``"connecting"`` (stays CONNECTING until you ``emit_snapshot``), ``"error"``
  (async ERROR snapshot).
* ``fail_next_command``: one-shot exception the next facade command raises.
* ``identity_calibrated``: the identity built on a successful connect.

The guards mirror the real service *exactly* - which states allow which
request, and when ``confirmed=True`` is demanded - because a fake that is more
permissive than the service lets view code pass its tests along paths the
service would refuse. Switching the DUT power ON without ``confirmed=True``
raises :class:`ConfirmationRequired`, and so does changing the source voltage
while the DUT is powered. RESET is not offered.
"""

from __future__ import annotations

import threading
import time
from array import array
from dataclasses import replace
from pathlib import Path

from egt.tools.ppk2.application.dtos import (
    ProbeErrorInfo,
    ProbeInfo,
    ProbeSnapshot,
    ProbeState,
    SampleBatch,
)
from egt.tools.ppk2.application.facade import ProbeListener, Unsubscribe
from egt.tools.ppk2.domain.model import (
    VDD_MAX_MV,
    VDD_MIN_MV,
    ConfirmationRequired,
    DeviceIdentity,
    InvalidSessionState,
    MeasurementMode,
    PowerStats,
)

_FIXED_TS_NS = 1_700_000_000_123_000_000  # a stable wall-clock instant for assertions
_CAPTURE_SEQ = iter(range(1, 10**9))


def make_batch(
    start_index: int,
    currents,
    logic: bytes | None = None,
    missed: int = 0,
) -> SampleBatch:
    """A valid SampleBatch; ``logic`` defaults to zero bytes, one per sample."""
    currents_array = array("f", currents)
    if logic is None:
        logic = bytes(len(currents_array))
    return SampleBatch(
        start_index=int(start_index),
        current_ua=currents_array,
        logic=bytes(logic),
        missed=int(missed),
        timestamp_ns=_FIXED_TS_NS,
    )


def make_identity(*, calibrated: bool = True, vdd_mv: int = 5000) -> DeviceIdentity:
    return DeviceIdentity(
        hw_code=1234,
        ia=None,
        calibrated=calibrated,
        vdd_mv=vdd_mv,
        firmware_mode=2,
        raw="fake",
    )


def make_snapshot(
    *,
    state: ProbeState = ProbeState.DISCONNECTED,
    revision: int = 1,
    port: str | None = None,
    identity: DeviceIdentity | None = None,
    mode: MeasurementMode | None = None,
    source_mv: int | None = None,
    dut_power: bool = False,
    resistor_range: int | None = None,
    spike_filtering: bool = True,
    vdd_mv: int = 5000,
    stats: PowerStats | None = None,
    capture_path: Path | None = None,
    capture_active: bool = False,
    capture_id: str | None = None,
    error: ProbeErrorInfo | None = None,
    dut_power_may_persist: bool = False,
) -> ProbeSnapshot:
    """A valid snapshot with test-friendly defaults."""
    return ProbeSnapshot(
        revision=revision,
        state=state,
        port=port,
        identity=identity,
        mode=mode,
        source_mv=source_mv,
        dut_power=dut_power,
        resistor_range=resistor_range,
        spike_filtering=spike_filtering,
        vdd_mv=vdd_mv,
        stats=stats or PowerStats(),
        capture_path=capture_path,
        capture_active=capture_active,
        capture_id=capture_id,
        error=error,
        dut_power_may_persist=dut_power_may_persist,
    )


def make_devices(*ports: str) -> list[ProbeInfo]:
    """ProbeInfo list for discovery knobs; the description is fixed."""
    return [ProbeInfo(device=port, description="Power Profiler Kit II") for port in ports]


class FakePpk2Api:
    """Full in-memory implementation of the facade protocol."""

    def __init__(self, *, calibrated: bool = True) -> None:
        self._lock = threading.RLock()
        self._snapshot: ProbeSnapshot = make_snapshot()
        self._listeners: list[ProbeListener] = []

        # knobs
        self.devices: list[ProbeInfo] = []
        self.list_devices_error: Exception | None = None
        self.list_devices_delay_s: float = 0.0
        self.connect_behavior = "connected"  # "connected" | "connecting" | "error"
        self.fail_next_command: Exception | None = None
        self.identity_calibrated = calibrated

        # observations
        self.commands: list[tuple[str, tuple, dict]] = []
        self.disconnect_count = 0
        self.shutdown_count = 0

    # ---- discovery -------------------------------------------------------------

    def list_devices(self) -> list[ProbeInfo]:
        if self.list_devices_delay_s:
            time.sleep(self.list_devices_delay_s)
        with self._lock:
            if self._snapshot.state is ProbeState.STREAMING:  # as the service refuses it
                raise InvalidSessionState("cannot enumerate devices while measuring")
        if self.list_devices_error is not None:
            raise self.list_devices_error
        with self._lock:
            return list(self.devices)

    # ---- connection ---------------------------------------------------------------

    def connect(self, port: str) -> None:
        behavior = "connected"
        with self._lock:
            if self._snapshot.state not in (ProbeState.DISCONNECTED, ProbeState.ERROR):
                raise InvalidSessionState(
                    f"cannot connect from {self._snapshot.state.value} (disconnect first)"
                )
            self._require_not_failed()
            self.commands.append(("connect", (port,), {}))
            self._update(
                state=ProbeState.CONNECTING,
                port=port,
                error=None,
                identity=None,
                dut_power=False,
                capture_active=False,
                capture_path=None,
                capture_id=None,
                stats=PowerStats(),
            )
            connecting = self._snapshot
            behavior = self.connect_behavior
            if behavior == "connected":
                self._update(
                    state=ProbeState.CONNECTED,
                    identity=make_identity(
                        calibrated=self.identity_calibrated, vdd_mv=self._snapshot.vdd_mv
                    ),
                )
                connected = self._snapshot
            else:
                connected = None
        self._notify_snapshot(connecting)
        if behavior == "error":
            error = ProbeErrorInfo(
                kind="open_failed", message="无法打开端口（模拟）", at_ns=time.time_ns()
            )
            with self._lock:
                self._update(state=ProbeState.ERROR, error=error)
                failed = self._snapshot
            self._notify_snapshot(failed)
        elif connected is not None:
            self._notify_snapshot(connected)

    def disconnect(self) -> None:
        with self._lock:
            self._consume_fail()  # a real disconnect can fail (e.g. the worker hangs)
            self.commands.append(("disconnect", (), {}))
            changed = self._snapshot.state is not ProbeState.DISCONNECTED
            self.disconnect_count += 1
            # Closing the port does not cut the supply: the real service keeps saying so.
            self._snapshot = make_snapshot(
                dut_power_may_persist=self._snapshot.dut_power
                or self._snapshot.dut_power_may_persist
            )
            snapshot = self._snapshot
        if changed:
            self._notify_snapshot(snapshot)

    def shutdown(self, timeout_s: float = 3.0, *, finalize_timeout_s: float = 600.0) -> None:
        with self._lock:
            self.shutdown_count += 1
        self.disconnect()

    # ---- device configuration --------------------------------------------------------

    def set_mode(self, mode: MeasurementMode) -> None:
        with self._lock:
            self._require_connected()
            self._consume_fail()
            self.commands.append(("set_mode", (mode,), {}))
            self._update(mode=mode)
            snapshot = self._snapshot
        self._notify_snapshot(snapshot)

    def set_source_voltage(self, millivolts: int, *, confirmed: bool = False) -> None:
        millivolts = max(VDD_MIN_MV, min(VDD_MAX_MV, int(millivolts)))
        with self._lock:
            self._require_connected()
            if self._snapshot.dut_power and not confirmed:
                raise ConfirmationRequired(
                    f"DUT 正在供电，修改输出电压需要先确认（{millivolts} mV）"
                )
            self._consume_fail()
            self.commands.append(
                ("set_source_voltage", (millivolts,), {"confirmed": bool(confirmed)})
            )
            self._update(source_mv=millivolts)
            snapshot = self._snapshot
        self._notify_snapshot(snapshot)

    def set_dut_power(self, on: bool, *, confirmed: bool = False) -> None:
        with self._lock:
            self._require_live()  # works while measuring: boot profiles are captured that way
            if on and not confirmed:  # unconditional, as in the service
                raise ConfirmationRequired("DUT 上电属于硬件电源操作，需要先确认")
            self._consume_fail()
            self.commands.append(("set_dut_power", (bool(on),), {"confirmed": bool(confirmed)}))
            self._update(dut_power=bool(on))
            snapshot = self._snapshot
        self._notify_snapshot(snapshot)

    def set_resistor_range(self, rng: int | None) -> None:
        if rng is not None and rng not in range(5):
            raise ValueError(f"range must be None (auto) or 0-4, got {rng!r}")
        with self._lock:
            self._require_connected()
            self._consume_fail()
            self.commands.append(("set_resistor_range", (rng,), {}))
            self._update(resistor_range=rng)
            snapshot = self._snapshot
        self._notify_snapshot(snapshot)

    def set_spike_filtering(self, on: bool) -> None:
        with self._lock:
            self._require_connected()
            self._consume_fail()
            self.commands.append(("set_spike_filtering", (bool(on),), {}))
            self._update(spike_filtering=bool(on))
            snapshot = self._snapshot
        self._notify_snapshot(snapshot)

    def set_vdd(self, millivolts: int) -> None:
        millivolts = max(VDD_MIN_MV, min(VDD_MAX_MV, int(millivolts)))
        with self._lock:
            self._require_live()
            self._consume_fail()
            self.commands.append(("set_vdd", (millivolts,), {}))
            self._update(vdd_mv=millivolts)
            snapshot = self._snapshot
        self._notify_snapshot(snapshot)

    # ---- measurement ---------------------------------------------------------------------

    def start_measurement(self) -> None:
        with self._lock:
            self._require_connected()
            if self._snapshot.state is ProbeState.STREAMING:
                raise InvalidSessionState("a measurement is already running")
            if self._snapshot.mode is None:
                raise InvalidSessionState("select a measurement mode before measuring")
            if self._snapshot.mode is MeasurementMode.SOURCE and self._snapshot.source_mv is None:
                raise InvalidSessionState("set the source voltage before SOURCE-mode measuring")
            self._consume_fail()
            capture_id = f"cap-{next(_CAPTURE_SEQ)}"
            self.commands.append(("start_measurement", (), {}))
            self._update(
                state=ProbeState.STREAMING,
                stats=PowerStats(),
                capture_active=True,
                capture_id=capture_id,
                capture_path=Path(f"/tmp/egt-fake/{capture_id}.npz"),
                error=None,
            )
            snapshot = self._snapshot
        self._notify_snapshot(snapshot)

    def stop_measurement(self) -> None:
        with self._lock:
            if self._snapshot.state is not ProbeState.STREAMING:
                raise InvalidSessionState("no measurement is running")
            self._consume_fail()
            self.commands.append(("stop_measurement", (), {}))
            self._update(state=ProbeState.CONNECTED, capture_active=False)
            snapshot = self._snapshot
        self._notify_snapshot(snapshot)

    # ---- observation -------------------------------------------------------------------

    def snapshot(self) -> ProbeSnapshot:
        with self._lock:
            return self._snapshot

    def subscribe(self, listener: ProbeListener) -> Unsubscribe:
        with self._lock:
            self._listeners.append(listener)

        def _unsubscribe() -> None:
            with self._lock:
                if listener in self._listeners:
                    self._listeners.remove(listener)

        return _unsubscribe

    # ---- test setup ----------------------------------------------------------------------

    def seed(self, **overrides) -> ProbeSnapshot:
        """Replace the snapshot without notifying anyone (test pre-arrangement)."""
        with self._lock:
            self._snapshot = make_snapshot(**overrides)
            return self._snapshot

    def command_names(self, name: str) -> list[tuple]:
        """All recorded invocations of ``name`` (args, kwargs) in order."""
        return [(args, kwargs) for recorded, args, kwargs in self.commands if recorded == name]

    def listener_count(self) -> int:
        with self._lock:
            return len(self._listeners)

    # ---- test drivers (call from any thread to simulate worker callbacks) ------------------

    def emit_batch(self, batch: SampleBatch) -> None:
        for listener in self._listeners_snapshot():
            listener.on_samples(batch)

    def emit_snapshot(self, snapshot: ProbeSnapshot) -> None:
        with self._lock:
            self._snapshot = snapshot
        for listener in self._listeners_snapshot():
            listener.on_snapshot(snapshot)

    def emit_stats(self, snapshot: ProbeSnapshot) -> None:
        with self._lock:
            self._snapshot = snapshot
        for listener in self._listeners_snapshot():
            listener.on_stats(snapshot)

    # ---- internals ---------------------------------------------------------------------------

    def _require_connected(self) -> None:
        """The service's precondition for configuration commands: exactly CONNECTED."""
        if self._snapshot.state is not ProbeState.CONNECTED:
            raise InvalidSessionState(f"the probe is {self._snapshot.state.value}, not connected")

    def _require_live(self) -> None:
        """CONNECTED or STREAMING: the states in which the DUT supply and VDD may change."""
        if self._snapshot.state not in (ProbeState.CONNECTED, ProbeState.STREAMING):
            raise InvalidSessionState(f"the probe is {self._snapshot.state.value}, not connected")

    def _consume_fail(self) -> None:
        if self.fail_next_command is not None:
            exc = self.fail_next_command
            self.fail_next_command = None
            raise exc

    def _require_not_failed(self) -> None:
        self._consume_fail()

    def _update(self, **changes) -> None:
        self._snapshot = replace(self._snapshot, revision=self._snapshot.revision + 1, **changes)

    def _listeners_snapshot(self) -> list[ProbeListener]:
        with self._lock:
            return list(self._listeners)

    def _notify_snapshot(self, snapshot: ProbeSnapshot) -> None:
        for listener in self._listeners_snapshot():
            listener.on_snapshot(snapshot)
