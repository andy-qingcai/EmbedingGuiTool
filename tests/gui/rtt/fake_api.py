"""In-memory ``RttApi`` for the RTT GUI tests - no threads, no sockets.

The synchronous guards mirror ``RttService`` exactly (blank host, port range,
connection/scan state, channel lookup, payload type): a fake looser than the
service would let view code pass tests along a path the service refuses, and a
stricter one would hide a path it allows. ``test_fake_parity.py`` drives both.

The asynchronous outcomes are immediate here: ``connect`` reaches
``CONNECTED`` (or ``ERROR`` via ``connect_error``) before returning, ``scan``
publishes its channels at once. Tests that need a particular state call
``seed`` / ``emit_data`` / ``emit_log``.
"""

from __future__ import annotations

import threading

from egt.tools.rtt.application.dtos import (
    RttChannelInfo,
    RttDataEvent,
    RttLogEvent,
    RttSnapshot,
    RttState,
)
from egt.tools.rtt.application.facade import (
    DEFAULT_HOST,
    DEFAULT_PORT,
    DEFAULT_SCAN_SIZE,
    DEFAULT_SCAN_START,
    MAX_SCAN_BYTES,
    RttListener,
    Unsubscribe,
)
from egt.tools.rtt.domain.errors import (
    RttChannelError,
    RttNotConnectedError,
    RttNotScannedError,
)

_FIXED_TS_NS = 1_700_000_000_123_000_000


def _channel_infos(specs) -> tuple[RttChannelInfo, ...]:  # noqa: ANN001 - test helper
    return tuple(
        RttChannelInfo(index=index, direction=direction, name=name, size=size)
        for index, (direction, name, size) in enumerate(specs)
    )


def _up_specs(specs) -> tuple[tuple[str, str, int], ...]:
    return tuple(("up", name, size) for name, size in specs)


def _down_specs(specs) -> tuple[tuple[str, str, int], ...]:
    return tuple(("down", name, size) for name, size in specs)


class FakeRttApi:
    """``RttService`` stand-in: same requests, same refusals, no worker."""

    def __init__(
        self,
        *,
        up: tuple[tuple[str, int], ...] = (),
        down: tuple[tuple[str, int], ...] = (),
    ) -> None:
        self._configured_up = _channel_infos(_up_specs(up))
        self._configured_down = _channel_infos(_down_specs(down))
        self.host = DEFAULT_HOST
        self.port = DEFAULT_PORT
        self.connected = False
        self.scanned = False
        self.streaming = False
        self.state = RttState.DISCONNECTED
        self.up_channels: tuple[RttChannelInfo, ...] = ()
        self.down_channels: tuple[RttChannelInfo, ...] = ()
        self.rx_bytes = 0
        self.tx_bytes = 0
        self.polls = 0
        self.error: str | None = None
        self.requests: list[str] = []
        self.opened: list[tuple[str, int]] = []
        self.scans: list[tuple[int, int]] = []
        self.writes: list[tuple[int, bytes]] = []
        self.closed = 0
        self.shutdown_calls = 0
        self.connect_error: Exception | None = None
        self.scan_error: Exception | None = None
        self.write_error: Exception | None = None
        self.disconnect_error: Exception | None = None
        self.snapshot_error: Exception | None = None
        self._listeners: list[RttListener] = []
        self._revision = 0
        self._lock = threading.RLock()

    # ---- test steering -------------------------------------------------------------

    def seed(
        self,
        *,
        up: tuple[tuple[str, int], ...] | None = None,
        down: tuple[tuple[str, int], ...] | None = None,
    ) -> RttSnapshot:
        with self._lock:
            if up is not None:
                self._configured_up = _channel_infos(_up_specs(up))
            if down is not None:
                self._configured_down = _channel_infos(_down_specs(down))
            if self.scanned:
                self.up_channels = self._configured_up
                self.down_channels = self._configured_down
        return self._publish("on_snapshot")

    def emit_data(
        self, channel: int, data: bytes, *, timestamp_ns: int = _FIXED_TS_NS
    ) -> None:
        with self._lock:
            listeners = tuple(self._listeners)
            self.rx_bytes += len(data)
        for listener in listeners:
            listener.on_data(RttDataEvent(channel, timestamp_ns, data))

    def emit_log(self, message: str, *, level: str = "info") -> None:
        event = RttLogEvent(_FIXED_TS_NS, level, message)
        with self._lock:
            listeners = tuple(self._listeners)
        for listener in listeners:
            listener.on_log(event)

    def emit_stats(self) -> RttSnapshot:
        return self._publish("on_stats")

    # ---- RttApi --------------------------------------------------------------------

    def connect(self, host: str = DEFAULT_HOST, port: int = DEFAULT_PORT) -> None:
        self.requests.append("connect")
        self._require_running()
        if not isinstance(host, str):
            raise ValueError(f"GDB Server 地址必须是文本，收到 {host!r}")
        canonical = host.strip()
        if not canonical:
            raise ValueError("GDB Server 地址不能为空")
        if isinstance(port, bool) or not isinstance(port, int) or not 1 <= port <= 65535:
            raise ValueError(f"GDB Server 端口必须是 1..65535 的整数，收到 {port!r}")
        with self._lock:
            self.host, self.port = canonical, int(port)
            self.opened.append((canonical, int(port)))
            self.up_channels = ()
            self.down_channels = ()
            self.scanned = False
            self.streaming = False
            self.rx_bytes = self.tx_bytes = self.polls = 0
            if self.connect_error is not None:
                self.connected = False
                self.state = RttState.ERROR
                self.error = f"连接 GDB Server {canonical}:{port} 失败：{self.connect_error}"
            else:
                self.connected = True
                self.state = RttState.CONNECTED
                self.error = None
        self._publish("on_snapshot")

    def disconnect(self) -> None:
        self.requests.append("disconnect")
        self._require_running()
        if self.disconnect_error is not None:
            raise self.disconnect_error
        with self._lock:
            was_connected = self.connected
            self.connected = False
            self.streaming = False
            self.scanned = False
            self.up_channels = ()
            self.down_channels = ()
            self.state = RttState.DISCONNECTED
            self.error = None
            if was_connected:
                self.closed += 1
        self._publish("on_snapshot")

    def scan(self, start: int = DEFAULT_SCAN_START, size: int = DEFAULT_SCAN_SIZE) -> None:
        self.requests.append("scan")
        self._require_running()
        if isinstance(start, bool) or not isinstance(start, int) or not 0 <= start <= 2**64 - 1:
            raise ValueError(f"扫描起始地址必须是 0..2^64-1 的整数，收到 {start!r}")
        if (
            isinstance(size, bool)
            or not isinstance(size, int)
            or not 1 <= size <= MAX_SCAN_BYTES
        ):
            raise ValueError(f"扫描大小必须是 1..{MAX_SCAN_BYTES} 字节的整数，收到 {size!r}")
        with self._lock:
            if not self.connected:
                raise RttNotConnectedError("还没有连接 GDB Server")
            self.scans.append((int(start), int(size)))
            self.streaming = False
            self.state = RttState.CONNECTED
            self.scanned = False
            self.up_channels = ()
            self.down_channels = ()
            if self.scan_error is not None:
                self.error = f"扫描失败：{self.scan_error}"
            else:
                self.scanned = True
                self.error = None
                self.up_channels = self._configured_up
                self.down_channels = self._configured_down
        self._publish("on_snapshot")

    def start_streaming(self) -> None:
        self.requests.append("start_streaming")
        self._require_running()
        with self._lock:
            if not self.connected:
                raise RttNotConnectedError("还没有连接 GDB Server")
            if not self.scanned:
                raise RttNotScannedError("还没有扫描到 RTT 控制块（先点「扫描」）")
            self.streaming = True
            self.state = RttState.STREAMING
            self.error = None
        self._publish("on_snapshot")

    def stop_streaming(self) -> None:
        self.requests.append("stop_streaming")
        self._require_running()
        with self._lock:
            self.streaming = False
            if self.connected:
                self.state = RttState.CONNECTED
        self._publish("on_snapshot")

    def write(self, channel: int, data: bytes) -> None:
        self.requests.append("write")
        self._require_running()
        if isinstance(channel, bool) or not isinstance(channel, int) or channel < 0:
            raise ValueError(f"通道号必须是非负整数，收到 {channel!r}")
        if isinstance(data, str) or not isinstance(data, (bytes, bytearray, memoryview)):
            raise TypeError(f"要发送的数据必须是 bytes，收到 {type(data).__name__}")
        payload = bytes(data)
        if not payload:
            raise ValueError("发送内容不能为空")
        with self._lock:
            if not self.connected:
                raise RttNotConnectedError("还没有连接 GDB Server")
            if not self.scanned:
                raise RttNotScannedError("还没有扫描到 RTT 控制块（先点「扫描」）")
            if all(info.index != channel for info in self.down_channels):
                raise RttChannelError(f"没有 down 通道 {channel}：控制块里没有这个通道")
            self.writes.append((int(channel), payload))
            if self.write_error is not None:
                self.error = f"写 down 通道 {channel} 失败：{self.write_error}"
            else:
                self.tx_bytes += len(payload)
                self.error = None
        self._publish("on_stats")

    def snapshot(self) -> RttSnapshot:
        if self.snapshot_error is not None:
            raise self.snapshot_error
        with self._lock:
            return RttSnapshot(
                revision=self._revision,
                state=self.state,
                host=self.host,
                port=self.port,
                connected=self.connected,
                control_block=0x20000000 if self.scanned else None,
                pointer_size=4 if self.scanned else None,
                up_channels=self.up_channels,
                down_channels=self.down_channels,
                streaming=self.streaming,
                rx_bytes=self.rx_bytes,
                tx_bytes=self.tx_bytes,
                polls=self.polls,
                error=self.error,
            )

    def subscribe(self, listener: RttListener) -> Unsubscribe:
        self.requests.append("subscribe")
        with self._lock:
            if self.shutdown_calls:
                return lambda: None
            self._listeners.append(listener)

        def _unsubscribe() -> None:
            with self._lock:
                if listener in self._listeners:
                    self._listeners.remove(listener)

        return _unsubscribe

    def shutdown(self, timeout_s: float = 3.0) -> None:
        del timeout_s
        self.requests.append("shutdown")
        with self._lock:
            first = not self.shutdown_calls
            self.shutdown_calls += 1
            if first:
                self.connected = False
                self.streaming = False
                self.scanned = False
                self.up_channels = ()
                self.down_channels = ()
                self.state = RttState.DISCONNECTED
                self.error = None
                self._listeners.clear()

    def listener_count(self) -> int:
        with self._lock:
            return len(self._listeners)

    # ---- internals -----------------------------------------------------------------

    def _require_running(self) -> None:
        if self.shutdown_calls:
            raise RuntimeError("RTT 服务已关闭")

    def _publish(self, method: str) -> RttSnapshot:
        with self._lock:
            self._revision += 1
            snapshot = self.snapshot()
            listeners = tuple(self._listeners)
        for listener in listeners:
            getattr(listener, method)(snapshot)
        return snapshot
