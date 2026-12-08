"""The one application-layer facade the PPK2 presentation layer may talk to.

Widgets depend on :class:`Ppk2Api` (a protocol) and receive an implementation by
injection - in production ``Ppk2Service``, in GUI tests a fake. The display
therefore never touches the USB port, threads or files, and the service never
touches Qt.

Threading contract
------------------
* Device work runs on one probe worker thread that exclusively owns the gateway
  and the capture writer.
* ``connect`` / ``disconnect`` / ``set_*`` / ``start_measurement`` /
  ``stop_measurement`` are asynchronous requests: state preconditions are checked
  synchronously (raising), the device I/O happens on the worker, and the outcome
  arrives through the listener.
* Every listener callback runs on the *probe worker thread*. Callbacks must
  return quickly and must not touch widgets.
* ``list_devices`` / ``snapshot`` / ``shutdown`` block briefly and are safe from
  any thread.

Hardware safety
---------------
Two operations act on the DUT's power supply and are guarded: switching DUT
power on, and changing the source voltage while DUT power is on. Both raise
:class:`ConfirmationRequired` unless called with ``confirmed=True``. The
presentation obtains that confirmation from the user first (a dialog that
states the port and the voltage). Device RESET (0x20) is not offered at all.
"""

from __future__ import annotations

from collections.abc import Callable
from typing import Protocol, runtime_checkable

from egt.tools.ppk2.application.dtos import ProbeInfo, ProbeSnapshot, SampleBatch
from egt.tools.ppk2.domain.model import MeasurementMode

#: Key under which the composition root publishes the PPK2 api in ToolHost.get_service.
SERVICE_KEY = "egt.ppk2.api"

Unsubscribe = Callable[[], None]


class ProbeListener(Protocol):
    """Observer of the probe session. All methods are called on the probe worker thread."""

    def on_samples(self, batch: SampleBatch) -> None:
        """Processed samples of a running measurement, in stream order."""

    def on_snapshot(self, snapshot: ProbeSnapshot) -> None:
        """State, configuration, capture or error changed."""

    def on_stats(self, snapshot: ProbeSnapshot) -> None:
        """Running statistics refresh while measuring; throttled to about 4 Hz."""


@runtime_checkable
class Ppk2Api(Protocol):
    """Use cases of the PPK2 context, as seen by the display."""

    # ---- discovery and connection ------------------------------------------
    def list_devices(self) -> list[ProbeInfo]:
        """Probe the serial ports for a PPK2. Blocks for up to a few seconds.

        Raises ``InvalidSessionState`` while a measurement is streaming (and
        never touches the port of a live connection)."""

    def connect(self, port: str) -> None:
        """Open the probe asynchronously. Unknown ports fail later with an ERROR snapshot."""

    def disconnect(self) -> None:
        """Stop any measurement, close the probe. Idempotent.

        Closing the port does not cut the DUT supply: if power is on, later
        snapshots carry ``dut_power_may_persist`` until a power-off is known to
        have reached the probe (queue ``set_dut_power(False)`` first - the
        worker keeps the order - and a failure is reported, never swallowed).
        """

    # ---- device configuration (requires CONNECTED) ---------------------------
    def set_mode(self, mode: MeasurementMode) -> None: ...

    def set_source_voltage(self, millivolts: int, *, confirmed: bool = False) -> None:
        """Set the regulator (800-5000 mV, clamped).

        Raises ``ConfirmationRequired`` while DUT power is on unless ``confirmed``.
        """

    def set_dut_power(self, on: bool, *, confirmed: bool = False) -> None:
        """Switch the DUT supply. Requires CONNECTED or STREAMING.

        Switching it ON raises ``ConfirmationRequired`` unless ``confirmed``.
        It works while measuring on purpose: capturing a boot profile means
        starting the measurement first and powering the DUT afterwards.
        """

    def set_resistor_range(self, rng: int | None) -> None: ...

    def set_spike_filtering(self, on: bool) -> None: ...

    def set_vdd(self, millivolts: int) -> None:
        """VDD used by the conversion (the DUT supply estimate in AMPERE mode)."""

    # ---- measurement ----------------------------------------------------------
    def start_measurement(self) -> None:
        """Start streaming; every measurement is captured to disk (platform convention).

        Requires CONNECTED, a mode, and in SOURCE mode a source voltage.
        """

    def stop_measurement(self) -> None: ...

    # ---- observation --------------------------------------------------------
    def snapshot(self) -> ProbeSnapshot: ...

    def subscribe(self, listener: ProbeListener) -> Unsubscribe: ...

    def shutdown(self, timeout_s: float = 3.0, *, finalize_timeout_s: float = 600.0) -> None:
        """Stop measuring (writing the capture's npz), close the probe, join the worker.

        Idempotent; safe to call again. ``timeout_s`` bounds the wait while no
        capture is live. While one is, the worker still has to write its npz -
        about 10 ms per second captured - and the wait is extended by
        ``finalize_timeout_s`` so that quitting does not cut a long capture off.
        A worker that outlives its budget stays alive as a daemon thread and
        the snapshot keeps saying what is still true.
        """
