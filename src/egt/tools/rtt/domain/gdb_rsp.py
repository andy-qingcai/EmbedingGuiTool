"""GDB Remote Serial Protocol: packets, escaping, commands, request/response.

Packet form::

    $<escaped payload>#<two hex digits of the sum of the escaped payload bytes>

The four characters ``#``, ``$``, ``}`` and ``*`` inside binary payloads are
escaped by a ``}`` followed by the byte XOR 0x20; a raw ``*`` in a received
payload is GDB's run-length marker (repeat the previous byte ``count - 29``
more times). ACK (``+``) and NAK (``-``) are single bytes outside the framing.

Only what the RTT tool needs is here - ``qSupported``, ``m`` (read memory) and
``M`` (write memory) - plus a client that turns a transport into those
requests. The transport is injected; :mod:`egt.tools.rtt.infrastructure` gives
it a socket, tests give it a loopback server or an in-memory double. Nothing
in this module opens a connection.
"""

from __future__ import annotations

import time
from collections import deque
from typing import Protocol, runtime_checkable

from egt.tools.rtt.domain.errors import (
    RspChecksumError,
    RspConnectionError,
    RspProtocolError,
    RspRemoteError,
    RspTimeoutError,
)

ACK = b"+"
NAK = b"-"
PACKET_START = ord("$")
PACKET_END = ord("#")
ESCAPE = ord("}")
RLE = ord("*")

#: An RSP packet is small; a reply larger than this means something is wrong.
MAX_PACKET_BYTES = 1 << 20

_ESCAPED = frozenset((ord("#"), ord("$"), ord("}"), ord("*")))


def checksum(payload: bytes) -> int:
    """The 8-bit sum of the transmitted payload bytes."""
    return sum(payload) & 0xFF


def escape_payload(data: bytes) -> bytes:
    """Escape the four bytes the framing cannot carry literally."""
    out = bytearray()
    for byte in data:
        if byte in _ESCAPED:
            out.append(ESCAPE)
            out.append(byte ^ 0x20)
        else:
            out.append(byte)
    return bytes(out)


def decode_payload(raw: bytes) -> bytes:
    """Undo escaping and GDB run-length encoding on a received payload.

    Escaping is applied first (a ``}``-escaped ``*`` is a literal star), then a
    raw ``*`` repeats the previous decoded byte. Both steps keep the checksum
    domain - the raw bytes - untouched; :func:`decode_packet` verifies it.
    """
    out = bytearray()
    index = 0
    while index < len(raw):
        byte = raw[index]
        if byte == ESCAPE:
            index += 1
            if index >= len(raw):
                raise RspProtocolError("转义字节后没有内容")
            out.append(raw[index] ^ 0x20)
        elif byte == RLE:
            index += 1
            if index >= len(raw):
                raise RspProtocolError("重复标记后没有计数")
            if not out:
                raise RspProtocolError("重复标记前没有字节")
            count = raw[index] - 29
            if count < 0:
                raise RspProtocolError(f"重复计数无效：{raw[index]!r}")
            out.extend([out[-1]] * count)
        else:
            out.append(byte)
        index += 1
    return bytes(out)


def encode_packet(payload: bytes) -> bytes:
    """``$payload#xx`` with escaping and checksum applied to the transmitted bytes."""
    escaped = escape_payload(payload)
    return b"$" + escaped + b"#" + f"{checksum(escaped):02x}".encode("ascii")


def decode_packet(raw: bytes) -> tuple[bytes, int]:
    """Decode one packet at ``raw[0]``; returns ``(payload, bytes consumed)``.

    Raises :class:`RspChecksumError` for a bad checksum and
    :class:`RspProtocolError` for a malformed frame. Trailing bytes after the
    packet are left for the caller.
    """
    if not raw or raw[0] != PACKET_START:
        raise RspProtocolError("数据包不以 '$' 开始")
    end = raw.find(b"#", 1)
    if end < 0:
        raise RspProtocolError("数据包缺少 '#' 结束符")
    if len(raw) < end + 3:
        raise RspProtocolError("数据包缺少校验和")
    try:
        expected = int(raw[end + 1 : end + 3], 16)
    except ValueError as exc:
        raise RspProtocolError(f"校验和不是十六进制：{raw[end + 1 : end + 3]!r}") from exc
    transmitted = bytes(raw[1:end])
    actual = checksum(transmitted)
    if actual != expected:
        raise RspChecksumError(f"校验和不符：包内 {expected:02x}，实际 {actual:02x}")
    return decode_payload(transmitted), end + 3


def read_memory_command(address: int, length: int) -> bytes:
    if address < 0 or length < 0:
        raise ValueError("address and length must be >= 0")
    return f"m{address:x},{length:x}".encode("ascii")


def write_memory_command(address: int, data: bytes) -> bytes:
    if address < 0:
        raise ValueError("address must be >= 0")
    return f"M{address:x},{len(data):x}:".encode("ascii") + data.hex().encode("ascii")


def parse_memory_reply(payload: bytes) -> bytes:
    """Hex reply of ``m`` -> bytes."""
    if payload.startswith(b"E"):
        raise RspRemoteError(payload)
    if not payload:
        raise RspProtocolError("读内存的回复是空的")
    if len(payload) % 2:
        raise RspProtocolError(f"读内存的十六进制回复长度是奇数：{len(payload)}")
    try:
        return bytes.fromhex(payload.decode("ascii"))
    except (UnicodeDecodeError, ValueError) as exc:
        raise RspProtocolError("读内存的回复不是十六进制") from exc


def parse_write_reply(payload: bytes) -> None:
    """``OK`` of ``M``; anything else is an error."""
    if payload == b"OK":
        return
    if payload.startswith(b"E"):
        raise RspRemoteError(payload)
    raise RspProtocolError(f"写内存的回复不是 OK：{payload!r}")


def parse_supported_reply(payload: bytes) -> dict[str, str]:
    """``qSupported`` reply (``key=value;key;...``) as a dictionary.

    A server that does not know the query may answer with an ``E`` packet; that
    is not fatal - the handshake then knows no features.
    """
    if payload.startswith(b"E"):
        return {}
    features: dict[str, str] = {}
    for part in payload.decode("ascii", errors="replace").split(";"):
        if not part:
            continue
        key, separator, value = part.partition("=")
        features[key] = value if separator else ""
    return features


def parse_stop_reply(payload: bytes) -> str:
    """The text of a ``?`` stop reply (``S05``/``T05...``/``W00``); ``E`` raises."""
    if payload.startswith(b"E"):
        raise RspRemoteError(payload)
    if not payload:
        raise RspProtocolError("停止原因的回复是空的")
    return payload.decode("ascii", errors="replace")


@runtime_checkable
class RspTransport(Protocol):
    """The bytes side of one GDB Server connection (a socket in production)."""

    def write(self, data: bytes) -> None: ...

    def read(self, size: int, timeout_s: float) -> bytes:
        """Up to ``size`` bytes; ``b""`` means the peer closed the connection."""

    def close(self) -> None: ...


class _Nak(Exception):
    """Internal: the server asked for a retransmission."""


class GdbRspClient:
    """One request at a time over a transport; no thread of its own.

    ``request`` sends a packet, skips ACKs and console-output (``O``) packets,
    verifies the checksum, ACKs a good packet (NAKs a bad one) and retries a
    NAKed request a bounded number of times. Timed-out requests raise - the
    caller decides whether that is fatal (for the RTT worker it is).
    """

    def __init__(
        self,
        transport: RspTransport,
        *,
        timeout_s: float = 2.0,
        max_retries: int = 3,
        chunk_size: int = 1024,
        console_limit: int = 64,
    ) -> None:
        if timeout_s <= 0:
            raise ValueError(f"timeout_s must be > 0, got {timeout_s!r}")
        if max_retries < 0:
            raise ValueError(f"max_retries must be >= 0, got {max_retries!r}")
        if chunk_size < 1:
            raise ValueError(f"chunk_size must be >= 1, got {chunk_size!r}")
        self._transport = transport
        self._timeout_s = timeout_s
        self._max_retries = max_retries
        self._chunk_size = chunk_size
        self._buffer = bytearray()
        self._console: deque[str] = deque(maxlen=max(console_limit, 1))

    @property
    def console(self) -> tuple[str, ...]:
        """Text the server sent out-of-band in ``O`` packets, oldest first."""
        return tuple(self._console)

    def request(self, payload: bytes) -> bytes:
        """Send ``payload`` and return the matching reply payload."""
        packet = encode_packet(payload)
        last: Exception | None = None
        for _attempt in range(self._max_retries + 1):
            self._transport.write(packet)
            try:
                return self._receive_packet(self._timeout_s)
            except _Nak as exc:
                last = exc
        raise RspProtocolError("GDB Server 没有接受请求（重传后仍失败）") from last

    def _read_more(self, deadline: float) -> None:
        remaining = deadline - time.monotonic()
        if remaining <= 0:
            raise RspTimeoutError("等待 GDB Server 回复超时")
        data = self._transport.read(4096, remaining)
        if not data:
            raise RspConnectionError("GDB Server 关闭了连接")
        self._buffer += data
        if len(self._buffer) > MAX_PACKET_BYTES:
            raise RspProtocolError("GDB Server 的回复过长")

    def _receive_packet(self, timeout_s: float) -> bytes:
        deadline = time.monotonic() + timeout_s
        bad_checksums = 0
        while True:
            if self._buffer:
                first = self._buffer[0]
                if first in (ord("+"), ord("-")):
                    del self._buffer[:1]
                    if first == ord("-"):
                        raise _Nak()
                    continue
                if first != PACKET_START:
                    raise RspProtocolError(f"收到意外的字节：{first:#04x}")
                end = self._buffer.find(b"#", 1)
                if end >= 0 and len(self._buffer) >= end + 3:
                    complete = bytes(self._buffer[: end + 3])
                    del self._buffer[: end + 3]
                    try:
                        payload = self._accept(complete)
                    except RspChecksumError as exc:
                        # The *server* sent a frame we could not verify: NAK it
                        # and wait for its retransmission. Our own request is
                        # not resent here - a received '-' is what does that.
                        self._transport.write(NAK)
                        bad_checksums += 1
                        if bad_checksums > self._max_retries:
                            raise RspChecksumError(
                                "GDB Server 的回复校验和连续不符"
                            ) from exc
                        continue
                    if self._is_console(payload):
                        self._note_console(payload[1:])
                        continue
                    return payload
            self._read_more(deadline)

    def _accept(self, packet: bytes) -> bytes:
        """Verify one framed packet, ACK it, and return its decoded payload."""
        payload, _consumed = decode_packet(packet)
        self._transport.write(ACK)
        return payload

    @staticmethod
    def _is_console(payload: bytes) -> bool:
        """``O<hex>`` is console text; ``OK`` (a write reply) is not.

        Both start with ``O``; only the console form is followed by hex digits,
        which is what tells them apart.
        """
        if not payload.startswith(b"O"):
            return False
        try:
            bytes.fromhex(payload[1:].decode("ascii"))
        except (UnicodeDecodeError, ValueError):
            return False
        return True

    def _note_console(self, hex_text: bytes) -> None:
        try:
            text = bytes.fromhex(hex_text.decode("ascii")).decode("utf-8", errors="replace")
        except (UnicodeDecodeError, ValueError):
            text = hex_text.decode("ascii", errors="replace")
        self._console.append(text)

    # ---- memory -------------------------------------------------------------------

    def read_memory(self, address: int, length: int, *, chunk_size: int | None = None) -> bytes:
        """Read ``length`` bytes in ``m`` requests of at most ``chunk_size``.

        A short reply ends the read (the range was cut short); an ``E`` reply
        raises :class:`RspRemoteError`.
        """
        if length < 0:
            raise ValueError(f"length must be >= 0, got {length!r}")
        if length == 0:
            return b""
        step = chunk_size or self._chunk_size
        if step < 1:
            raise ValueError("chunk_size must be >= 1")
        out = bytearray()
        while len(out) < length:
            want = min(step, length - len(out))
            reply = self.request(read_memory_command(address + len(out), want))
            data = parse_memory_reply(reply)
            if not data:
                break
            out += data
            if len(data) < want:
                break
        return bytes(out)

    def write_memory(self, address: int, data: bytes, *, chunk_size: int | None = None) -> None:
        """Write ``data`` in ``M`` requests of at most ``chunk_size`` bytes."""
        if address < 0:
            raise ValueError(f"address must be >= 0, got {address!r}")
        if not data:
            return
        step = chunk_size or self._chunk_size
        if step < 1:
            raise ValueError("chunk_size must be >= 1")
        offset = 0
        while offset < len(data):
            block = bytes(data[offset : offset + step])
            reply = self.request(write_memory_command(address + offset, block))
            parse_write_reply(reply)
            offset += len(block)

    # ---- handshake ----------------------------------------------------------------

    def query_supported(self) -> dict[str, str]:
        """Send ``qSupported``; a server that does not answer costs an empty map."""
        try:
            reply = self.request(b"qSupported")
        except RspTimeoutError:
            return {}
        return parse_supported_reply(reply)

    def stop_reason(self) -> str:
        """Send ``?`` and return the stop-reply text."""
        return parse_stop_reply(self.request(b"?"))

    def handshake(self) -> dict[str, str]:
        """``qSupported``, the one query J-Link GDB Server needs before ``m``/``M``.

        No particular reply shape is required: an empty packet, an unsupported
        ``E`` packet and a missing answer all leave a usable client. ``?`` is
        deliberately not sent - while the target runs it may wait for a stop,
        and this tool reads memory without halting the device.
        """
        return self.query_supported()


__all__ = [
    "ACK",
    "ESCAPE",
    "GdbRspClient",
    "MAX_PACKET_BYTES",
    "NAK",
    "PACKET_END",
    "PACKET_START",
    "RLE",
    "RspTransport",
    "checksum",
    "decode_packet",
    "decode_payload",
    "encode_packet",
    "escape_payload",
    "parse_memory_reply",
    "parse_stop_reply",
    "parse_supported_reply",
    "parse_write_reply",
    "read_memory_command",
    "write_memory_command",
]
