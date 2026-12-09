"""Build btsnoop files and HCI packets byte by byte, for tests.

The real format is described in :mod:`egt.tools.hci.domain.btsnoop`; this module
writes the same bytes with ``struct`` so a test says exactly which field it is
exercising. No file is touched: every builder returns ``bytes``.
"""

from __future__ import annotations

import struct

from egt.tools.hci.domain.btsnoop import (
    DATALINK_H4,
    FLAG_COMMAND_OR_EVENT,
    FLAG_SENT,
    MAGIC,
    SUPPORTED_VERSION,
    YEAR_ZERO_TO_UNIX_US,
)

#: A fixed wall clock for assertions: 2023-11-14 22:13:20.123456 UTC.
UNIX_TS_US = 1_700_000_000_123_456
#: The same instant as btsnoop stores it (microseconds since year 0).
RAW_TS_US = UNIX_TS_US + YEAR_ZERO_TO_UNIX_US


def file_header(
    *,
    version: int = SUPPORTED_VERSION,
    datalink: int = DATALINK_H4,
    iso_time_us: int | None = None,
) -> bytes:
    """The 16-byte header, plus the optional 8-byte ISO time."""
    data = MAGIC + struct.pack(">II", version, datalink)
    if iso_time_us is not None:
        data += struct.pack(">Q", iso_time_us)
    return data


def record(
    packet: bytes,
    *,
    sent: bool = False,
    command_or_event: bool | None = None,
    timestamp_us: int = RAW_TS_US,
    drops: int = 0,
    original_length: int | None = None,
    included_length: int | None = None,
    extra_flags: int = 0,
) -> bytes:
    """One record: its 24-byte header and the included payload bytes."""
    payload = bytes(packet)
    flags = FLAG_SENT if sent else 0
    if command_or_event is None:
        command_or_event = payload[:1] in (b"\x01", b"\x04")
    if command_or_event:
        flags |= FLAG_COMMAND_OR_EVENT
    flags |= extra_flags
    original = len(payload) if original_length is None else original_length
    included = len(payload) if included_length is None else included_length
    body = payload[:included]
    return struct.pack(">IIIIQ", original, included, flags, drops, timestamp_us) + body


def btsnoop(
    *records: bytes,
    version: int = SUPPORTED_VERSION,
    datalink: int = DATALINK_H4,
    iso_time_us: int | None = None,
) -> bytes:
    """A whole file: header followed by the given records."""
    return file_header(version=version, datalink=datalink, iso_time_us=iso_time_us) + b"".join(
        records
    )


# ---- HCI packets ------------------------------------------------------------------


def command(opcode: int, params: bytes = b"") -> bytes:
    return b"\x01" + struct.pack("<H", opcode) + bytes([len(params)]) + params


def event(code: int, params: bytes = b"") -> bytes:
    return b"\x04" + bytes([code, len(params)]) + params


def acl(
    handle: int = 0x0040,
    payload: bytes = b"",
    *,
    cid: int = 0x0004,
    pb: int = 2,
    bc: int = 0,
) -> bytes:
    l2cap = struct.pack("<HH", len(payload), cid) + payload
    handle_flags = (handle & 0x0FFF) | ((pb & 0x3) << 12) | ((bc & 0x3) << 14)
    return b"\x02" + struct.pack("<HH", handle_flags, len(l2cap)) + l2cap


def sco(handle: int = 0x0040, payload: bytes = b"") -> bytes:
    return b"\x03" + struct.pack("<H", handle & 0x0FFF) + bytes([len(payload)]) + payload


def iso(handle: int = 0x0040, payload: bytes = b"", *, pb: int = 0) -> bytes:
    handle_flags = (handle & 0x0FFF) | ((pb & 0x3) << 12)
    return b"\x05" + struct.pack("<HH", handle_flags, len(payload)) + payload


def command_complete(
    opcode: int, *, status: int = 0, returned: bytes = b"", count: int = 1
) -> bytes:
    """The parameters of a Command Complete event."""
    return bytes([count]) + struct.pack("<H", opcode) + bytes([status]) + returned


def command_status(opcode: int, *, status: int = 0, count: int = 1) -> bytes:
    """The parameters of a Command Status event."""
    return bytes([status, count]) + struct.pack("<H", opcode)


def disconnect_complete(*, status: int = 0, handle: int = 0x0040, reason: int = 0x13) -> bytes:
    return bytes([status]) + struct.pack("<H", handle & 0x0FFF) + bytes([reason])


def connection_complete(
    *, status: int = 0, handle: int = 0x0040, address: bytes = b"\x01\x02\x03\x04\x05\x06"
) -> bytes:
    return bytes([status]) + struct.pack("<H", handle & 0x0FFF) + address + b"\x01\x00"


def completed_packets(pairs: list[tuple[int, int]]) -> bytes:
    params = bytes([len(pairs)])
    for handle, count in pairs:
        params += struct.pack("<HH", handle, count)
    return params


def le_advertising_report(
    address: bytes = b"\x01\x02\x03\x04\x05\x06", *, reports: int = 1, address_type: int = 0
) -> bytes:
    """Parameters of the LE Meta event for one advertising report."""
    one = bytes([0, address_type]) + address + b"\x00" + b"\xc0"
    return bytes([0x02, reports]) + one


def le_advertising_params_report(address: bytes) -> bytes:
    """Alias kept short: the LE Advertising Report parameters for one report."""
    return le_advertising_report(address)


def le_connection_complete(*, status: int = 0, handle: int = 0x0040) -> bytes:
    """Parameters of the LE Meta event for a connection complete."""
    return (
        bytes([0x01, status])
        + struct.pack("<H", handle & 0x0FFF)
        + b"\x01"  # role: peripheral
        + b"\x00"  # peer address type
        + b"\x0a\x0b\x0c\x0d\x0e\x0f"
    )
