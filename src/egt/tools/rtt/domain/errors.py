"""Errors of the RTT context.

The display shows ``str(exc)`` for the requests it makes, so the sentences are
Chinese; the adapter wraps third-party exceptions (:class:`OSError` from a
socket) into the same hierarchy so an inner layer never depends on them.
"""

from __future__ import annotations

from egt.shared.errors import EgtError


class RttError(EgtError):
    """Base class of every RTT failure."""


class RttLayoutError(RttError):
    """The control block or one of its descriptors is not a usable RTT layout."""


class RttBufferError(RttError):
    """A ring buffer cannot be read or written (size, offsets, direction)."""


class RttMemoryError(RttError):
    """The target memory behind a descriptor could not be read or written."""


class RttStateError(RttError):
    """The request does not fit the current session state."""


class RttNotConnectedError(RttStateError):
    """No GDB Server session is open (or it failed and was closed)."""


class RttNotScannedError(RttStateError):
    """No RTT control block has been located yet."""


class RttChannelError(RttError):
    """The requested channel index is not a down channel of the control block."""


class RttConnectionError(RttError):
    """The GDB Server could not be reached (or the connection was closed)."""


class RspError(RttError):
    """Base class of GDB Remote Serial Protocol failures."""


class RspChecksumError(RspError):
    """A packet's checksum does not match its payload."""


class RspProtocolError(RspError):
    """The server sent something that is not a valid RSP packet or reply."""


class RspTimeoutError(RspError):
    """No complete packet arrived before the deadline."""


class RspConnectionError(RspError):
    """The transport closed while a packet was expected."""


class RspRemoteError(RspError):
    """The server answered with an ``E`` error packet."""

    def __init__(self, raw: bytes) -> None:
        self.raw = bytes(raw)
        text = self.raw.decode("ascii", errors="replace")
        super().__init__(f"GDB Server 返回错误：{text or '(空)'}")
