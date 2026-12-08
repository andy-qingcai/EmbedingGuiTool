"""Unit tests for the pyserial transport adapter (fake serial objects only)."""

from __future__ import annotations

import errno
import logging

import pytest
import serial

from egt.tools.serial.application.ports import TransportError, TransportErrorKind
from egt.tools.serial.domain.config import FlowControl, Parity, SerialConfig
from egt.tools.serial.infrastructure.pyserial_transport import (
    PySerialTransport,
    PySerialTransportFactory,
    to_pyserial_kwargs,
)

DISCONNECTED_MESSAGE = (
    "device reports readiness to read but returned no data "
    "(device disconnected or multiple access on port?)"
)


class ScriptedSerial:
    """Minimal serial-like double: scripted outcomes, records every call."""

    def __init__(self) -> None:
        self.port: str | None = None
        self.timeout: float | None = None
        self.write_timeout: float | None = None
        self.is_open = False
        self.fail_open: Exception | None = None
        self.fail_close: Exception | None = None
        self.read_script: list[bytes | Exception] = []
        self.read_default: bytes = b""
        self.write_script: list[int | Exception] = []
        self.calls: list[str] = []
        self.read_sizes: list[int] = []
        self.written: list[bytes] = []

    def open(self) -> None:
        self.calls.append("open")
        if self.fail_open is not None:
            raise self.fail_open
        self.is_open = True

    def close(self) -> None:
        self.calls.append("close")
        if self.fail_close is not None:
            raise self.fail_close
        self.is_open = False

    def read(self, size: int = 1) -> bytes:
        self.calls.append(f"read({size})")
        self.read_sizes.append(size)
        if self.read_script:
            item = self.read_script.pop(0)
            if isinstance(item, Exception):
                raise item
            return item
        return self.read_default

    def write(self, data: bytes) -> int:
        self.calls.append(f"write({len(data)})")
        self.written.append(bytes(data))
        if self.write_script:
            item = self.write_script.pop(0)
            if isinstance(item, Exception):
                raise item
            return item
        return len(data)


def make_transport(ser: ScriptedSerial, endpoint: str = "/dev/test") -> PySerialTransport:
    """Transport over a scripted serial; the opener call count is kept for assertions."""
    opener_calls: list[int] = []

    def opener() -> ScriptedSerial:
        opener_calls.append(1)
        return ser

    transport = PySerialTransport(opener, endpoint, write_timeout=2.5)
    transport._opener_calls = opener_calls  # type: ignore[attr-defined]  # test bookkeeping
    return transport


# ---------------------------------------------------------------------------
# to_pyserial_kwargs: the full domain -> pyserial mapping
# ---------------------------------------------------------------------------


def test_kwargs_defaults() -> None:
    assert to_pyserial_kwargs(SerialConfig("/dev/x")) == {
        "baudrate": 115200,
        "bytesize": 8,
        "parity": "N",
        "stopbits": 1.0,
        "xonxoff": False,
        "rtscts": False,
        "dsrdtr": False,
        "timeout": 0.05,
        "write_timeout": 5.0,
    }


@pytest.mark.parametrize("parity", list(Parity))
def test_kwargs_parity_enumeration(parity: Parity) -> None:
    kwargs = to_pyserial_kwargs(SerialConfig("/dev/x", parity=parity))
    assert kwargs["parity"] == parity.value


@pytest.mark.parametrize(
    ("flow", "expected"),
    [
        (FlowControl.NONE, {"xonxoff": False, "rtscts": False, "dsrdtr": False}),
        (FlowControl.XON_XOFF, {"xonxoff": True, "rtscts": False, "dsrdtr": False}),
        (FlowControl.RTS_CTS, {"xonxoff": False, "rtscts": True, "dsrdtr": False}),
        (FlowControl.DSR_DTR, {"xonxoff": False, "rtscts": False, "dsrdtr": True}),
    ],
)
def test_kwargs_flow_control_enumeration(flow: FlowControl, expected: dict) -> None:
    kwargs = to_pyserial_kwargs(SerialConfig("/dev/x", flow_control=flow))
    for key, value in expected.items():
        assert kwargs[key] is value


@pytest.mark.parametrize("bytesize", [5, 6, 7, 8])
@pytest.mark.parametrize("stopbits", [1.0, 1.5, 2.0])
def test_kwargs_bytesize_and_stopbits(bytesize: int, stopbits: float) -> None:
    kwargs = to_pyserial_kwargs(SerialConfig("/dev/x", bytesize=bytesize, stopbits=stopbits))
    assert kwargs["bytesize"] == bytesize
    assert kwargs["stopbits"] == stopbits


def test_kwargs_timeouts_from_config() -> None:
    kwargs = to_pyserial_kwargs(SerialConfig("/dev/x", read_timeout=0.2, write_timeout=1.5))
    assert kwargs["timeout"] == 0.2
    assert kwargs["write_timeout"] == 1.5


# ---------------------------------------------------------------------------
# PySerialTransport lifecycle
# ---------------------------------------------------------------------------


def test_open_calls_opener_once_and_is_idempotent() -> None:
    ser = ScriptedSerial()
    transport = make_transport(ser)
    assert transport.is_open is False
    assert transport.endpoint == "/dev/test"
    transport.open()
    transport.open()  # second open must not re-invoke the opener
    assert transport.is_open is True
    assert ser.is_open is True
    assert len(transport._opener_calls) == 1  # type: ignore[attr-defined]
    assert ser.calls.count("open") == 1


def test_read_returns_scripted_data_and_sets_timeout() -> None:
    ser = ScriptedSerial()
    ser.read_script = [b"abc"]
    transport = make_transport(ser)
    transport.open()
    assert transport.read(0.2, 3) == b"abc"
    assert ser.timeout == 0.2
    assert ser.read_sizes[-1] == 3


def test_read_timeout_returns_empty_bytes() -> None:
    ser = ScriptedSerial()
    transport = make_transport(ser)
    transport.open()
    assert transport.read(0.01, 64) == b""  # b"" = nothing arrived, not an error


def test_read_before_open_raises_read_failed() -> None:
    transport = make_transport(ScriptedSerial())
    with pytest.raises(TransportError) as exc_info:
        transport.read(0.01, 64)
    assert exc_info.value.kind is TransportErrorKind.READ_FAILED


def test_write_returns_byte_count_and_reasserts_write_timeout() -> None:
    ser = ScriptedSerial()
    transport = make_transport(ser)
    transport.open()
    assert transport.write(b"hello") == 5
    assert ser.written == [b"hello"]
    assert ser.write_timeout == 2.5  # constructor value, re-asserted per write


def test_write_accepts_none_return_from_serial() -> None:
    ser = ScriptedSerial()
    ser.write_script = [None]  # some backends return None on success
    transport = make_transport(ser)
    transport.open()
    assert transport.write(b"x") == 1


def test_close_is_idempotent_and_safe_before_open() -> None:
    ser = ScriptedSerial()
    transport = make_transport(ser)
    transport.close()  # never opened: fine
    transport.open()
    transport.close()
    transport.close()
    assert transport.is_open is False
    assert ser.calls.count("close") == 1


TRANSPORT_LOGGER = "egt.tools.serial.infrastructure.pyserial_transport"


def test_close_failure_on_dead_device_is_logged_not_raised(
    caplog: pytest.LogCaptureFixture,
) -> None:
    ser = ScriptedSerial()
    ser.fail_close = serial.SerialException("device has gone away")
    transport = make_transport(ser)
    transport.open()
    with caplog.at_level(logging.WARNING, logger=TRANSPORT_LOGGER):
        transport.close()  # must not raise
    assert transport.is_open is False
    assert any("关闭端点" in record.message for record in caplog.records)


# ---------------------------------------------------------------------------
# Explicit error classification table
# ---------------------------------------------------------------------------


def _transport_with(ser: ScriptedSerial) -> PySerialTransport:
    transport = make_transport(ser)
    transport.open()
    return transport


def test_open_busy_is_open_failed() -> None:
    ser = ScriptedSerial()
    ser.fail_open = serial.SerialException("[Errno 16] could not open port: Resource busy")
    transport = make_transport(ser)
    with pytest.raises(TransportError) as exc_info:
        transport.open()
    assert exc_info.value.kind is TransportErrorKind.OPEN_FAILED
    assert exc_info.value.cause is ser.fail_open


def test_open_missing_device_is_open_failed() -> None:
    ser = ScriptedSerial()
    ser.fail_open = serial.SerialException(
        "[Errno 2] could not open port /dev/nope: No such file or directory",
    )
    ser.fail_open.__cause__ = FileNotFoundError(errno.ENOENT, "No such file or directory")
    transport = make_transport(ser)
    with pytest.raises(TransportError) as exc_info:
        transport.open()
    assert exc_info.value.kind is TransportErrorKind.OPEN_FAILED


def test_open_port_not_open_error_is_open_failed() -> None:
    # pyserial 3.5 has no PortAlreadyOpenError; PortNotOpenError is its
    # SerialException subclass for "operation on a closed port".
    ser = ScriptedSerial()
    ser.fail_open = serial.PortNotOpenError()  # fixed message, no arguments
    transport = make_transport(ser)
    with pytest.raises(TransportError) as exc_info:
        transport.open()
    assert exc_info.value.kind is TransportErrorKind.OPEN_FAILED


def test_open_permission_denied_is_open_failed() -> None:
    ser = ScriptedSerial()
    ser.fail_open = serial.SerialException("[Errno 13] Permission denied")
    transport = make_transport(ser)
    with pytest.raises(TransportError) as exc_info:
        transport.open()
    assert exc_info.value.kind is TransportErrorKind.OPEN_FAILED


def test_read_disconnect_message_is_device_lost() -> None:
    ser = ScriptedSerial()
    ser.read_script = [serial.SerialException(DISCONNECTED_MESSAGE)]
    transport = _transport_with(ser)
    with pytest.raises(TransportError) as exc_info:
        transport.read(0.01, 64)
    assert exc_info.value.kind is TransportErrorKind.DEVICE_LOST


def test_read_enodev_cause_is_device_lost() -> None:
    ser = ScriptedSerial()
    failure = serial.SerialException("read failed")
    failure.__cause__ = OSError(errno.ENODEV, "No such device")
    ser.read_script = [failure]
    transport = _transport_with(ser)
    with pytest.raises(TransportError) as exc_info:
        transport.read(0.01, 64)
    assert exc_info.value.kind is TransportErrorKind.DEVICE_LOST


def test_read_eio_errno_is_device_lost() -> None:
    ser = ScriptedSerial()
    ser.read_script = [OSError(errno.EIO, "I/O error")]
    transport = _transport_with(ser)
    with pytest.raises(TransportError) as exc_info:
        transport.read(0.01, 64)
    assert exc_info.value.kind is TransportErrorKind.DEVICE_LOST


def test_read_generic_failure_is_read_failed() -> None:
    ser = ScriptedSerial()
    ser.read_script = [serial.SerialException("something else went wrong")]
    transport = _transport_with(ser)
    with pytest.raises(TransportError) as exc_info:
        transport.read(0.01, 64)
    assert exc_info.value.kind is TransportErrorKind.READ_FAILED


def test_read_non_device_errno_oserror_is_read_failed() -> None:
    ser = ScriptedSerial()
    ser.read_script = [OSError(errno.EINVAL, "Invalid argument")]
    transport = _transport_with(ser)
    with pytest.raises(TransportError) as exc_info:
        transport.read(0.01, 64)
    assert exc_info.value.kind is TransportErrorKind.READ_FAILED


def test_write_timeout_is_timeout_kind() -> None:
    ser = ScriptedSerial()
    ser.write_script = [serial.SerialTimeoutException("Write timeout")]
    transport = _transport_with(ser)
    with pytest.raises(TransportError) as exc_info:
        transport.write(b"stuck")
    assert exc_info.value.kind is TransportErrorKind.TIMEOUT


def test_write_generic_failure_is_write_failed() -> None:
    ser = ScriptedSerial()
    ser.write_script = [serial.SerialException("port broke while writing")]
    transport = _transport_with(ser)
    with pytest.raises(TransportError) as exc_info:
        transport.write(b"data")
    assert exc_info.value.kind is TransportErrorKind.WRITE_FAILED


def test_write_disconnect_message_is_device_lost() -> None:
    ser = ScriptedSerial()
    ser.write_script = [serial.SerialException(DISCONNECTED_MESSAGE)]
    transport = _transport_with(ser)
    with pytest.raises(TransportError) as exc_info:
        transport.write(b"data")
    assert exc_info.value.kind is TransportErrorKind.DEVICE_LOST


def test_error_messages_are_user_facing_chinese() -> None:
    ser = ScriptedSerial()
    ser.fail_open = serial.SerialException("[Errno 16] busy")
    transport = make_transport(ser, endpoint="/dev/cu.demo")
    with pytest.raises(TransportError) as exc_info:
        transport.open()
    assert "/dev/cu.demo" in exc_info.value.message
    assert "打开" in exc_info.value.message


# ---------------------------------------------------------------------------
# PySerialTransportFactory: endpoint classification
# ---------------------------------------------------------------------------


@pytest.mark.parametrize("device", ["COM3", "/dev/cu.usbserial-1420", "/dev/ttyUSB0"])
def test_factory_supports_device_names(device: str) -> None:
    assert PySerialTransportFactory().supports(device) is True


@pytest.mark.parametrize("url", ["loop://", "socket://127.0.0.1:9000", "rfc2217://host:7000", "spy://COM1"])
def test_factory_supports_pyserial_url_schemes(url: str) -> None:
    assert PySerialTransportFactory().supports(url) is True


@pytest.mark.parametrize("endpoint", ["", "   ", "pair://lab#a", "sim://sensor", "bogus://whatever"])
def test_factory_rejects_foreign_endpoints(endpoint: str) -> None:
    assert PySerialTransportFactory().supports(endpoint) is False


def test_factory_create_builds_unopened_device_serial() -> None:
    factory = PySerialTransportFactory()
    config = SerialConfig(
        "/dev/ttyTEST",
        baudrate=9600,
        bytesize=7,
        parity=Parity.EVEN,
        stopbits=2.0,
        flow_control=FlowControl.RTS_CTS,
        read_timeout=0.3,
        write_timeout=2.0,
    )
    transport = factory.create(config)
    assert isinstance(transport, PySerialTransport)
    ser = transport._opener()  # noqa: SLF001 - white-box: construct without opening
    assert ser.port == "/dev/ttyTEST"
    assert ser.is_open is False
    assert ser.baudrate == 9600
    assert ser.bytesize == 7
    assert ser.parity == "E"
    assert ser.stopbits == 2.0
    assert ser.rtscts is True
    assert ser.xonxoff is False
    assert ser.dsrdtr is False
    assert ser.timeout == 0.3
    assert ser.write_timeout == 2.0


def test_factory_create_builds_url_transport_without_opening() -> None:
    transport = PySerialTransportFactory().create(SerialConfig("loop://factory-test"))
    ser = transport._opener()  # noqa: SLF001
    assert ser.port == "loop://factory-test"
    assert ser.is_open is False


def test_factory_create_rejects_unsupported_endpoint() -> None:
    with pytest.raises(TransportError) as exc_info:
        PySerialTransportFactory().create(SerialConfig("pair://x#a"))
    assert exc_info.value.kind is TransportErrorKind.UNSUPPORTED
