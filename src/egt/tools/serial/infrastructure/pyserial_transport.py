"""pyserial-backed transport adapter: the real-hardware ingestion backend.

Everything pyserial-specific stays here. The transport maps the neutral
:class:`~egt.tools.serial.domain.config.SerialConfig` onto pyserial keyword
arguments, wraps every third-party exception into an explicit
:class:`~egt.tools.serial.application.ports.TransportError` and guarantees that
no call blocks forever (bounded read timeout, mandatory write timeout).

Known behaviour (documented, by design for MVP):

* pyserial asserts DTR/RTS when opening a port, which resets some boards.
  Manual DTR/RTS control is intentionally NOT offered (it is an operation that
  must be explicitly confirmed by the user first).
* Reads never use ``cancel_read()``; the contract is short-timeout polling, so
  the transport never touches the serial object from a second thread.
"""

from __future__ import annotations

import errno
import logging
import re
from collections.abc import Callable
from typing import Any, Protocol

import serial

from egt.tools.serial.application.ports import TransportError, TransportErrorKind
from egt.tools.serial.domain.config import FlowControl, SerialConfig

_LOG = logging.getLogger(__name__)

#: Stage of a transport call; drives the error classifier.
_STAGE_OPEN = "open"
_STAGE_READ = "read"
_STAGE_WRITE = "write"

_STAGE_TEXT = {_STAGE_OPEN: "打开", _STAGE_READ: "读取", _STAGE_WRITE: "写入"}

#: Substrings in a pyserial message that unmistakably mean the device is gone.
_DEVICE_LOST_MARKERS = ("device disconnected", "multiple access")

#: OS-level error numbers that mean the device node vanished or the channel died.
_DEVICE_LOST_ERRNOS = frozenset({errno.ENODEV, errno.ENXIO, errno.EIO})

_ERRNO_IN_TEXT = re.compile(r"\[Errno (\d+)\]")

_SCHEME_RE = re.compile(r"^([A-Za-z][A-Za-z0-9+.-]*)://")

# Probe result cache for URL schemes (see _scheme_supported).
_SCHEME_SUPPORT: dict[str, bool] = {}


class SerialLike(Protocol):
    """The slice of the pyserial serial object the transport actually uses."""

    port: str | None
    timeout: float | None
    write_timeout: float | None
    is_open: bool

    def open(self) -> None: ...

    def close(self) -> None: ...

    def read(self, size: int = 1) -> bytes: ...

    def write(self, data: bytes) -> int: ...


#: Zero-argument factory returning a NOT-open serial object (injectable for tests).
SerialOpener = Callable[[], SerialLike]


def to_pyserial_kwargs(config: SerialConfig) -> dict[str, Any]:
    """Map a domain :class:`SerialConfig` onto pyserial constructor keywords.

    Pure function; the result feeds ``serial.Serial`` / ``serial.serial_for_url``.
    Domain ``Parity`` values already equal pyserial's one-letter constants.
    """
    flow = config.flow_control
    return {
        "baudrate": config.baudrate,
        "bytesize": config.bytesize,
        "parity": config.parity.value,
        "stopbits": config.stopbits,
        "xonxoff": flow is FlowControl.XON_XOFF,
        "rtscts": flow is FlowControl.RTS_CTS,
        "dsrdtr": flow is FlowControl.DSR_DTR,
        "timeout": config.read_timeout,
        "write_timeout": config.write_timeout,
    }


def endpoint_scheme(endpoint: str) -> str | None:
    """URL scheme of ``endpoint`` (``"loop"`` for ``loop://...``), ``None`` for device names."""
    match = _SCHEME_RE.match(endpoint)
    return match.group(1).lower() if match else None


def _exception_chain(exc: BaseException, limit: int = 4):
    """``exc`` plus its cause/context chain, bounded so cycles cannot hang us."""
    seen: set[int] = set()
    current: BaseException | None = exc
    for _ in range(limit + 1):
        if current is None or id(current) in seen:
            return
        seen.add(id(current))
        yield current
        current = current.__cause__ or current.__context__


def _errno_of(exc: BaseException) -> int | None:
    """First errno found on the exception or its OSError cause/context."""
    for item in _exception_chain(exc):
        code = getattr(item, "errno", None)
        if isinstance(code, int):
            return code
    return None


def _errno_in_text(exc: BaseException) -> int | None:
    """``[Errno N]`` parsed out of a pyserial message (pyserial wraps OSErrors verbatim)."""
    for item in _exception_chain(exc):
        match = _ERRNO_IN_TEXT.search(str(item))
        if match:
            return int(match.group(1))
    return None


def _is_device_lost(exc: BaseException) -> bool:
    """Whether the exception unmistakably means the device disappeared.

    Two independent signals, either is enough:

    * the pyserial disconnect message ("device reports readiness to read but
      returned no data (device disconnected or multiple access on port?)"), or
    * an OS errno of ENODEV / ENXIO / EIO, taken from the chain or the message.
    """
    for item in _exception_chain(exc):
        text = str(item).lower()
        if any(marker in text for marker in _DEVICE_LOST_MARKERS):
            return True
    codes = {_errno_of(exc), _errno_in_text(exc)}
    return any(code in _DEVICE_LOST_ERRNOS for code in codes)


def _classify(stage: str, exc: BaseException) -> TransportErrorKind:
    """Explicit classification table (read timeout is NOT device loss)."""
    if stage == _STAGE_OPEN:
        # Anything that fails opening (EBUSY, EACCES, ENOENT, already-open...)
        # is an open failure; finer text lives in the message/cause.
        return TransportErrorKind.OPEN_FAILED
    if isinstance(exc, serial.SerialTimeoutException):
        return TransportErrorKind.TIMEOUT
    if _is_device_lost(exc):
        return TransportErrorKind.DEVICE_LOST
    if stage == _STAGE_WRITE:
        return TransportErrorKind.WRITE_FAILED
    return TransportErrorKind.READ_FAILED


def _scheme_supported(scheme: str) -> bool:
    """Whether pyserial knows the URL scheme, probed against ``serial.serial_for_url``.

    A scheme counts as supported when ``serial_for_url(..., do_not_open=True)``
    resolves the protocol handler, even if it then rejects our probe endpoint
    (e.g. ``hwgrep`` needs a matching regexp). ``ValueError("invalid URL,
    protocol ... not known")`` is the one true "unsupported" signal.
    """
    cached = _SCHEME_SUPPORT.get(scheme)
    if cached is not None:
        return cached
    try:
        serial.serial_for_url(f"{scheme}://egt-scheme-probe", do_not_open=True)
    except serial.SerialException:
        supported = True  # handler resolved; the probe endpoint itself was rejected
    except ValueError:
        supported = False  # "invalid URL, protocol ... not known"
    except Exception:  # noqa: BLE001 - defensive: treat exotic failures as unsupported
        supported = False
    else:
        supported = True
    _SCHEME_SUPPORT[scheme] = supported
    return supported


class PySerialTransport:
    """Adapter around one pyserial serial object.

    The serial object constructor is injected so unit tests can feed a fake:
    ``PySerialTransport(opener, endpoint, *, write_timeout=5.0)`` where
    ``opener`` is a zero-argument callable returning a not-open serial-like
    object. ``open()`` is what actually invokes ``opener`` (and ``.open()``).
    """

    def __init__(
        self,
        opener: SerialOpener,
        endpoint: str,
        *,
        write_timeout: float = 5.0,
    ) -> None:
        self._opener = opener
        self._endpoint = endpoint
        self._write_timeout = write_timeout
        self._ser: SerialLike | None = None
        self._opened = False

    @property
    def endpoint(self) -> str:
        return self._endpoint

    @property
    def is_open(self) -> bool:
        return self._opened

    def open(self) -> None:
        """Open the endpoint. Idempotent while already open."""
        if self._opened:
            return
        try:
            ser = self._opener()
            if not ser.is_open:
                ser.open()
        except (serial.SerialException, OSError, ValueError) as exc:
            raise TransportError(
                _classify(_STAGE_OPEN, exc),
                f"打开端点 {self._endpoint} 失败：{exc}",
                cause=exc,
            ) from exc
        self._ser = ser
        self._opened = True

    def read(self, timeout: float, max_bytes: int = 65536) -> bytes:
        """Read up to ``max_bytes`` bytes, waiting at most ``timeout`` seconds.

        ``b""`` means nothing arrived (bounded poll), which is not an error.
        """
        ser = self._require(_STAGE_READ)
        # pyserial re-reads .timeout on every read() call, so a per-call value
        # is safe and keeps the poll interval under the caller's control.
        ser.timeout = timeout
        try:
            return bytes(ser.read(max_bytes))
        except (serial.SerialException, OSError) as exc:
            raise self._wrap(_STAGE_READ, exc) from exc

    def write(self, data: bytes) -> int:
        """Hand ``data`` fully to the endpoint; never blocks unboundedly.

        The write timeout (constructor argument, from ``SerialConfig``) is
        re-asserted before every write so flow-control stalls raise
        ``TransportError(TIMEOUT)`` instead of freezing the session thread.
        """
        ser = self._require(_STAGE_WRITE)
        ser.write_timeout = self._write_timeout
        try:
            written = ser.write(bytes(data))
        except (serial.SerialException, OSError) as exc:
            raise self._wrap(_STAGE_WRITE, exc) from exc
        return len(data) if written is None else int(written)

    def close(self) -> None:
        """Close the endpoint. Idempotent; safe on a never-opened transport.

        A failing close on a dead device is logged (as required: failures are
        recorded truthfully) but not raised - the caller is already on the
        shutdown path.
        """
        ser = self._ser
        self._ser = None
        self._opened = False
        if ser is None:
            return
        try:
            if ser.is_open:
                ser.close()
        except (serial.SerialException, OSError) as exc:
            _LOG.warning("关闭端点 %s 失败（设备可能已移除），已忽略：%s", self._endpoint, exc)

    # ---- internals -----------------------------------------------------------

    def _require(self, stage: str) -> SerialLike:
        ser = self._ser
        if ser is None or not self._opened:
            kind = (
                TransportErrorKind.READ_FAILED
                if stage == _STAGE_READ
                else TransportErrorKind.WRITE_FAILED
            )
            action = "读取" if stage == _STAGE_READ else "写入"
            raise TransportError(kind, f"{action}失败：端点 {self._endpoint} 尚未打开")
        return ser

    def _wrap(self, stage: str, exc: Exception) -> TransportError:
        return TransportError(
            _classify(stage, exc),
            f"{_STAGE_TEXT[stage]}端点 {self._endpoint} 失败：{exc}",
            cause=exc,
        )


class PySerialTransportFactory:
    """Creates :class:`PySerialTransport` for device names and pyserial URLs.

    ``supports()`` accepts any scheme-less device name plus every scheme
    pyserial actually resolves (determined at runtime by probing
    ``serial.serial_for_url(..., do_not_open=True)``: ``loop``, ``socket``,
    ``rfc2217``, ``spy``, ``alt``, ``hwgrep``, ``cp2110`` ...), never from a
    hardcoded memory of the list.
    """

    def supports(self, endpoint: str) -> bool:
        endpoint = endpoint.strip()
        if not endpoint:
            return False
        scheme = endpoint_scheme(endpoint)
        if scheme is None:
            return True  # a plain device name (COM3, /dev/cu.usbserial-...)
        return _scheme_supported(scheme)

    def create(self, config: SerialConfig) -> PySerialTransport:
        """Build a closed transport. Raises ``TransportError(UNSUPPORTED)`` for unknown schemes."""
        endpoint = config.endpoint
        kwargs = to_pyserial_kwargs(config)
        scheme = endpoint_scheme(endpoint)
        if scheme is None:
            opener: SerialOpener = self._device_opener(endpoint, kwargs)
        elif self.supports(endpoint):
            opener = self._url_opener(endpoint, kwargs)
        else:
            raise TransportError(
                TransportErrorKind.UNSUPPORTED,
                f"pyserial 后端不支持端点 {endpoint}（未知协议 {scheme}）",
            )
        return PySerialTransport(opener, endpoint, write_timeout=config.write_timeout)

    @staticmethod
    def _device_opener(endpoint: str, kwargs: dict[str, Any]) -> SerialOpener:
        def opener() -> SerialLike:
            ser = serial.Serial(port=None, **kwargs)  # noqa: B008 - constructed lazily in open()
            ser.port = endpoint
            return ser

        return opener

    @staticmethod
    def _url_opener(endpoint: str, kwargs: dict[str, Any]) -> SerialOpener:
        def opener() -> SerialLike:
            return serial.serial_for_url(endpoint, do_not_open=True, **kwargs)

        return opener
