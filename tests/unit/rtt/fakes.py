"""Test doubles and a synthetic RTT target for the RTT tests.

:func:`build_rtt_image` lays out a control block exactly as
:mod:`egt.tools.rtt.domain.layout` parses it: the signature and counters, the
descriptors, then the ring data (for the simple layout the parser derives the
data addresses, so they must sit right after the table) and the channel names.
Every test starts from that instead of hand-writing offsets.
"""

from __future__ import annotations

import socket
import threading
import time
from dataclasses import dataclass

from egt.tools.rtt.application.dtos import RttDataEvent, RttLogEvent, RttSnapshot
from egt.tools.rtt.domain.errors import RttConnectionError, RttMemoryError
from egt.tools.rtt.domain.layout import (
    CONTROL_BLOCK_HEADER_SIZE,
    RTT_ID_FIELD,
    BufferLayout,
    RttChannel,
    RttControlBlock,
    parse_control_block,
)
from egt.tools.rtt.domain.ring import free_bytes

#: A Cortex-M-like base: high enough that a pointer never looks like a size.
DEFAULT_BASE = 0x20000000


@dataclass(frozen=True, slots=True)
class ChannelSpec:
    """How one channel is laid out in the synthetic image."""

    name: str
    size: int
    flags: int = 0
    wr_off: int = 0
    rd_off: int = 0


class MemoryImage:
    """A byte array at an absolute base address, with a lock for the fake server."""

    def __init__(self, base: int = DEFAULT_BASE, size: int = 0x1000) -> None:
        self.base = base
        self._data = bytearray(size)
        self._lock = threading.RLock()

    def __len__(self) -> int:
        return len(self._data)

    def blob(self) -> bytes:
        with self._lock:
            return bytes(self._data)

    def read(self, address: int, length: int) -> bytes:
        with self._lock:
            start = address - self.base
            if start < 0:
                raise RttMemoryError(f"address {address:#x} is below the image")
            if start >= len(self._data):
                raise RttMemoryError(f"address {address:#x} is past the image")
            end = min(start + length, len(self._data))
            return bytes(self._data[start:end])

    def write(self, address: int, data: bytes) -> None:
        with self._lock:
            start = address - self.base
            if start < 0 or start + len(data) > len(self._data):
                raise RttMemoryError(
                    f"write {len(data)} bytes at {address:#x} is outside the image"
                )
            self._data[start : start + len(data)] = data

    def u32(self, address: int) -> int:
        return int.from_bytes(self.read(address, 4), "little")

    def set_u32(self, address: int, value: int) -> None:
        self.write(address, value.to_bytes(4, "little"))

    def fill(self, address: int, data: bytes) -> None:
        self.write(address, data)

    def truncate(self, length: int) -> None:
        """Drop the tail of the image (a target range that reads short)."""
        if not 0 <= length <= len(self._data):
            raise ValueError(f"cannot truncate {len(self._data)} bytes to {length}")
        with self._lock:
            del self._data[length:]

    # ---- the domain's memory ports ------------------------------------------------

    def read_memory(self, address: int, length: int) -> bytes:
        return self.read(address, length)

    def write_memory(self, address: int, data: bytes) -> None:
        self.write(address, data)


def _descriptor_size(pointer_size: int, buffer_layout: BufferLayout) -> int:
    if buffer_layout is BufferLayout.SIMPLE:
        return pointer_size + 16
    return 2 * pointer_size + 16


def build_rtt_image(
    up: tuple[ChannelSpec, ...] = (),
    down: tuple[ChannelSpec, ...] = (),
    *,
    base: int = DEFAULT_BASE,
    pointer_size: int = 4,
    buffer_layout: BufferLayout = BufferLayout.SIMPLE,
    size: int | None = None,
    prefix: int = 0,
) -> tuple[MemoryImage, RttControlBlock]:
    """A synthetic control block (and its data/names) plus the parsed view of it.

    ``prefix`` leaves unused bytes before the signature, so a scan has to find
    the block at a nonzero offset.
    """
    specs = list(up) + list(down)
    descriptor = _descriptor_size(pointer_size, buffer_layout)
    table_size = CONTROL_BLOCK_HEADER_SIZE + len(specs) * descriptor
    data_offset = prefix + table_size
    data_addresses: list[int] = []
    for spec in specs:
        data_addresses.append(base + data_offset)
        data_offset += spec.size
    name_offset = data_offset
    names = bytearray()
    name_addresses: list[int] = []
    for spec in specs:
        name_addresses.append(base + name_offset + len(names))
        names += spec.name.encode("utf-8") + b"\x00"
    total = name_offset + len(names) + 64
    if size is None:
        size = max(total, 0x1000)
    if size < total:
        raise ValueError(f"image of {size} bytes cannot hold {total} bytes")
    image = MemoryImage(base, size)
    block = bytearray()
    block += RTT_ID_FIELD
    block += len(up).to_bytes(4, "little")
    block += len(down).to_bytes(4, "little")
    for position, spec in enumerate(specs):
        name_pointer = name_addresses[position]
        if pointer_size == 4:
            block += name_pointer.to_bytes(4, "little")
        else:
            block += name_pointer.to_bytes(8, "little")
        if buffer_layout is BufferLayout.SEGGER:
            block += data_addresses[position].to_bytes(pointer_size, "little")
            block += spec.size.to_bytes(4, "little")
            block += spec.wr_off.to_bytes(4, "little")
            block += spec.rd_off.to_bytes(4, "little")
            block += spec.flags.to_bytes(4, "little")
        else:
            block += spec.size.to_bytes(4, "little")
            block += spec.flags.to_bytes(4, "little")
            block += spec.wr_off.to_bytes(4, "little")
            block += spec.rd_off.to_bytes(4, "little")
    image.write(base + prefix, bytes(block))
    image.write(base + name_offset, bytes(names))
    parsed = parse_control_block(
        image.blob()[prefix:],
        base + prefix,
        pointer_size=pointer_size,
        buffer_layout=buffer_layout,
    )
    return image, parsed


def target_write_up(image: MemoryImage, channel: RttChannel, data: bytes) -> int:
    """Do what the target does: put ``data`` into an up buffer and advance ``WrOff``."""
    wr = image.u32(channel.wr_off_address) % channel.size
    rd = image.u32(channel.rd_off_address) % channel.size
    take = min(len(data), free_bytes(channel.size, wr, rd))
    first = min(take, channel.size - wr)
    image.write(channel.data_address + wr, data[:first])
    if take > first:
        image.write(channel.data_address, data[first:take])
    image.set_u32(channel.wr_off_address, (wr + take) % channel.size)
    return take


def target_read_down(image: MemoryImage, channel: RttChannel) -> bytes:
    """Read a down buffer's contents without consuming them (an assertion helper)."""
    wr = image.u32(channel.wr_off_address) % channel.size
    rd = image.u32(channel.rd_off_address) % channel.size
    used = (wr - rd) % channel.size
    if used == 0:
        return b""
    first = min(used, channel.size - rd)
    return image.read(channel.data_address + rd, first) + image.read(
        channel.data_address, used - first
    )


class FakeSession:
    """``RttSessionPort`` over a :class:`MemoryImage`, with failure knobs."""

    def __init__(
        self,
        image: MemoryImage,
        *,
        read_error: Exception | None = None,
        write_error: Exception | None = None,
    ) -> None:
        self.image = image
        self.read_error = read_error
        self.write_error = write_error
        self.reads: list[tuple[int, int]] = []
        self.writes: list[tuple[int, bytes]] = []
        self.closed = False
        self.close_calls = 0

    def read_memory(self, address: int, length: int) -> bytes:
        if self.closed:
            raise RttConnectionError("fake session is closed")
        if self.read_error is not None:
            raise self.read_error
        self.reads.append((address, length))
        return self.image.read(address, length)

    def write_memory(self, address: int, data: bytes) -> None:
        if self.closed:
            raise RttConnectionError("fake session is closed")
        if self.write_error is not None:
            raise self.write_error
        self.writes.append((address, bytes(data)))
        self.image.write(address, data)

    def close(self) -> None:
        self.close_calls += 1
        self.closed = True


class FakeSessionFactory:
    """Hands out :class:`FakeSession` objects over one shared synthetic target."""

    def __init__(
        self,
        image: MemoryImage | None = None,
        *,
        open_error: Exception | None = None,
        read_error: Exception | None = None,
        write_error: Exception | None = None,
    ) -> None:
        self.image = image if image is not None else MemoryImage()
        self.open_error = open_error
        self.read_error = read_error
        self.write_error = write_error
        self.opened: list[tuple[str, int]] = []
        self.sessions: list[FakeSession] = []

    def open(self, host: str, port: int) -> FakeSession:
        self.opened.append((host, port))
        if self.open_error is not None:
            raise self.open_error
        session = FakeSession(
            self.image, read_error=self.read_error, write_error=self.write_error
        )
        self.sessions.append(session)
        return session


class Recorder:
    """An ``RttListener`` that keeps everything (worker thread appends, tests copy)."""

    def __init__(self) -> None:
        self.data: list[RttDataEvent] = []
        self.snapshots: list[RttSnapshot] = []
        self.stats: list[RttSnapshot] = []
        self.logs: list[RttLogEvent] = []

    def on_data(self, event: RttDataEvent) -> None:
        self.data.append(event)

    def on_snapshot(self, snapshot: RttSnapshot) -> None:
        self.snapshots.append(snapshot)

    def on_stats(self, snapshot: RttSnapshot) -> None:
        self.stats.append(snapshot)

    def on_log(self, event: RttLogEvent) -> None:
        self.logs.append(event)

    @property
    def text(self) -> bytes:
        return b"".join(event.data for event in self.data)


def wait_until(predicate, timeout_s: float = 3.0) -> None:  # noqa: ANN001 - test helper
    """Poll ``predicate`` every 5 ms; fail loudly after ``timeout_s``."""
    end = time.monotonic() + timeout_s
    while time.monotonic() < end:
        if predicate():
            return
        time.sleep(0.005)
    raise AssertionError("condition not met within timeout")


class ScriptedTransport:
    """An ``RspTransport`` that returns prepared chunks and records what was sent."""

    def __init__(self, chunks: list[bytes] | None = None) -> None:
        self.chunks = list(chunks or [])
        self.written: list[bytes] = []
        self.closed = False

    def write(self, data: bytes) -> None:
        self.written.append(bytes(data))

    def read(self, size: int, timeout_s: float) -> bytes:
        del size, timeout_s
        if not self.chunks:
            return b""
        return self.chunks.pop(0)

    def close(self) -> None:
        self.closed = True


def packet(payload: bytes) -> bytes:
    """A correctly framed reply, independent of the production encoder."""
    return b"$" + payload + b"#" + f"{sum(payload) & 0xFF:02x}".encode("ascii")


class FakeGdbServer:
    """A tiny loopback GDB Server over a synthetic image (no probe, no hardware).

    Handles ``qSupported``, ``?``, ``m`` and ``M``; anything else gets an empty
    packet. The packet parsing here is deliberately independent of the
    production codec so an encoding bug cannot cancel itself out.
    """

    def __init__(self, image: MemoryImage) -> None:
        self.image = image
        self.port = 0
        self._stop = threading.Event()
        self._ready = threading.Event()
        self._server: socket.socket | None = None
        self._thread = threading.Thread(target=self._run, name="fake-gdb-server", daemon=True)
        self.requests: list[bytes] = []

    def start(self) -> int:
        self._thread.start()
        if not self._ready.wait(3.0):
            raise AssertionError("fake GDB server did not start")
        return self.port

    def stop(self) -> None:
        self._stop.set()
        server = self._server
        if server is not None:
            try:
                server.close()
            except OSError:
                pass
        if self._thread.is_alive():
            self._thread.join(3.0)
        if self._thread.is_alive():
            raise AssertionError("fake GDB server did not stop")

    def _run(self) -> None:
        server = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        server.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        server.bind(("127.0.0.1", 0))
        server.listen(1)
        server.settimeout(0.1)
        self._server = server
        self.port = server.getsockname()[1]
        self._ready.set()
        try:
            while not self._stop.is_set():
                try:
                    connection, _address = server.accept()
                except TimeoutError:
                    continue
                except OSError:
                    break
                with connection:
                    self._serve(connection)
        finally:
            try:
                server.close()
            except OSError:
                pass

    def _serve(self, connection: socket.socket) -> None:
        connection.settimeout(0.1)
        buffer = b""
        while not self._stop.is_set():
            try:
                chunk = connection.recv(4096)
            except TimeoutError:
                continue
            except OSError:
                return
            if not chunk:
                return
            buffer += chunk
            while True:
                start = buffer.find(b"$")
                if start < 0:
                    buffer = buffer[-1:]
                    break
                end = buffer.find(b"#", start + 1)
                if end < 0 or len(buffer) < end + 3:
                    buffer = buffer[start:]
                    break
                raw = buffer[start + 1 : end]
                try:
                    expected = int(buffer[end + 1 : end + 3], 16)
                except ValueError:
                    buffer = b""
                    break
                buffer = buffer[end + 3 :]
                if (sum(raw) & 0xFF) != expected:
                    connection.sendall(b"-")
                    continue
                connection.sendall(b"+")
                self.requests.append(raw)
                reply = self._answer(raw)
                if reply is not None:
                    connection.sendall(packet(reply))

    def _answer(self, payload: bytes) -> bytes | None:
        if payload == b"qSupported":
            return b"PacketSize=4000;qXfer:features:read-"
        if payload == b"?":
            return b"T05thread:1;"
        if payload.startswith(b"m"):
            try:
                address_text, length_text = payload[1:].split(b",", 1)
                return self.image.read(int(address_text, 16), int(length_text, 16)).hex().encode(
                    "ascii"
                )
            except Exception:  # noqa: BLE001 - E14 is what a server answers for a bad range
                return b"E14"
        if payload.startswith(b"M"):
            try:
                header, data = payload[1:].split(b":", 1)
                address_text, length_text = header.split(b",", 1)
                data_bytes = bytes.fromhex(data.decode("ascii"))
                if len(data_bytes) != int(length_text, 16):
                    return b"E01"
                self.image.write(int(address_text, 16), data_bytes)
                return b"OK"
            except Exception:  # noqa: BLE001 - a bad write is an error reply
                return b"E01"
        return b""


__all__ = [
    "ChannelSpec",
    "DEFAULT_BASE",
    "FakeGdbServer",
    "FakeSession",
    "FakeSessionFactory",
    "MemoryImage",
    "Recorder",
    "ScriptedTransport",
    "build_rtt_image",
    "packet",
    "target_read_down",
    "target_write_up",
    "wait_until",
]
