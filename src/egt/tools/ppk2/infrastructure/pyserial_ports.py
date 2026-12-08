"""pyserial-backed byte channel for the PPK2 USB CDC port.

The PPK2 exposes a CDC-ACM serial port whose baud rate is ignored by the
device (convention: 9600, see ``docs/NOTES.md`` §1). Everything pyserial
specific stays in this module: opening the port, enumerating the candidate
ports worth probing and classifying the third-party exceptions into the
explicit :class:`~egt.tools.ppk2.application.ports.GatewayErrorKind` values.
"""

from __future__ import annotations

import errno
import logging
import re
from collections.abc import Callable
from typing import Any

import serial

from egt.tools.ppk2.application.ports import GatewayError, GatewayErrorKind, SerialBytePort

_LOG = logging.getLogger(__name__)

#: CDC ignores the baud rate; 9600 is the convention used by every PPK2 tool.
BAUD_RATE = 9600

#: OS-level errnos that mean "could not open the port in the first place".
_OPEN_FAILED_ERRNOS = frozenset({errno.EBUSY, errno.EACCES, errno.ENOENT})

#: OS-level errnos that mean the device node vanished or the channel died.
_DEVICE_LOST_ERRNOS = frozenset({errno.ENODEV, errno.ENXIO, errno.EIO})

#: Substrings in a pyserial message that unmistakably mean the device is gone.
_DEVICE_LOST_MARKERS = ("device disconnected", "multiple access")

_ERRNO_IN_TEXT = re.compile(r"\[Errno (\d+)\]")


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
    """``[Errno N]`` parsed out of a pyserial message (it wraps OSErrors verbatim)."""
    for item in _exception_chain(exc):
        match = _ERRNO_IN_TEXT.search(str(item))
        if match:
            return int(match.group(1))
    return None


def classify_serial_error(exc: BaseException) -> GatewayErrorKind:
    """Map a pyserial/OSError onto an explicit gateway failure kind.

    EBUSY/EACCES/ENOENT mean the port could not be opened (busy, permissions,
    missing) -> OPEN_FAILED. ENODEV/ENXIO/EIO and pyserial's disconnect
    message mean the device node vanished -> DEVICE_LOST. Anything else -> IO.
    """
    for item in _exception_chain(exc):
        text = str(item).lower()
        if any(marker in text for marker in _DEVICE_LOST_MARKERS):
            return GatewayErrorKind.DEVICE_LOST
    codes = {_errno_of(exc), _errno_in_text(exc)}
    if codes & _DEVICE_LOST_ERRNOS:
        return GatewayErrorKind.DEVICE_LOST
    if codes & _OPEN_FAILED_ERRNOS:
        return GatewayErrorKind.OPEN_FAILED
    return GatewayErrorKind.IO


def wrap_serial_error(port: str, exc: Exception) -> GatewayError:
    """Wrap a pyserial exception with its classification and a Chinese message."""
    kind = classify_serial_error(exc)
    if kind is GatewayErrorKind.OPEN_FAILED:
        text = f"打开串口 {port} 失败：{exc}"
    elif kind is GatewayErrorKind.DEVICE_LOST:
        text = f"串口 {port} 已断开或设备消失：{exc}"
    else:
        text = f"串口 {port} 输入/输出失败：{exc}"
    return GatewayError(kind, text, cause=exc)


class PySerialPortFactory:
    """Opens one PPK2 CDC port as a raw :class:`SerialBytePort`.

    Callable with ``(port, timeout)`` so it satisfies the ``SerialPortFactory``
    port directly: ``Ppk2Gateway(factory=PySerialPortFactory())``. The read
    timeout doubles as the blocking bound of every ``read()`` call (short
    polling, never an unbounded block). Every third-party exception is wrapped
    into a :class:`GatewayError` with an explicit kind.
    """

    def __call__(self, port: str, timeout: float) -> SerialBytePort:
        try:
            # pyserial asserts DTR/RTS on open; the PPK2 ignores modem lines
            # (documented device behaviour, no user-visible action needed).
            return serial.Serial(port, baudrate=BAUD_RATE, timeout=timeout)
        except (serial.SerialException, OSError, ValueError) as exc:
            raise wrap_serial_error(port, exc) from exc


#: Nordic Semiconductor's USB vendor id. A PPK2 runs Nordic's firmware and
#: carries Nordic's descriptors on every platform pyserial reads them from
#: (IOKit ``idVendor``, sysfs ``idVendor``, the Windows hardware id).
NORDIC_VID = 0x1915


def list_serial_ports() -> list[Any]:
    """pyserial's port list - the one place ``comports()`` is called."""
    import serial.tools.list_ports

    return list(serial.tools.list_ports.comports())


def _usb_vid(info: Any) -> int | None:
    vid = getattr(info, "vid", None)
    return vid if isinstance(vid, int) and not isinstance(vid, bool) else None


def is_ppk2_candidate(info: Any) -> bool:
    """Do the USB descriptors of ``info`` identify a Nordic device that may be probed?

    Deliberately narrower than "any usbmodem port" (which is what the
    reference implementation accepted): discovery *opens* every candidate to
    send it 0x19, and opening a port toggles DTR - which resets unrelated dev
    boards (Arduino/ESP32-style auto-reset) that may well be sitting on the
    bench next to the PPK2. So only devices that announce themselves as
    Nordic hardware are touched: a product/description naming the PPK2, a
    Nordic manufacturer string, or Nordic's vendor id. Anything else is never
    opened by a scan; :func:`other_usb_serial_ports` lists it for the user to
    pick by hand.

    The price of matching "Nordic" rather than "PPK2": other Nordic boards
    (nRF52 DKs, dongles) share the vendor id, so a scan opens their ports
    too. The rule was not narrowed further (say, by product id) because no
    real device was at hand to confirm the PPK2's descriptors on every
    platform; narrow it once that has been checked on hardware.
    """
    product = str(getattr(info, "product", None) or "")
    description = str(getattr(info, "description", None) or "")
    manufacturer = str(getattr(info, "manufacturer", None) or "")
    if "PPK2" in f"{product} {description}".upper():
        return True
    if "NORDIC" in manufacturer.upper():
        return True
    return _usb_vid(info) == NORDIC_VID


def _is_usb(info: Any) -> bool:
    return _usb_vid(info) is not None


def candidate_ports() -> list[str]:
    """Serial ports the discovery may open: the ones that look like a PPK2.

    Cross-platform by construction (the USB descriptor fields pyserial fills
    on macOS, Linux and Windows), so a Linux ``/dev/ttyACM*`` is recognised
    just like a macOS ``/dev/cu.usbmodem*`` or a Windows ``COM*``. Non-USB
    system ports (Bluetooth, ``debug-console``) have no vendor id and never
    match; ports whose descriptors are unknown are not opened automatically.
    """
    return [
        info.device
        for info in list_serial_ports()
        if info.device and is_ppk2_candidate(info)
    ]


def other_usb_serial_ports() -> list[tuple[str, str]]:
    """USB serial ports a scan will not open: ``(device, description)``.

    For a manual "connect anyway" choice - a PPK2 whose descriptors were not
    recognised ends up here, and opening a port the user picked is consent.
    """
    out: list[tuple[str, str]] = []
    for info in list_serial_ports():
        if info.device and _is_usb(info) and not is_ppk2_candidate(info):
            out.append((info.device, str(getattr(info, "description", None) or "")))
    return out


#: Injected default so the gateway can enumerate ports without pyserial in tests.
CandidatePortsFn = Callable[[], list[str]]
