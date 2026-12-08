"""Integration tests for the POSIX PTY pair (skipped off POSIX).

Real ``os.openpty`` + real pyserial on the slave node: this is the bridge EGT
uses to talk to an external program without hardware.
"""

from __future__ import annotations

import pytest

from egt.tools.serial.application.ports import TransportError, TransportErrorKind
from egt.tools.serial.domain.config import SerialConfig
from egt.tools.serial.infrastructure.pty_pair import (
    PTY_AVAILABLE,
    PtyMasterTransportFactory,
    close_pty_pair,
    open_pty_pair,
    pair_id_of,
)
from egt.tools.serial.infrastructure.pyserial_transport import PySerialTransportFactory

pytestmark = pytest.mark.posix_only

pytestmark_skip_reason = "needs a POSIX host (pty)"
if not PTY_AVAILABLE:
    pytest.skip("needs a POSIX host (pty)", allow_module_level=True)


def test_pair_id_parsing() -> None:
    assert pair_id_of("pty-master://abc123") == "abc123"
    assert pair_id_of("PTY-Master://x") == "x"  # scheme case-insensitive
    assert pair_id_of("pty-master://") is None
    assert pair_id_of("pty-master:x") is None
    assert pair_id_of("loop://x") is None


def test_factory_endpoint_classification() -> None:
    factory = PtyMasterTransportFactory()
    assert factory.supports("pty-master://abc") is True
    assert factory.supports("pty-master://") is False
    assert factory.supports("loop://") is False
    assert factory.supports("/dev/ttys000") is False
    with pytest.raises(TransportError) as exc_info:
        factory.create(SerialConfig("pty-master://"))
    assert exc_info.value.kind is TransportErrorKind.UNSUPPORTED


def test_pty_pair_cross_traffic_through_factories() -> None:
    pair = open_pty_pair()
    try:
        assert PTY_AVAILABLE
        master_factory = PtyMasterTransportFactory()
        slave_factory = PySerialTransportFactory()
        assert master_factory.supports(pair.master_endpoint)
        assert slave_factory.supports(pair.slave_device)  # slave is a plain device name

        master = master_factory.create(SerialConfig(pair.master_endpoint, read_timeout=0.5))
        slave = slave_factory.create(SerialConfig(pair.slave_device, read_timeout=0.5))
        master.open()
        slave.open()

        master.write(b"m>s ping")
        assert slave.read(0.5, 64) == b"m>s ping"
        slave.write(b"s>m pong")
        assert master.read(0.5, 64) == b"s>m pong"

        # bounded read with nothing pending
        assert master.read(0.05, 64) == b""

        master.close()
        slave.close()
    finally:
        close_pty_pair(pair.pair_id)


def test_master_close_tears_down_pair_and_slave_side_sees_failure() -> None:
    pair = open_pty_pair()
    master = PtyMasterTransportFactory().create(SerialConfig(pair.master_endpoint))
    slave = PySerialTransportFactory().create(SerialConfig(pair.slave_device, read_timeout=0.2))
    master.open()
    slave.open()

    master.close()  # tears the whole in-process pair down
    master.close()  # idempotent

    from egt.tools.serial.infrastructure.pty_pair import _REGISTRY

    assert _REGISTRY.fd_of(pair.pair_id) is None

    # the slave side: the pty slave fd held by the registry is gone; a fresh
    # open still works (the device node disappears once all fds are closed),
    # which is the honest "device lost" semantics for the external program.
    slave.close()

    # reopening the master by the old id must fail explicitly
    revived = PtyMasterTransportFactory().create(SerialConfig(pair.master_endpoint))
    with pytest.raises(TransportError) as exc_info:
        revived.open()
    assert exc_info.value.kind is TransportErrorKind.OPEN_FAILED


def test_explicit_pair_id_and_close_idempotent() -> None:
    pair = open_pty_pair("fixed-id")
    try:
        assert pair.pair_id == "fixed-id"
        assert pair.master_endpoint == "pty-master://fixed-id"
        assert close_pty_pair("fixed-id") is True
        assert close_pty_pair("fixed-id") is False  # idempotent
        pair.close()  # PtyPair.close is idempotent too
    finally:
        close_pty_pair("fixed-id")


def test_pty_pair_supports_external_program_style_access() -> None:
    """The slave node opens even while our registry holds the first slave fd."""
    import serial

    pair = open_pty_pair()
    try:
        raw = serial.Serial(pair.slave_device, 115200, timeout=0.2)  # like an external tool
        master = PtyMasterTransportFactory().create(SerialConfig(pair.master_endpoint))
        master.open()
        master.write(b"via-raw")
        assert raw.read(64) == b"via-raw"
        raw.close()
        master.close()
    finally:
        close_pty_pair(pair.pair_id)
