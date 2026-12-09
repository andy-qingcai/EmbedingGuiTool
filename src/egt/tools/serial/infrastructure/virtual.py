"""In-process virtual endpoints: ``pair://`` serial pairs and ``sim://`` devices.

These backends make the whole tool usable without any hardware: unit tests,
GUI demos and the ``EGT_MOCK=1`` mode all run on them. No background threads
anywhere - sim devices generate their due output lazily inside ``read()``,
driven by an injected :class:`~egt.shared.clock.Clock` (``SystemClock`` by
default, ``ManualClock`` in tests).

Endpoint grammar (see ``docs/serial-infrastructure.md`` for the full table):

* ``pair://<name>#a`` / ``pair://<name>#b`` - one in-process byte pipe; A's
  writes land in B's buffer and vice versa, no echo. Both directions are
  capped at 1 MiB; overflow drops the OLDEST bytes, counts them in
  ``overflow_bytes`` and logs one warning.
* ``sim://sensor`` / ``sim://echo`` / ``sim://binary`` / ``sim://matrix`` - canned devices.
"""

from __future__ import annotations

import logging
import math
import threading
import time
from dataclasses import dataclass
from urllib.parse import urlsplit

from egt.shared.clock import Clock, SystemClock
from egt.tools.serial.application.dtos import PortInfo, PortKind
from egt.tools.serial.application.ports import TransportError, TransportErrorKind, TransportFactory
from egt.tools.serial.domain.config import SerialConfig

_LOG = logging.getLogger(__name__)

#: Per-direction inbox / per-transport outbox cap. Overflow drops oldest bytes.
BUFFER_LIMIT = 1 * 1024 * 1024

#: Real-time floor for one condition wait, so a frozen (ManualClock) host
#: cannot spin the loop.
_MIN_WAIT_S = 0.005

_PAIR_SIDES = ("a", "b")

_STAGE_READ = "read"
_STAGE_WRITE = "write"


def _to_ns(seconds: float) -> int:
    return int(seconds * 1_000_000_000)


def _not_open_error(endpoint: str, stage: str) -> TransportError:
    """The shared "operation on a not-open endpoint" failure."""
    action = "读取" if stage == _STAGE_READ else "写入"
    kind = (
        TransportErrorKind.READ_FAILED
        if stage == _STAGE_READ
        else TransportErrorKind.WRITE_FAILED
    )
    return TransportError(kind, f"{action}失败：端点 {endpoint} 尚未打开")


# ---------------------------------------------------------------------------
# pair:// - in-process serial pair
# ---------------------------------------------------------------------------


class _PairSide:
    """One side's inbox plus its overflow bookkeeping."""

    __slots__ = ("buffer", "overflow_bytes", "overflow_warned", "owner")

    def __init__(self) -> None:
        self.buffer = bytearray()
        self.overflow_bytes = 0
        self.overflow_warned = False
        self.owner: object | None = None


class _PairLink:
    """Shared state of one ``pair://<name>`` link (both sides, one condition)."""

    __slots__ = ("name", "cond", "sides")

    def __init__(self, name: str) -> None:
        self.name = name
        self.cond = threading.Condition()
        self.sides: dict[str, _PairSide] = {side: _PairSide() for side in _PAIR_SIDES}


class PairRegistry:
    """Which pair links are currently open.

    One registry belongs to one :class:`PairTransportFactory`; a link is
    removed as soon as BOTH sides are closed (pending bytes are dropped then).
    """

    def __init__(self) -> None:
        self._lock = threading.Lock()
        self._links: dict[str, _PairLink] = {}

    def open_side(self, name: str, side: str, owner: object) -> _PairLink:
        """Attach ``owner`` to ``side``; refuses a side that is already open."""
        with self._lock:
            link = self._links.get(name)
            if link is None:
                link = _PairLink(name)
                self._links[name] = link
            with link.cond:
                state = link.sides[side]
                if state.owner is not None:
                    raise TransportError(
                        TransportErrorKind.OPEN_FAILED,
                        f"打开端点 pair://{name}#{side} 失败：该端点同一侧已被打开，不能重复打开",
                    )
                state.owner = owner
            return link

    def release_side(self, name: str, side: str) -> None:
        """Detach ``side``; delete the whole link once neither side is attached."""
        with self._lock:
            link = self._links.get(name)
            if link is None:
                return
            with link.cond:
                link.sides[side].owner = None
                link.cond.notify_all()  # wake a waiting reader so it re-checks state
                if all(state.owner is None for state in link.sides.values()):
                    del self._links[name]

    def link_count(self) -> int:
        with self._lock:
            return len(self._links)


def _deliver(side: _PairSide, data: bytes) -> None:
    """Append to a side's inbox, dropping the OLDEST bytes over the cap.

    Callers must hold the link condition. A single write larger than the cap
    keeps only its newest ``BUFFER_LIMIT`` bytes; every dropped byte is counted.
    """
    overflow = len(side.buffer) + len(data) - BUFFER_LIMIT
    if overflow > 0:
        if overflow >= len(side.buffer):
            excess = overflow - len(side.buffer)
            side.buffer.clear()
            data = data[excess:]
        else:
            del side.buffer[:overflow]
        side.overflow_bytes += overflow
        if not side.overflow_warned:
            side.overflow_warned = True
            _LOG.warning(
                "虚拟串口接收缓冲溢出：已丢弃最旧 %d 字节（上限 %d 字节），后续溢出不再重复告警",
                overflow,
                BUFFER_LIMIT,
            )
    side.buffer.extend(data)


class PairTransport:
    """One side of a ``pair://`` link, speaking the :class:`Transport` contract."""

    def __init__(self, registry: PairRegistry, name: str, side: str, endpoint: str) -> None:
        self._registry = registry
        self._name = name
        self._side = side
        self._endpoint = endpoint
        self._link: _PairLink | None = None
        self._opened = False

    @property
    def endpoint(self) -> str:
        return self._endpoint

    @property
    def is_open(self) -> bool:
        return self._opened

    @property
    def overflow_bytes(self) -> int:
        """Bytes dropped from this side's inbox because the peer wrote too fast."""
        link = self._link
        if link is None:
            return 0
        with link.cond:
            return link.sides[self._side].overflow_bytes

    def open(self) -> None:
        if self._opened:
            return
        self._link = self._registry.open_side(self._name, self._side, self)
        self._opened = True

    def read(self, timeout: float, max_bytes: int = 65536) -> bytes:
        """Wait up to ``timeout`` for peer bytes; ``b""`` on a bounded timeout."""
        link = self._require(_STAGE_READ)
        deadline = time.monotonic_ns() + _to_ns(timeout)
        with link.cond:
            while True:
                buffer = link.sides[self._side].buffer
                if buffer:
                    out = bytes(buffer[:max_bytes])
                    del buffer[:max_bytes]
                    return out
                if not self._opened:
                    raise TransportError(
                        TransportErrorKind.READ_FAILED,
                        f"读取失败：端点 {self._endpoint} 已关闭",
                    )
                remaining = deadline - time.monotonic_ns()
                if remaining <= 0:
                    return b""
                link.cond.wait(remaining / 1e9)

    def write(self, data: bytes) -> int:
        """Queue ``data`` into the peer's inbox. Returns the accepted byte count."""
        link = self._require(_STAGE_WRITE)
        peer = "b" if self._side == "a" else "a"
        payload = bytes(data)
        with link.cond:
            _deliver(link.sides[peer], payload)
            link.cond.notify_all()
        return len(payload)

    def close(self) -> None:
        """Detach from the link. Idempotent; safe before ``open()``."""
        link = self._link
        self._link = None
        self._opened = False
        if link is not None:
            self._registry.release_side(self._name, self._side)

    def _require(self, stage: str) -> _PairLink:
        link = self._link
        if link is None or not self._opened:
            raise _not_open_error(self._endpoint, stage)
        return link


@dataclass(frozen=True, slots=True)
class _PairEndpoint:
    name: str
    side: str


def parse_pair_endpoint(endpoint: str) -> _PairEndpoint | None:
    """``pair://<name>#<a|b>`` -> (name, side), ``None`` when malformed.

    The name is matched case-insensitively (``pair://Lab#a`` meets
    ``pair://lab#b``); the side must be exactly ``a`` or ``b``.
    """
    parts = urlsplit(endpoint)
    if parts.scheme.lower() != "pair":
        return None
    name = (parts.netloc or "").strip()
    side = parts.fragment.strip().lower()
    if not name or side not in _PAIR_SIDES:
        return None
    return _PairEndpoint(name=name.casefold(), side=side)


class PairTransportFactory:
    """Creates the two halves of ``pair://`` links. Does NOT open anything."""

    def __init__(self, registry: PairRegistry | None = None) -> None:
        #: Keep one factory (hence one registry) per application; otherwise
        #: the two halves of a link must be created through the same factory.
        self._registry = registry if registry is not None else PairRegistry()

    @property
    def registry(self) -> PairRegistry:
        return self._registry

    def supports(self, endpoint: str) -> bool:
        return parse_pair_endpoint(endpoint) is not None

    def create(self, config: SerialConfig) -> PairTransport:
        parsed = parse_pair_endpoint(config.endpoint)
        if parsed is None:
            raise TransportError(
                TransportErrorKind.UNSUPPORTED,
                f"pair 后端不支持端点 {config.endpoint}（需要 pair://<名字>#a 或 #b）",
            )
        return PairTransport(self._registry, parsed.name, parsed.side, config.endpoint)


# ---------------------------------------------------------------------------
# sim:// - canned devices, lazily driven by the injected clock
# ---------------------------------------------------------------------------


class _SimDevice:
    """Base of the canned devices: an outbox the transport drains.

    ``poll`` appends everything due by ``now_ns`` (monotonic), ``feed`` handles
    user-written bytes (possibly queueing a reply), ``next_wake_ns`` reports
    the absolute time of the next scheduled tick (``None`` = periodic-less).
    """

    __slots__ = ("outbox",)

    def __init__(self) -> None:
        self.outbox = bytearray()

    def poll(self, now_ns: int) -> None:
        raise NotImplementedError

    def feed(self, data: bytes) -> None:
        raise NotImplementedError

    def next_wake_ns(self) -> int | None:
        return None


class _SensorDevice(_SimDevice):
    """Text telemetry, one line per 200 ms: ``T=25.3,H=61.2,N=<seq>\\n``.

    Lines ending in ``\\n`` written to the device are answered with
    ``ACK <line>\\n``; a partial trailing line is assembled across writes.
    """

    __slots__ = ("_period_ns", "_next_ns", "_seq", "_partial")

    PERIOD_NS = 200_000_000

    def __init__(self) -> None:
        super().__init__()
        self._next_ns: int | None = None
        self._seq = 0
        self._partial = bytearray()

    def poll(self, now_ns: int) -> None:
        if self._next_ns is None:
            self._next_ns = now_ns + self.PERIOD_NS
        while self._next_ns <= now_ns:
            self._seq += 1
            self.outbox += f"T=25.3,H=61.2,N={self._seq}\n".encode("ascii")
            self._next_ns += self.PERIOD_NS

    def feed(self, data: bytes) -> None:
        self._partial.extend(data)
        while True:
            newline = self._partial.find(b"\n")
            if newline < 0:
                return
            line = bytes(self._partial[:newline])
            del self._partial[: newline + 1]
            self.outbox += b"ACK " + line + b"\n"

    def next_wake_ns(self) -> int | None:
        return self._next_ns


class _EchoDevice(_SimDevice):
    """Ready banner on open, then byte-exact echo of everything written."""

    BANNER = b"EGT simulated echo device ready\r\n"

    __slots__ = ()

    def __init__(self) -> None:
        super().__init__()
        self.outbox += self.BANNER

    def poll(self, now_ns: int) -> None:
        return  # nothing is time-based here

    def feed(self, data: bytes) -> None:
        self.outbox += data


class _BinaryDevice(_SimDevice):
    """One frame per 300 ms: ``AA 55 | len u8 | seq u8 | 8 payload bytes | xor u8``.

    Payload byte ``i`` of frame ``seq`` is ``(seq + i) & 0xFF``; the checksum
    is the XOR of every byte after the ``AA 55`` magic (len, seq, payload).
    """

    __slots__ = ("_period_ns", "_next_ns", "_seq")

    PERIOD_NS = 300_000_000
    PAYLOAD_LEN = 8

    def __init__(self) -> None:
        super().__init__()
        self._next_ns: int | None = None
        self._seq = 0

    def poll(self, now_ns: int) -> None:
        if self._next_ns is None:
            self._next_ns = now_ns + self.PERIOD_NS
        while self._next_ns <= now_ns:
            self.outbox += self._frame(self._seq)
            self._seq = (self._seq + 1) & 0xFF
            self._next_ns += self.PERIOD_NS

    def feed(self, data: bytes) -> None:
        return  # the device ignores commands

    def next_wake_ns(self) -> int | None:
        return self._next_ns

    def _frame(self, seq: int) -> bytes:
        payload = bytes((seq + i) & 0xFF for i in range(self.PAYLOAD_LEN))
        body = bytes([self.PAYLOAD_LEN, seq & 0xFF]) + payload
        xor = 0
        for byte in body:
            xor ^= byte
        return b"\xAA\x55" + body + bytes([xor])


class _MatrixDevice(_SimDevice):
    """One frame per 100 ms: ``AA 55 | seq u8 | 24 x 32 bytes | xor u8`` (772 bytes).

    A frame is a 24-row by 32-column picture of uint8 values: a hot spot
    travelling a Lissajous figure over a cold background, with two warm
    patches fixed in the bottom corners. No randomness anywhere - every run
    sends the same pictures, so a test can check a cell by its number. The
    checksum is the XOR of every byte after the ``AA 55`` magic (seq and the
    cells), which lets a reader skip both the sequence number and the tail.
    """

    __slots__ = ("_period_ns", "_next_ns", "_seq")

    PERIOD_NS = 100_000_000
    ROWS = 24
    COLS = 32

    def __init__(self) -> None:
        super().__init__()
        self._next_ns: int | None = None
        self._seq = 0

    def poll(self, now_ns: int) -> None:
        if self._next_ns is None:
            self._next_ns = now_ns + self.PERIOD_NS
        while self._next_ns <= now_ns:
            self.outbox += self._frame(self._seq)
            self._seq = (self._seq + 1) & 0xFF
            self._next_ns += self.PERIOD_NS

    def feed(self, data: bytes) -> None:
        return  # the device ignores commands

    def next_wake_ns(self) -> int | None:
        return self._next_ns

    def _frame(self, seq: int) -> bytes:
        # x = sin(3t), y = sin(2t + 90 deg): a closed figure over 256 frames.
        phase = seq / 256.0 * 2.0 * math.pi
        hot_x = (self.COLS - 1) / 2.0 * (1.0 + math.sin(3.0 * phase))
        hot_y = (self.ROWS - 1) / 2.0 * (1.0 + math.sin(2.0 * phase + math.pi / 2.0))
        cells = bytearray(self.ROWS * self.COLS)
        for row in range(self.ROWS):
            for column in range(self.COLS):
                value = 18.0  # the cold background
                value += self._blob(column, row, hot_x, hot_y, 2.2, 237.0)
                value += self._blob(column, row, 2.0, self.ROWS - 2.0, 2.5, 90.0)
                value += self._blob(column, row, self.COLS - 3.0, self.ROWS - 2.0, 3.5, 60.0)
                cells[row * self.COLS + column] = min(255, max(0, round(value)))
        body = bytes([seq & 0xFF]) + bytes(cells)
        xor = 0
        for byte in body:
            xor ^= byte
        return b"\xAA\x55" + body + bytes([xor])

    @staticmethod
    def _blob(x: float, y: float, cx: float, cy: float, sigma: float, peak: float) -> float:
        """A round hill of ``peak`` at ``(cx, cy)``; cells are squares, so x and y count alike."""
        return peak * math.exp(-((x - cx) ** 2 + (y - cy) ** 2) / (2.0 * sigma * sigma))


_DEVICE_TYPES: dict[str, type[_SimDevice]] = {
    "sensor": _SensorDevice,
    "echo": _EchoDevice,
    "binary": _BinaryDevice,
    "matrix": _MatrixDevice,
}


def parse_sim_endpoint(endpoint: str) -> str | None:
    """``sim://<kind>`` -> kind, ``None`` when malformed or unknown."""
    parts = urlsplit(endpoint)
    if parts.scheme.lower() != "sim":
        return None
    name = (parts.netloc or parts.path.strip("/")).strip().lower()
    return name if name in _DEVICE_TYPES else None


#: The virtual PortInfo entries handed out when EGT runs in mock mode (EGT_MOCK=1).
SIM_PORTS: tuple[PortInfo, ...] = (
    PortInfo(
        device="sim://sensor",
        description="EGT 模拟设备：文本传感器（每 200 ms 一行遥测，整行命令回 ACK）",
        hwid="virtual",
        kind=PortKind.VIRTUAL,
    ),
    PortInfo(
        device="sim://echo",
        description="EGT 模拟设备：回显器（打开即发就绪横幅，写入原样回显）",
        hwid="virtual",
        kind=PortKind.VIRTUAL,
    ),
    PortInfo(
        device="sim://binary",
        description="EGT 模拟设备：二进制帧源（每 300 ms 一帧 AA 55..，用于 HEX 显示演示）",
        hwid="virtual",
        kind=PortKind.VIRTUAL,
    ),
    PortInfo(
        device="sim://matrix",
        description="EGT 模拟设备：矩阵帧源（每 100 ms 一帧 AA 55..，24 行 × 32 列，用于热图演示）",
        hwid="virtual",
        kind=PortKind.VIRTUAL,
    ),
)


class SimPortScanner:
    """Lists exactly the canned ``sim://`` devices."""

    def list_ports(self) -> list[PortInfo]:
        return list(SIM_PORTS)


class SimTransport:
    """Transport bound to one freshly created canned device instance.

    Output is generated lazily inside ``read()`` from the injected clock; the
    outbox is capped like every other buffer here (oldest-drop + one warning).
    """

    def __init__(self, endpoint: str, device: _SimDevice, clock: Clock) -> None:
        self._endpoint = endpoint
        self._device = device  # the device owns the outbox; the transport drains it
        self._clock = clock
        self._cond = threading.Condition()
        self._overflow_bytes = 0
        self._overflow_warned = False
        self._opened = False

    @property
    def endpoint(self) -> str:
        return self._endpoint

    @property
    def is_open(self) -> bool:
        return self._opened

    @property
    def overflow_bytes(self) -> int:
        """Bytes dropped from the outbox because the consumer read too slowly."""
        with self._cond:
            return self._overflow_bytes

    def open(self) -> None:
        if self._opened:
            return
        self._opened = True

    def read(self, timeout: float, max_bytes: int = 65536) -> bytes:
        """Drain due output; ``b""`` when nothing came due within ``timeout``.

        The wait is bounded by BOTH the caller timeout (real time) and the
        next simulated tick (clock time), so a frozen ``ManualClock`` never
        blocks a test.
        """
        self._require(_STAGE_READ)
        real_deadline = time.monotonic_ns() + _to_ns(timeout)
        with self._cond:
            while True:
                if self._device.outbox:
                    return self._take(max_bytes)
                if not self._opened:
                    raise TransportError(
                        TransportErrorKind.READ_FAILED,
                        f"读取失败：端点 {self._endpoint} 已关闭",
                    )
                now_ns = self._clock.monotonic_ns()
                self._device.poll(now_ns)
                self._cap_outbox()
                if self._device.outbox:
                    return self._take(max_bytes)
                real_now = time.monotonic_ns()
                if real_now >= real_deadline:
                    return b""
                waits = [real_deadline - real_now]
                wake = self._device.next_wake_ns()
                if wake is not None and wake > now_ns:
                    waits.append(wake - now_ns)
                wait_s = max(min(waits) / 1e9, _MIN_WAIT_S)
                self._cond.wait(wait_s)

    def write(self, data: bytes) -> int:
        """Feed the device; replies (ACK/echo) appear on the next ``read()``."""
        self._require(_STAGE_WRITE)
        payload = bytes(data)
        with self._cond:
            self._device.feed(payload)
            self._cap_outbox()
            self._cond.notify_all()
        return len(payload)

    def close(self) -> None:
        self._opened = False
        with self._cond:
            self._cond.notify_all()  # wake a blocked reader; it exits with READ_FAILED

    # ---- internals -----------------------------------------------------------

    def _take(self, max_bytes: int) -> bytes:
        buffer = self._device.outbox
        out = bytes(buffer[:max_bytes])
        del buffer[:max_bytes]
        return out

    def _cap_outbox(self) -> None:
        buffer = self._device.outbox
        overflow = len(buffer) - BUFFER_LIMIT
        if overflow > 0:
            del buffer[:overflow]
            self._overflow_bytes += overflow
            if not self._overflow_warned:
                self._overflow_warned = True
                _LOG.warning(
                    "模拟设备输出缓冲溢出：已丢弃最旧 %d 字节（上限 %d），后续不再重复告警",
                    overflow,
                    BUFFER_LIMIT,
                )

    def _require(self, stage: str) -> None:
        if not self._opened:
            raise _not_open_error(self._endpoint, stage)


class SimTransportFactory:
    """Creates :class:`SimTransport` for ``sim://sensor|echo|binary|matrix``.

    ``clock`` defaults to :class:`SystemClock`; tests inject ``ManualClock``
    for fully deterministic device timing.
    """

    def __init__(self, clock: Clock | None = None) -> None:
        self._clock: Clock = clock if clock is not None else SystemClock()

    def supports(self, endpoint: str) -> bool:
        return parse_sim_endpoint(endpoint) is not None

    def create(self, config: SerialConfig) -> SimTransport:
        kind = parse_sim_endpoint(config.endpoint)
        if kind is None:
            raise TransportError(
                TransportErrorKind.UNSUPPORTED,
                f"sim 后端不支持端点 {config.endpoint}（可用：sim://sensor、sim://echo、sim://binary、sim://matrix）",
            )
        device = _DEVICE_TYPES[kind]()
        return SimTransport(config.endpoint, device, self._clock)


# ---------------------------------------------------------------------------
# composite
# ---------------------------------------------------------------------------


class CompositeTransportFactory:
    """First-``supports()``-wins router over several factories."""

    def __init__(self, factories: list[TransportFactory] | tuple[TransportFactory, ...]) -> None:
        if not factories:
            raise ValueError("factories must not be empty")
        self._factories = tuple(factories)

    def supports(self, endpoint: str) -> bool:
        return any(factory.supports(endpoint) for factory in self._factories)

    def create(self, config: SerialConfig):
        """Hand the config to the first factory that supports the endpoint.

        Raises ``TransportError(UNSUPPORTED)`` when none does.
        """
        for factory in self._factories:
            if factory.supports(config.endpoint):
                return factory.create(config)
        raise TransportError(
            TransportErrorKind.UNSUPPORTED,
            f"没有可用的传输后端支持端点 {config.endpoint}",
        )
