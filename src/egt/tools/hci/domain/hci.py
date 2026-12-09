"""The HCI packets inside a btsnoop log, described for a debugging reader.

Each btsnoop record starts with an H4 packet type byte; :func:`decode_packet`
turns that byte and what follows into a human-readable summary plus the fields
the detail view shows. Decoding is *best effort by design*: a log may hold
packets cut short or written by a stack this table does not know, and a decoder
that raised on them would hide the rest of the log. Anything unexpected becomes
a sentence (Chinese, user-visible) and the fields that could be read.

Covered: commands (opcode, OGF/OCF, parameters), events (Command Complete and
Status down to their opcode and status, Disconnect/Connection Complete, Number
Of Completed Packets, LE Meta with its sub-events and addresses), ACL (handle,
PB/BC flags, L2CAP header and CID), SCO and ISO (handle and length).
"""

from __future__ import annotations

from dataclasses import dataclass
from enum import Enum

#: H4 packet types.
H4_COMMAND = 0x01
H4_ACL = 0x02
H4_SCO = 0x03
H4_EVENT = 0x04
H4_ISO = 0x05

_COMMAND_HEADER_BYTES = 4
_ACL_HEADER_BYTES = 5
_SCO_HEADER_BYTES = 4
_ISO_HEADER_BYTES = 4


class PacketKind(str, Enum):
    """What an H4 packet type byte means."""

    COMMAND = "command"
    EVENT = "event"
    ACL = "acl"
    SCO = "sco"
    ISO = "iso"
    UNKNOWN = "unknown"


class Direction(str, Enum):
    """Which way a record travelled (btsnoop flags bit 0)."""

    SENT = "sent"  # host -> controller
    RECEIVED = "received"  # controller -> host


#: Opcode -> command name (full opcode = OGF << 10 | OCF). Common commands of a
#: Bluetooth bring-up; anything else is shown as ``OGF 0x.. OCF 0x..``.
COMMAND_NAMES: dict[int, str] = {
    0x0401: "Inquiry",
    0x0402: "Inquiry Cancel",
    0x0405: "Create Connection",
    0x0406: "Disconnect",
    0x0407: "Add SCO Connection",
    0x0409: "Accept Connection Request",
    0x040A: "Reject Connection Request",
    0x040B: "Create Connection Cancel",
    0x0411: "Authentication Requested",
    0x0413: "Set Connection Encryption",
    0x0419: "Remote Name Request",
    0x041A: "Remote Name Request Cancel",
    0x041B: "Read Remote Supported Features",
    0x041C: "Read Remote Extended Features",
    0x041D: "Read Remote Version Information",
    0x0C01: "Set Event Mask",
    0x0C03: "Reset",
    0x0C05: "Set Event Filter",
    0x0C08: "Flush",
    0x0C13: "Write Local Name",
    0x0C14: "Read Local Name",
    0x0C1A: "Write Scan Enable",
    0x0C1B: "Read Scan Enable",
    0x0C23: "Read Class of Device",
    0x0C24: "Write Class of Device",
    0x0C33: "Read Buffer Size",
    0x0C52: "Set Event Mask Page 2",
    0x0C56: "Write LE Host Support",
    0x0C57: "Read LE Host Support",
    0x1001: "Read Local Version Information",
    0x1002: "Read Local Supported Commands",
    0x1003: "Read Local Supported Features",
    0x1005: "Read Buffer Size",
    0x1009: "Read BD_ADDR",
    0x2001: "LE Set Event Mask",
    0x2002: "LE Read Buffer Size",
    0x2003: "LE Read Local Supported Features",
    0x2005: "LE Set Random Address",
    0x2006: "LE Set Advertising Parameters",
    0x2007: "LE Read Advertising Channel TX Power",
    0x2008: "LE Set Advertising Data",
    0x2009: "LE Set Scan Response Data",
    0x200A: "LE Set Advertising Enable",
    0x200B: "LE Set Scan Parameters",
    0x200C: "LE Set Scan Enable",
    0x200D: "LE Create Connection",
    0x200E: "LE Create Connection Cancel",
    0x200F: "LE Read Filter Accept List Size",
    0x2010: "LE Clear Filter Accept List",
    0x2011: "LE Add Device To Filter Accept List",
    0x2012: "LE Remove Device From Filter Accept List",
    0x2013: "LE Clear Resolving List",
    0x2016: "LE Read Remote Features",
    0x2027: "LE Read Maximum Data Length",
}

#: Event code -> event name.
EVENT_NAMES: dict[int, str] = {
    0x01: "Inquiry Complete",
    0x02: "Inquiry Result",
    0x03: "Connection Complete",
    0x04: "Connection Request",
    0x05: "Disconnect Complete",
    0x06: "Authentication Complete",
    0x07: "Remote Name Request Complete",
    0x08: "Encryption Change",
    0x0B: "Read Remote Supported Features Complete",
    0x0C: "Read Remote Version Information Complete",
    0x0E: "Command Complete",
    0x0F: "Command Status",
    0x10: "Hardware Error",
    0x12: "Role Change",
    0x13: "Number Of Completed Packets",
    0x1B: "Max Slots Change",
    0x1C: "Read Clock Offset Complete",
    0x1D: "Connection Packet Type Changed",
    0x22: "Inquiry Result with RSSI",
    0x23: "Read Remote Extended Features Complete",
    0x2C: "Synchronous Connection Complete",
    0x2D: "Synchronous Connection Changed",
    0x2E: "Sniff Subrating",
    0x2F: "Extended Inquiry Result",
    0x30: "Encryption Key Refresh Complete",
    0x31: "IO Capability Request",
    0x32: "IO Capability Response",
    0x33: "User Confirmation Request",
    0x34: "User Passkey Request",
    0x36: "Simple Pairing Complete",
    0x38: "Link Supervision Timeout Changed",
    0x3B: "User Passkey Notification",
    0x3C: "Keypress Notification",
    0x3D: "Remote Host Supported Features Notification",
    0x3E: "LE Meta",
    0x40: "Physical Link Complete",
    0x45: "Logical Link Complete",
    0x48: "Number Of Completed Data Blocks",
}

#: LE Meta sub-event code -> name.
LE_SUBEVENT_NAMES: dict[int, str] = {
    0x01: "LE Connection Complete",
    0x02: "LE Advertising Report",
    0x03: "LE Connection Update Complete",
    0x04: "LE Read Remote Features Complete",
    0x05: "LE Long Term Key Request",
    0x06: "LE Remote Connection Parameter Request",
    0x07: "LE Data Length Change",
    0x08: "LE Read Local P-256 Public Key Complete",
    0x09: "LE Generate DHKey Complete",
    0x0A: "LE Enhanced Connection Complete",
    0x0B: "LE Directed Advertising Report",
    0x0C: "LE PHY Update Complete",
    0x0D: "LE Extended Advertising Report",
    0x0E: "LE Periodic Advertising Sync Established",
    0x0F: "LE Periodic Advertising Report",
    0x10: "LE Periodic Advertising Sync Lost",
    0x11: "LE Scan Timeout",
    0x12: "LE Advertising Set Terminated",
    0x13: "LE Scan Request Received",
    0x14: "LE Channel Selection Algorithm",
    0x15: "LE Connectionless IQ Report",
    0x16: "LE Connection IQ Report",
    0x17: "LE CTE Request Failed",
    0x18: "LE Periodic Advertising Sync Transfer Received",
    0x19: "LE CIS Established",
    0x1A: "LE CIS Request",
    0x1B: "LE Create CIS Complete",
    0x1C: "LE Remove CIS Complete",
}

#: HCI error/status code -> name (the same table for Command Complete status and
#: Disconnect Complete reason).
STATUS_NAMES: dict[int, str] = {
    0x00: "成功",
    0x01: "Unknown HCI Command",
    0x02: "Unknown Connection Identifier",
    0x03: "Hardware Failure",
    0x04: "Page Timeout",
    0x05: "Authentication Failure",
    0x06: "PIN or Key Missing",
    0x07: "Memory Capacity Exceeded",
    0x08: "Connection Timeout",
    0x09: "Connection Limit Exceeded",
    0x0A: "Synchronous Connection Limit To A Device Exceeded",
    0x0B: "Connection Rejected due to Security Reasons",
    0x0C: "Connection Rejected due to Unacceptable BD_ADDR",
    0x0D: "Connection Terminated by Local Host",
    0x12: "Connection Terminated by User",
    0x13: "Connection Terminated due to Low Resources",
    0x14: "Connection Terminated due to Power Off",
    0x22: "LMP Response Timeout",
    0x23: "LMP Error Transaction Collision",
    0x24: "LMP PDU Not Allowed",
    0x28: "Instant Passed",
    0x29: "Pairing with Unit Key Not Supported",
    0x2A: "Different Transaction Collision",
    0x3B: "Unacceptable Connection Parameters",
    0x3D: "Connection Terminated due to MIC Failure",
    0x3E: "Connection Failed to be Established",
    0x42: "Unknown Advertising Identifier",
    0x43: "Limit Reached",
    0x44: "Operation Cancelled by Host",
    0x45: "Packet Too Long",
}

#: L2CAP channel identifier -> what runs on it.
L2CAP_CID_NAMES: dict[int, str] = {
    0x0001: "信令",
    0x0002: "无连接",
    0x0003: "AMP",
    0x0004: "ATT",
    0x0005: "LE 信令",
    0x0006: "SMP",
    0x0007: "BR/EDR SMP",
}

#: Connection role of a link (LE Connection Complete).
_ROLE_NAMES = {0x00: "Central", 0x01: "Peripheral", 0x02: "Observer", 0x03: "Broadcaster"}


@dataclass(frozen=True, slots=True)
class DecodedPacket:
    """One decoded HCI packet: a sentence, its fields, and what filtering needs."""

    kind: PacketKind
    summary: str
    fields: tuple[tuple[str, str], ...]
    opcode: int | None = None
    event_code: int | None = None
    #: LE Meta sub-event code, when there is one.
    subevent: int | None = None
    status: int | None = None
    #: Peer address (``AA:BB:CC:DD:EE:FF``), when the packet carries one.
    address: str | None = None


# ---- byte helpers (never raise on a short or malformed packet) ---------------------


def _u8(view: memoryview, offset: int) -> int | None:
    return int(view[offset]) if len(view) > offset else None


def _le16(view: memoryview, offset: int) -> int | None:
    if len(view) < offset + 2:
        return None
    return int(view[offset]) | int(view[offset + 1]) << 8


def _hex(view: memoryview) -> str:
    return " ".join(f"{byte:02x}" for byte in bytes(view))


def _address(view: memoryview) -> str:
    """An HCI address (LSB first on the wire) as ``AA:BB:CC:DD:EE:FF``."""
    return ":".join(f"{byte:02X}" for byte in reversed(bytes(view)))


def _opcode_label(opcode: int) -> str:
    name = COMMAND_NAMES.get(opcode)
    if name is not None:
        return name
    return f"OGF 0x{opcode >> 10:02x} OCF 0x{opcode & 0x3FF:03x}"


def status_text(code: int) -> str:
    """The HCI status as the display writes it: name (or number) plus the number."""
    name = STATUS_NAMES.get(code)
    if name is None:
        return f"未知状态 0x{code:02x}"
    return f"{name}（0x{code:02x}）"


# ---- commands ---------------------------------------------------------------------


def _decode_command(view: memoryview) -> DecodedPacket:
    fields: list[tuple[str, str]] = [("类型", "HCI Command")]
    opcode = _le16(view, 1)
    if opcode is None:
        fields.append(("原始长度", f"{len(view)} 字节"))
        return DecodedPacket(
            PacketKind.COMMAND, "命令数据太短（不足 3 字节，读不到 opcode）", tuple(fields)
        )
    ogf = opcode >> 10
    ocf = opcode & 0x3FF
    name = COMMAND_NAMES.get(opcode)
    param_length = _u8(view, 3)
    if param_length is None:
        params = view[len(view) :]
        summary = f"{_opcode_label(opcode)}（opcode 0x{opcode:04x}）：缺少参数长度字节"
        declared = None
    else:
        params = view[_COMMAND_HEADER_BYTES : _COMMAND_HEADER_BYTES + param_length]
        declared = param_length
        short = len(view) - _COMMAND_HEADER_BYTES < param_length
        summary = f"{_opcode_label(opcode)}（opcode 0x{opcode:04x}，参数 {len(params)} 字节）"
        if short:
            summary += f"：参数不完整（声明 {param_length} 字节，实际 {len(view) - 4} 字节）"

    fields.extend(
        [
            ("opcode", f"0x{opcode:04x}"),
            ("OGF", f"0x{ogf:02x}"),
            ("OCF", f"0x{ocf:03x}"),
            ("命令", name or "未知"),
            ("参数长度", "（缺）" if declared is None else str(declared)),
            ("参数", _hex(params) if params else "（空）"),
        ]
    )
    return DecodedPacket(PacketKind.COMMAND, summary, tuple(fields), opcode=opcode)


# ---- events -----------------------------------------------------------------------


def _decode_event(view: memoryview) -> DecodedPacket:
    fields: list[tuple[str, str]] = [("类型", "HCI Event")]
    event_code = _u8(view, 1)
    if event_code is None:
        fields.append(("原始长度", f"{len(view)} 字节"))
        return DecodedPacket(
            PacketKind.EVENT, "事件数据太短（不足 2 字节，读不到事件码）", tuple(fields)
        )
    name = EVENT_NAMES.get(event_code)
    param_length = _u8(view, 2)
    if param_length is None:
        params = view[3:]
        declared = None
    else:
        params = view[3 : 3 + param_length]
        declared = param_length
    summary = f"{name}（事件 0x{event_code:02x}）" if name else f"未知事件 0x{event_code:02x}"
    if declared is not None and len(view) - 3 < declared:
        summary += f"：参数不完整（声明 {declared} 字节，实际 {len(view) - 3} 字节）"

    fields.extend(
        [
            ("事件码", f"0x{event_code:02x}"),
            ("事件", name or "未知"),
            ("参数长度", "（缺）" if declared is None else str(declared)),
            ("参数", _hex(params) if params else "（空）"),
        ]
    )
    status: int | None = None
    address: str | None = None
    opcode: int | None = None
    subevent: int | None = None

    if event_code == 0x0E:
        opcode, status, suffix = _decode_command_complete(params, fields)
        summary += suffix
    elif event_code == 0x0F:
        status, opcode, suffix = _decode_command_status(params, fields)
        summary += suffix
    elif event_code == 0x05:
        status, summary = _decode_disconnect_complete(params, summary, fields)
    elif event_code == 0x03:
        status, address, summary = _decode_connection_complete(params, summary, fields)
    elif event_code == 0x13:
        summary = _decode_completed_packets(params, summary, fields)
    elif event_code == 0x3E:
        subevent, status, address, summary = _decode_le_meta(params, summary, fields)

    return DecodedPacket(
        PacketKind.EVENT,
        summary,
        tuple(fields),
        opcode=opcode,
        event_code=event_code,
        subevent=subevent,
        status=status,
        address=address,
    )


def _decode_command_complete(
    params: memoryview, fields: list[tuple[str, str]]
) -> tuple[int | None, int | None, str]:
    """Fill the Command Complete fields; returns ``(opcode, status, summary suffix)``."""
    count = _u8(params, 0)
    opcode = _le16(params, 1)
    returned = params[3:]
    status = _u8(returned, 0)
    if count is not None:
        fields.append(("剩余命令数", str(count)))
    if count == 0:
        return opcode, status, "：没有待完成的命令"
    if opcode is None:
        return opcode, status, "：读不到完成的 opcode"
    fields.extend(
        [
            ("完成的命令", _opcode_label(opcode)),
            ("opcode", f"0x{opcode:04x}"),
        ]
    )
    if status is not None:
        fields.append(("状态", status_text(status)))
        return opcode, status, f"：{_opcode_label(opcode)} · {status_text(status)}"
    return opcode, status, f"：{_opcode_label(opcode)}（没有返回参数）"


def _decode_command_status(
    params: memoryview, fields: list[tuple[str, str]]
) -> tuple[int | None, int | None, str]:
    """Fill the Command Status fields; returns ``(status, opcode, summary suffix)``."""
    status = _u8(params, 0)
    count = _u8(params, 1)
    opcode = _le16(params, 2)
    suffix = ""
    if status is not None:
        fields.append(("状态", status_text(status)))
        suffix = f"：{status_text(status)}"
    if count is not None:
        fields.append(("剩余命令数", str(count)))
    if opcode is not None:
        fields.extend(
            [("命令", _opcode_label(opcode)), ("opcode", f"0x{opcode:04x}")]
        )
        suffix += f" · {_opcode_label(opcode)}"
    return status, opcode, suffix


def _decode_disconnect_complete(
    params: memoryview, summary: str, fields: list[tuple[str, str]]
) -> tuple[int | None, str]:
    status = _u8(params, 0)
    raw_handle = _le16(params, 1)
    reason = _u8(params, 3)
    if raw_handle is not None:
        handle = raw_handle & 0x0FFF
        fields.append(("连接句柄", f"0x{handle:04x}"))
        summary += f"：handle 0x{handle:04x}"
    if status is not None:
        fields.append(("状态", status_text(status)))
    if reason is not None:
        fields.append(("断开原因", status_text(reason)))
        summary += f" · {status_text(reason)}"
    return status, summary


def _decode_connection_complete(
    params: memoryview, summary: str, fields: list[tuple[str, str]]
) -> tuple[int | None, str | None, str]:
    status = _u8(params, 0)
    raw_handle = _le16(params, 1)
    address = _address(params[3:9]) if len(params) >= 9 else None
    link_type = _u8(params, 9)
    encryption = _u8(params, 10)
    if status is not None:
        fields.append(("状态", status_text(status)))
        summary += f"：{status_text(status)}"
    if raw_handle is not None:
        handle = raw_handle & 0x0FFF
        fields.append(("连接句柄", f"0x{handle:04x}"))
        summary += f" · handle 0x{handle:04x}"
    if address is not None:
        fields.append(("对端地址", address))
        summary += f" · {address}"
    if link_type is not None:
        fields.append(("链路类型", hex(link_type)))
    if encryption is not None:
        fields.append(("加密", "已启用" if encryption else "未启用"))
    return status, address, summary


def _decode_completed_packets(
    params: memoryview, summary: str, fields: list[tuple[str, str]]
) -> str:
    count = _u8(params, 0)
    if count is None:
        return summary + "：参数太短"
    fields.append(("连接数", str(count)))
    parts: list[str] = []
    for item in range(min(count, 8)):
        handle = _le16(params, 1 + item * 4)
        packets = _le16(params, 3 + item * 4)
        if handle is None or packets is None:
            break
        parts.append(f"handle 0x{handle & 0x0FFF:04x} × {packets}")
        fields.append((f"连接 {item + 1}", f"handle 0x{handle & 0x0FFF:04x}，{packets} 包"))
    if parts:
        summary += "：" + "，".join(parts)
    if count > 8:
        summary += f"（只列出前 8 个，共 {count} 个）"
    return summary


def _decode_le_meta(
    params: memoryview, summary: str, fields: list[tuple[str, str]]
) -> tuple[int | None, int | None, str | None, str]:
    subevent = _u8(params, 0)
    if subevent is None:
        return None, None, None, summary + "：缺少子事件码"
    name = LE_SUBEVENT_NAMES.get(subevent)
    fields.extend(
        [
            ("LE 子事件", f"0x{subevent:02x}"),
            ("LE 子事件名", name or "未知"),
        ]
    )
    summary += f"：{name}（0x{subevent:02x}）" if name else f"：未知子事件 0x{subevent:02x}"
    payload = params[1:]
    status: int | None = None
    address: str | None = None

    if subevent == 0x02:  # LE Advertising Report
        reports = _u8(payload, 0)
        if reports is not None:
            fields.append(("广播数", str(reports)))
        if len(payload) >= 9:
            address = _address(payload[3:9])
            fields.append(("广播地址", address))
            fields.append(("地址类型", "随机" if payload[2] else "公共"))
        summary += f" · 广播 {reports} 个" if reports is not None else ""
        if address is not None:
            summary += f" · {address}"
    elif subevent in (0x01, 0x0A):  # LE Connection Complete / Enhanced
        status = _u8(payload, 0)
        raw_handle = _le16(payload, 1)
        role = _u8(payload, 3)
        if status is not None:
            fields.append(("状态", status_text(status)))
            summary += f" · {status_text(status)}"
        if raw_handle is not None:
            fields.append(("连接句柄", f"0x{raw_handle & 0x0FFF:04x}"))
            summary += f" · handle 0x{raw_handle & 0x0FFF:04x}"
        if role is not None:
            fields.append(("角色", _ROLE_NAMES.get(role, f"0x{role:02x}")))
        if len(payload) >= 11:
            address = _address(payload[5:11])
            fields.append(("对端地址", address))
            summary += f" · {address}"
    elif subevent == 0x0D:  # LE Extended Advertising Report
        reports = _u8(payload, 0)
        if reports is not None:
            fields.append(("广播数", str(reports)))
            summary += f" · 广播 {reports} 个"
    return subevent, status, address, summary


# ---- ACL / SCO / ISO ---------------------------------------------------------------


def _decode_acl(view: memoryview) -> DecodedPacket:
    fields: list[tuple[str, str]] = [("类型", "HCI ACL")]
    raw_handle = _le16(view, 1)
    data_length = _le16(view, 3)
    if raw_handle is None or data_length is None:
        fields.append(("原始长度", f"{len(view)} 字节"))
        return DecodedPacket(
            PacketKind.ACL, "ACL 数据太短（不足 5 字节，读不到句柄或长度）", tuple(fields)
        )
    handle = raw_handle & 0x0FFF
    pb = (raw_handle >> 12) & 0x3
    bc = (raw_handle >> 14) & 0x3
    data = view[_ACL_HEADER_BYTES : _ACL_HEADER_BYTES + data_length]
    summary = f"handle 0x{handle:04x} · PB {pb} BC {bc} · {data_length} 字节"
    if len(view) - _ACL_HEADER_BYTES < data_length:
        summary += f"（数据不完整：声明 {data_length}，实际 {len(view) - _ACL_HEADER_BYTES}）"

    fields.extend(
        [
            ("连接句柄", f"0x{handle:04x}"),
            ("PB", str(pb)),
            ("BC", str(bc)),
            ("数据长度", str(data_length)),
        ]
    )
    if len(data) >= 4:
        l2_length = _le16(data, 0)
        cid = _le16(data, 2)
        if l2_length is not None and cid is not None:
            cid_name = L2CAP_CID_NAMES.get(cid)
            l2_payload = data[4 : 4 + l2_length]
            payload_hex = _hex(l2_payload[:64])
            if len(l2_payload) > 64:
                payload_hex += " …"
            fields.extend(
                [
                    ("L2CAP 长度", str(l2_length)),
                    ("L2CAP CID", f"0x{cid:04x}"),
                    ("L2CAP 通道", cid_name or "未知"),
                    ("L2CAP payload 长度", str(len(l2_payload))),
                    ("L2CAP payload", payload_hex),
                ]
            )
            summary += f" · L2CAP CID 0x{cid:04x}"
            if cid_name is not None:
                summary += f"（{cid_name}）"
            summary += f" 长度 {l2_length}"
            if l2_length > len(data) - 4:
                summary += "（L2CAP 长度超出数据）"
    else:
        summary += " · 不足 L2CAP 头（4 字节）"
    return DecodedPacket(PacketKind.ACL, summary, tuple(fields))


def _decode_sco(view: memoryview) -> DecodedPacket:
    fields: list[tuple[str, str]] = [("类型", "HCI SCO")]
    raw_handle = _le16(view, 1)
    data_length = _u8(view, 3)
    if raw_handle is None or data_length is None:
        fields.append(("原始长度", f"{len(view)} 字节"))
        return DecodedPacket(
            PacketKind.SCO, "SCO 数据太短（不足 4 字节，读不到句柄或长度）", tuple(fields)
        )
    handle = raw_handle & 0x0FFF
    fields.extend([("连接句柄", f"0x{handle:04x}"), ("数据长度", str(data_length))])
    summary = f"handle 0x{handle:04x} · {data_length} 字节"
    if len(view) - _SCO_HEADER_BYTES < data_length:
        summary += f"（数据不完整：声明 {data_length}，实际 {len(view) - _SCO_HEADER_BYTES}）"
    return DecodedPacket(PacketKind.SCO, summary, tuple(fields))


def _decode_iso(view: memoryview) -> DecodedPacket:
    fields: list[tuple[str, str]] = [("类型", "HCI ISO")]
    raw_handle = _le16(view, 1)
    raw_length = _le16(view, 3)
    if raw_handle is None or raw_length is None:
        fields.append(("原始长度", f"{len(view)} 字节"))
        return DecodedPacket(
            PacketKind.ISO, "ISO 数据太短（不足 4 字节，读不到句柄或长度）", tuple(fields)
        )
    handle = raw_handle & 0x0FFF
    pb = (raw_handle >> 12) & 0x3
    timestamp_flag = (raw_handle >> 14) & 0x1
    data_length = raw_length & 0x3FFF
    fields.extend(
        [
            ("连接句柄", f"0x{handle:04x}"),
            ("PB", str(pb)),
            ("时间戳标志", str(timestamp_flag)),
            ("数据长度", str(data_length)),
        ]
    )
    summary = f"handle 0x{handle:04x} · PB {pb} TS {timestamp_flag} · {data_length} 字节"
    if len(view) - _ISO_HEADER_BYTES < data_length:
        summary += f"（数据不完整：声明 {data_length}，实际 {len(view) - _ISO_HEADER_BYTES}）"
    return DecodedPacket(PacketKind.ISO, summary, tuple(fields))


# ---- entry point -------------------------------------------------------------------


def decode_packet(payload: memoryview | bytes) -> DecodedPacket:
    """Describe one H4 packet (the first byte is the packet type).

    Never raises for a malformed packet: a short or unknown one becomes a
    sentence and, where possible, the bytes it did have.
    """
    view = payload if isinstance(payload, memoryview) else memoryview(payload)
    if len(view) == 0:
        return DecodedPacket(PacketKind.UNKNOWN, "空记录（没有 H4 包类型字节）", ())
    packet_type = int(view[0])
    if packet_type == H4_COMMAND:
        return _decode_command(view)
    if packet_type == H4_ACL:
        return _decode_acl(view)
    if packet_type == H4_SCO:
        return _decode_sco(view)
    if packet_type == H4_EVENT:
        return _decode_event(view)
    if packet_type == H4_ISO:
        return _decode_iso(view)
    return DecodedPacket(
        PacketKind.UNKNOWN,
        f"未知 H4 包类型 0x{packet_type:02x}（{len(view)} 字节）",
        (("类型值", f"0x{packet_type:02x}"), ("原始长度", f"{len(view)} 字节")),
    )


def kind_of(packet_type: int | None) -> PacketKind:
    """The :class:`PacketKind` of an H4 type byte (``None`` -> unknown)."""
    if packet_type == H4_COMMAND:
        return PacketKind.COMMAND
    if packet_type == H4_ACL:
        return PacketKind.ACL
    if packet_type == H4_SCO:
        return PacketKind.SCO
    if packet_type == H4_EVENT:
        return PacketKind.EVENT
    if packet_type == H4_ISO:
        return PacketKind.ISO
    return PacketKind.UNKNOWN


def direction_of(sent: bool) -> Direction:
    return Direction.SENT if sent else Direction.RECEIVED
