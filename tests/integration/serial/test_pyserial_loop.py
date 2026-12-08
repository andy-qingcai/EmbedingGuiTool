"""Integration tests over the real pyserial backends (loop:// and error paths).

No USB hardware is required: ``loop://`` is pyserial's in-process loopback and
the missing-device case exercises the real open-failure path.
"""

from __future__ import annotations

import pytest

from egt.shared.clock import ManualClock
from egt.tools.serial.application.ports import TransportError, TransportErrorKind
from egt.tools.serial.domain.config import SerialConfig
from egt.tools.serial.infrastructure.pyserial_transport import (
    PySerialTransport,
    PySerialTransportFactory,
)
from egt.tools.serial.infrastructure.virtual import (
    CompositeTransportFactory,
    PairTransportFactory,
    SimTransportFactory,
)


def make_composite() -> CompositeTransportFactory:
    return CompositeTransportFactory(
        [
            PairTransportFactory(),
            SimTransportFactory(ManualClock()),
            PySerialTransportFactory(),
        ]
    )


def test_loop_roundtrip_through_factory() -> None:
    factory = PySerialTransportFactory()
    config = SerialConfig("loop://integration", read_timeout=0.5, write_timeout=1.0)
    assert factory.supports("loop://integration") is True
    transport = factory.create(config)
    assert transport.is_open is False
    transport.open()
    assert transport.is_open is True

    payload = b"hello over loop\r\n"
    assert transport.write(payload) == len(payload)
    assert transport.read(0.5, 64) == payload

    # the loop buffer is drained: a bounded read returns b"" (not an error)
    assert transport.read(0.05, 64) == b""

    # write_timeout from the config reaches the serial object (bounded writes)
    assert transport._ser.write_timeout == 1.0  # noqa: SLF001

    transport.close()
    transport.close()  # idempotent
    assert transport.is_open is False


def test_loop_roundtrip_through_composite() -> None:
    composite = make_composite()
    transport = composite.create(SerialConfig("loop://composite"))
    assert isinstance(transport, PySerialTransport)
    transport.open()
    transport.write(b"routed")
    assert transport.read(0.5, 64) == b"routed"
    transport.close()


def test_composite_routes_all_offline_backends() -> None:
    composite = make_composite()
    assert composite.supports("pair://any#a")
    assert composite.supports("sim://sensor")
    assert composite.supports("loop://x")
    assert composite.supports("COM7")
    assert not composite.supports("bogus://x")
    with pytest.raises(TransportError) as exc_info:
        composite.create(SerialConfig("bogus://x"))
    assert exc_info.value.kind is TransportErrorKind.UNSUPPORTED


def test_real_open_failure_missing_device_is_open_failed() -> None:
    """The real pyserial open path on a device that cannot exist."""
    factory = PySerialTransportFactory()
    missing = "/dev/egt_definitely_missing_device__"
    transport = factory.create(SerialConfig(missing, read_timeout=0.1))
    with pytest.raises(TransportError) as exc_info:
        transport.open()
    assert exc_info.value.kind is TransportErrorKind.OPEN_FAILED
    assert exc_info.value.cause is not None
    # close stays safe on the failed transport
    transport.close()
    assert transport.is_open is False


def test_loop_binary_payload_integrity() -> None:
    transport = PySerialTransportFactory().create(
        SerialConfig("loop://bytes", read_timeout=0.5)
    )
    transport.open()
    payload = bytes(range(256)) * 4  # 1 KiB binary-safe
    transport.write(payload)
    received = bytearray()
    while len(received) < len(payload):
        received += transport.read(0.5, 65536)
    assert bytes(received) == payload
    transport.close()
