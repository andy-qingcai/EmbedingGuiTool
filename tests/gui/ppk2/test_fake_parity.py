"""The GUI fake's guards must be exactly the real service's.

A fake more permissive than its service lets view code pass its tests along
paths the service refuses at runtime (an independent review found three: the
fake let a powered DUT be "powered on" again without confirmation, let
``set_vdd`` run while disconnected, and let the device be reconfigured while
streaming). Both are driven into the same states and sent the same requests;
each must raise the same kind of exception, or neither must.

No Qt is involved: the fake is driven directly and the service runs on the
scripted fake gateway.
"""

from __future__ import annotations

from collections.abc import Callable

import pytest

from egt.shared.clock import ManualClock
from egt.tools.ppk2.application.dtos import ProbeErrorInfo, ProbeState
from egt.tools.ppk2.application.ports import GatewayError, GatewayErrorKind
from egt.tools.ppk2.application.service import Ppk2Service
from egt.tools.ppk2.domain.model import MeasurementMode
from tests.gui.ppk2.fake_api import FakePpk2Api, make_identity
from tests.support.fake_probe import (
    FakeCaptureRepository,
    FakeProbeGateway,
    RecordingProbeListener,
    wait_until,
)

PORT = "/dev/cu.parity"

Request = Callable[[object], object]

#: Every request of the facade, with and without the confirmation keyword.
REQUESTS: dict[str, Request] = {
    "connect": lambda api: api.connect(PORT),
    "disconnect": lambda api: api.disconnect(),
    "list_devices": lambda api: api.list_devices(),
    "set_mode": lambda api: api.set_mode(MeasurementMode.AMPERE),
    "set_source_voltage": lambda api: api.set_source_voltage(3300),
    "set_source_voltage_confirmed": lambda api: api.set_source_voltage(3300, confirmed=True),
    "set_dut_power_on": lambda api: api.set_dut_power(True),
    "set_dut_power_on_confirmed": lambda api: api.set_dut_power(True, confirmed=True),
    "set_dut_power_off": lambda api: api.set_dut_power(False),
    "set_resistor_range": lambda api: api.set_resistor_range(2),
    "set_spike_filtering": lambda api: api.set_spike_filtering(False),
    "set_vdd": lambda api: api.set_vdd(3000),
    "start_measurement": lambda api: api.start_measurement(),
    "stop_measurement": lambda api: api.stop_measurement(),
}

STATES = ("disconnected", "error", "connected", "connected_powered", "streaming")


def _outcome(request: Request, api: object) -> str:
    """``"ok"`` or the exception's class name - the part a caller can rely on."""
    try:
        request(api)
    except Exception as exc:  # noqa: BLE001 - the class name is the observation
        return type(exc).__name__
    return "ok"


def _real_service(state: str) -> Ppk2Service:
    clock = ManualClock()
    gateway = FakeProbeGateway(clock=clock)
    service = Ppk2Service(gateway, FakeCaptureRepository(), clock, stats_interval_s=0.05)
    listener = RecordingProbeListener()
    service.subscribe(listener)
    if state == "disconnected":
        return service
    if state == "error":
        gateway.open_error = GatewayError(GatewayErrorKind.OPEN_FAILED, "injected")
    service.connect(PORT)
    listener.wait_for_state(
        ProbeState.ERROR if state == "error" else ProbeState.CONNECTED, 2.0
    )
    if state == "connected_powered":
        service.set_dut_power(True, confirmed=True)
        wait_until(lambda: gateway.commands_of("set_dut_power") == [True], 2.0)
    elif state == "streaming":
        service.set_mode(MeasurementMode.AMPERE)
        service.start_measurement()
        listener.wait_for_state(ProbeState.STREAMING, 2.0)
    return service


def _fake_api(state: str) -> FakePpk2Api:
    api = FakePpk2Api()
    if state == "disconnected":
        return api
    if state == "error":
        api.seed(
            state=ProbeState.ERROR,
            port=PORT,
            error=ProbeErrorInfo("open_failed", "injected", 0),
        )
        return api
    live: dict[str, object] = {"state": ProbeState.CONNECTED, "port": PORT}
    if state == "connected_powered":
        live["dut_power"] = True
    elif state == "streaming":
        live.update(
            state=ProbeState.STREAMING,
            mode=MeasurementMode.AMPERE,
            identity=make_identity(),
            capture_active=True,
            capture_id="cap-1",
        )
    api.seed(**live)
    return api


@pytest.mark.parametrize("state", STATES)
@pytest.mark.parametrize("request_name", sorted(REQUESTS))
def test_fake_and_service_agree(request_name: str, state: str) -> None:
    request = REQUESTS[request_name]
    service = _real_service(state)
    try:
        expected = _outcome(request, service)
    finally:
        service.shutdown(2.0, finalize_timeout_s=2.0)
    assert _outcome(request, _fake_api(state)) == expected
