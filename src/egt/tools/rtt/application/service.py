"""The RTT application service: synchronous checks, one worker, one GDB session.

Implements :class:`~egt.tools.rtt.application.facade.RttApi`. The shape is the
one the other tools use:

* One ``rtt-worker`` thread owns the GDB session, the parsed control block and
  the polling loop. The caller checks arguments and state synchronously,
  enqueues a command and returns; the outcome is published through the
  listeners and the snapshot.
* The lock guards the published state and the listener list. It is never held
  while the socket is read, a listener runs, or a session is closed - a GUI
  callback may call ``snapshot()`` and must not wait for a GDB round-trip.
* ``disconnect`` is the exception to "asynchronous request": it posts the close
  and waits (bounded) for the worker to confirm, so the pane does not report a
  connection that is still open.
* A connection is never re-established automatically. A read failure closes the
  session, leaves the state at ``ERROR`` and says so; connecting again is a user
  action.

State is only mutated under the lock. Worker-owned sockets and offsets are
touched by the worker alone, or by ``shutdown`` after the worker outlived its
join budget.
"""

from __future__ import annotations

import logging
import queue
import threading
from dataclasses import dataclass, replace

from egt.shared.clock import Clock, SystemClock
from egt.tools.rtt.application import messages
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
    READ_CHUNK_BYTES,
    RttListener,
    Unsubscribe,
)
from egt.tools.rtt.application.ports import RttSessionFactory, RttSessionPort
from egt.tools.rtt.domain.errors import (
    RttChannelError,
    RttError,
    RttNotConnectedError,
    RttNotScannedError,
)
from egt.tools.rtt.domain.layout import (
    RttControlBlock,
    detect_control_block,
    find_control_block,
    read_channel_name,
)
from egt.tools.rtt.domain.ring import read_up_buffer, write_down_buffer, write_rd_off

_LOG = logging.getLogger(__name__)

_DISCONNECT_TIMEOUT_S = 3.0


@dataclass(frozen=True, slots=True)
class _Connect:
    host: str
    port: int


@dataclass(frozen=True, slots=True)
class _Disconnect:
    done: threading.Event


@dataclass(frozen=True, slots=True)
class _Scan:
    start: int
    size: int


@dataclass(frozen=True, slots=True)
class _Start:
    pass


@dataclass(frozen=True, slots=True)
class _Stop:
    pass


@dataclass(frozen=True, slots=True)
class _Write:
    channel: int
    data: bytes


_STOP_WORKER = object()


def _is_int(value: object) -> bool:
    return isinstance(value, int) and not isinstance(value, bool)


class RttService:
    """Owns the rtt-worker thread, the GDB session and the published state."""

    def __init__(
        self,
        session_factory: RttSessionFactory,
        *,
        clock: Clock | None = None,
        poll_interval_s: float = 0.02,
        stats_interval_s: float = 0.25,
        max_scan_bytes: int = MAX_SCAN_BYTES,
        read_chunk_bytes: int = READ_CHUNK_BYTES,
    ) -> None:
        if poll_interval_s <= 0:
            raise ValueError(f"poll_interval_s must be > 0, got {poll_interval_s!r}")
        if stats_interval_s <= 0:
            raise ValueError(f"stats_interval_s must be > 0, got {stats_interval_s!r}")
        if max_scan_bytes < 1:
            raise ValueError(f"max_scan_bytes must be >= 1, got {max_scan_bytes!r}")
        if read_chunk_bytes < 1:
            raise ValueError(f"read_chunk_bytes must be >= 1, got {read_chunk_bytes!r}")
        self._factory = session_factory
        self._clock = clock if clock is not None else SystemClock()
        self._poll_interval_s = float(poll_interval_s)
        self._poll_interval_ns = int(poll_interval_s * 1_000_000_000)
        self._stats_interval_ns = int(stats_interval_s * 1_000_000_000)
        self._max_scan_bytes = int(max_scan_bytes)
        self._read_chunk_bytes = int(read_chunk_bytes)

        self._commands: queue.Queue[object] = queue.Queue()
        self._lock = threading.Lock()
        self._listeners: list[RttListener] = []
        self._shut_down = False

        # ---- state guarded by the lock -------------------------------------------------
        self._state = RttState.DISCONNECTED
        self._host = DEFAULT_HOST
        self._port = DEFAULT_PORT
        self._connected = False
        self._control_block: RttControlBlock | None = None
        self._streaming = False
        self._rx_bytes = 0
        self._tx_bytes = 0
        self._polls = 0
        self._error: str | None = None
        self._revision = 0
        self._snapshot = RttSnapshot()

        # ---- worker-owned -----------------------------------------------------------------
        self._session: RttSessionPort | None = None
        self._last_poll_ns = 0
        self._last_stats_ns = 0
        self._stats_dirty = False

        self._thread = threading.Thread(target=self._run, name="rtt-worker", daemon=True)
        self._thread.start()

    # ---- facade: connection ---------------------------------------------------------

    def connect(self, host: str = DEFAULT_HOST, port: int = DEFAULT_PORT) -> None:
        self._require_running()
        if not isinstance(host, str):
            raise ValueError(f"GDB Server 地址必须是文本，收到 {host!r}")
        canonical = host.strip()
        if not canonical:
            raise ValueError("GDB Server 地址不能为空")
        if not _is_int(port) or not 1 <= port <= 65535:
            raise ValueError(f"GDB Server 端口必须是 1..65535 的整数，收到 {port!r}")
        self._commands.put(_Connect(canonical, int(port)))

    def disconnect(self) -> None:
        self._require_running()
        if threading.current_thread() is self._thread or not self._thread.is_alive():
            # A listener asked to disconnect from inside the worker, or the
            # worker is already gone: doing the close inline is the only way
            # not to wait for a thread that cannot answer.
            self._disconnect_now()
            return
        done = threading.Event()
        self._commands.put(_Disconnect(done))
        if not done.wait(_DISCONNECT_TIMEOUT_S):
            raise RttError(messages.disconnect_busy(_DISCONNECT_TIMEOUT_S))

    # ---- facade: control block -------------------------------------------------------

    def scan(self, start: int = DEFAULT_SCAN_START, size: int = DEFAULT_SCAN_SIZE) -> None:
        self._require_running()
        if not _is_int(start) or start < 0 or start > 0xFFFFFFFFFFFFFFFF:
            raise ValueError(f"扫描起始地址必须是 0..2^64-1 的整数，收到 {start!r}")
        if not _is_int(size) or not 1 <= size <= self._max_scan_bytes:
            raise ValueError(
                f"扫描大小必须是 1..{self._max_scan_bytes} 字节的整数，收到 {size!r}"
            )
        if start + size > 0x10000000000000000:
            raise ValueError("扫描范围越过 64 位地址空间")
        with self._lock:
            if not self._connected:
                raise RttNotConnectedError(messages.not_connected())
        self._commands.put(_Scan(int(start), int(size)))

    def start_streaming(self) -> None:
        self._require_running()
        with self._lock:
            if not self._connected:
                raise RttNotConnectedError(messages.not_connected())
            if self._control_block is None:
                raise RttNotScannedError(messages.not_scanned())
        self._commands.put(_Start())

    def stop_streaming(self) -> None:
        self._require_running()
        self._commands.put(_Stop())

    # ---- facade: down buffer ---------------------------------------------------------

    def write(self, channel: int, data: bytes) -> None:
        self._require_running()
        if not _is_int(channel) or channel < 0:
            raise ValueError(f"通道号必须是非负整数，收到 {channel!r}")
        if isinstance(data, str) or not isinstance(data, (bytes, bytearray, memoryview)):
            raise TypeError(f"要发送的数据必须是 bytes，收到 {type(data).__name__}")
        payload = bytes(data)
        if not payload:
            raise ValueError("发送内容不能为空")
        with self._lock:
            if not self._connected:
                raise RttNotConnectedError(messages.not_connected())
            control_block = self._control_block
            if control_block is None:
                raise RttNotScannedError(messages.not_scanned())
            if control_block.down_channel(int(channel)) is None:
                raise RttChannelError(messages.no_down_channel(int(channel)))
        self._commands.put(_Write(int(channel), payload))

    # ---- facade: observation ---------------------------------------------------------

    def snapshot(self) -> RttSnapshot:
        with self._lock:
            return self._snapshot

    def subscribe(self, listener: RttListener) -> Unsubscribe:
        with self._lock:
            if not self._shut_down:
                self._listeners.append(listener)
                registered = True
            else:
                registered = False

        def _unsubscribe() -> None:
            with self._lock:
                if listener in self._listeners:
                    self._listeners.remove(listener)

        if not registered:
            return lambda: None
        return _unsubscribe

    def shutdown(self, timeout_s: float = 3.0) -> None:
        with self._lock:
            if self._shut_down:
                return
            self._shut_down = True
        if threading.current_thread() is self._thread:
            # A listener asked for the shutdown: the sentinel will end the loop
            # once this callback returns; joining ourselves would raise.
            self._streaming = False
            self._commands.put(_STOP_WORKER)
            self._close_session()
            self._reset_after_stop()
            return
        self._commands.put(_STOP_WORKER)
        self._thread.join(timeout_s)
        ended = not self._thread.is_alive()
        if not ended:
            # The worker may be inside a socket read; closing from here is the
            # only way to make the daemon thread wind down. Nothing else uses
            # the session from now on.
            _LOG.warning(messages.worker_busy(timeout_s))
            self._close_session()
        self._reset_after_stop()
        if not ended:
            self._thread.join(0.2)

    def _reset_after_stop(self) -> None:
        """The final, listener-free state; also what ``snapshot`` answers afterwards."""
        with self._lock:
            self._session = None
            self._control_block = None
            self._streaming = False
            self._connected = False
            self._state = RttState.DISCONNECTED
            self._error = None
            self._revision += 1
            self._snapshot = self._snapshot_locked()
            self._listeners.clear()

    # ---- guards ----------------------------------------------------------------------

    def _require_running(self) -> None:
        with self._lock:
            if self._shut_down:
                raise RuntimeError(messages.service_closed())

    # ---- worker ----------------------------------------------------------------------

    def _run(self) -> None:
        try:
            while True:
                if self._streaming_locked():
                    timeout = self._poll_interval_s
                else:
                    timeout = 0.5
                try:
                    item = self._commands.get(timeout=timeout)
                except queue.Empty:
                    item = None
                if item is _STOP_WORKER:
                    break
                if item is not None:
                    try:
                        self._execute(item)
                    except Exception as exc:  # noqa: BLE001 - one command must not kill the worker
                        _LOG.exception("rtt: command failed")
                        self._fail(messages.internal_error(str(exc)))
                if self._streaming_locked():
                    self._poll_if_due()
        finally:
            self._close_session()
            with self._lock:
                self._streaming = False
                self._connected = False
                if self._state is not RttState.ERROR:
                    self._state = RttState.DISCONNECTED

    def _execute(self, item: object) -> None:
        if isinstance(item, _Connect):
            self._handle_connect(item.host, item.port)
        elif isinstance(item, _Disconnect):
            try:
                self._disconnect_now()
            finally:
                item.done.set()
        elif isinstance(item, _Scan):
            self._handle_scan(item.start, item.size)
        elif isinstance(item, _Start):
            self._handle_start()
        elif isinstance(item, _Stop):
            self._handle_stop()
        elif isinstance(item, _Write):
            self._handle_write(item.channel, item.data)

    # ---- commands --------------------------------------------------------------------

    def _handle_connect(self, host: str, port: int) -> None:
        self._close_session()
        with self._lock:
            self._host, self._port = host, port
            self._state = RttState.CONNECTING
            self._connected = False
            self._control_block = None
            self._streaming = False
            self._rx_bytes = self._tx_bytes = self._polls = 0
            self._error = None
        self._publish()
        self._log("info", messages.connecting(host, port))
        try:
            session = self._factory.open(host, port)
        except Exception as exc:  # noqa: BLE001 - reported, not swallowed
            message = messages.connect_failed(host, port, str(exc))
            with self._lock:
                self._session = None
                self._connected = False
                self._state = RttState.ERROR
                self._error = message
            self._publish()
            self._log("error", message)
            return
        with self._lock:
            self._session = session
            self._connected = True
            self._state = RttState.CONNECTED
            self._control_block = None
            self._error = None
            self._last_poll_ns = 0
            self._last_stats_ns = 0
            self._stats_dirty = False
        self._publish()
        self._log("info", messages.connected(host, port))

    def _disconnect_now(self) -> None:
        with self._lock:
            was_connected = self._connected
            self._streaming = False
            self._connected = False
            self._control_block = None
            self._state = RttState.DISCONNECTED
            self._error = None
        self._close_session()
        self._publish()
        if was_connected:
            self._log("info", messages.disconnected())

    def _handle_scan(self, start: int, size: int) -> None:
        with self._lock:
            session = self._session
            if session is None or not self._connected:
                self._error = messages.not_connected()
                self._state = RttState.ERROR
                missing = True
            else:
                missing = False
                self._streaming = False
                self._control_block = None
                self._state = RttState.SCANNING
                self._error = None
        if missing:
            self._publish()
            return
        self._publish()
        self._log("info", messages.scanning(start, size))
        try:
            memory = session.read_memory(start, size)
        except Exception as exc:  # noqa: BLE001 - the pane shows the reason
            self._scan_failed(messages.scan_read_failed(start, size, str(exc)))
            return
        offset = find_control_block(memory)
        if offset is None:
            self._scan_failed(messages.scan_signature_missing(start, size))
            return
        try:
            control_block = detect_control_block(memory[offset:], base_address=start + offset)
        except Exception as exc:  # noqa: BLE001 - layout errors are normal scan outcomes
            self._scan_failed(messages.scan_layout_failed(str(exc)))
            return
        control_block = self._resolve_names(control_block, session)
        with self._lock:
            self._control_block = control_block
            self._state = RttState.CONNECTED
            self._error = None
        self._publish()
        self._log(
            "info",
            messages.scan_found(
                control_block.address, len(control_block.up), len(control_block.down)
            ),
        )

    def _resolve_names(
        self, control_block: RttControlBlock, session: RttSessionPort
    ) -> RttControlBlock:
        """Read every name; a name that cannot be read leaves the channel unnamed."""
        up: list = []
        down: list = []
        for channel in control_block.channels:
            try:
                name = read_channel_name(session, channel)
            except Exception as exc:  # noqa: BLE001 - a name is not worth a failed scan
                _LOG.warning(
                    "rtt: reading the name of %s channel %d failed: %s",
                    channel.direction,
                    channel.index,
                    exc,
                )
                name = ""
            named = replace(channel, name=name)
            (up if named.direction == "up" else down).append(named)
        return replace(control_block, up=tuple(up), down=tuple(down))

    def _scan_failed(self, message: str) -> None:
        with self._lock:
            self._state = RttState.CONNECTED if self._connected else RttState.ERROR
            self._error = message
            self._control_block = None
            self._streaming = False
        self._publish()
        self._log("error", message)

    def _handle_start(self) -> None:
        with self._lock:
            if not self._connected or self._control_block is None:
                self._error = messages.not_connected()
                self._state = RttState.ERROR if not self._connected else RttState.CONNECTED
                refused = True
                count = 0
            else:
                refused = False
                self._streaming = True
                self._state = RttState.STREAMING
                self._error = None
                self._last_poll_ns = 0
                self._last_stats_ns = 0
                self._stats_dirty = False
                count = len(self._control_block.up)
        self._publish()
        if refused:
            return
        self._log("info", messages.streaming_started(count))

    def _handle_stop(self) -> None:
        with self._lock:
            was_streaming = self._streaming
            self._streaming = False
            if self._connected and self._state is RttState.STREAMING:
                self._state = RttState.CONNECTED
        self._publish()
        if was_streaming:
            self._log("info", messages.streaming_stopped())

    def _handle_write(self, channel: int, data: bytes) -> None:
        with self._lock:
            session = self._session
            control_block = self._control_block
        if session is None or control_block is None:
            self._fail(messages.not_connected())
            return
        target = control_block.down_channel(channel)
        if target is None:
            message = messages.no_down_channel(channel)
            with self._lock:
                self._error = message
            self._publish()
            self._log("error", message)
            return
        try:
            result = write_down_buffer(target, session, session, data)
        except Exception as exc:  # noqa: BLE001 - reported in the snapshot and the log
            message = messages.write_failed(channel, str(exc))
            with self._lock:
                self._error = message
            self._publish()
            self._log("error", message)
            return
        with self._lock:
            self._tx_bytes += result.written
            if result.truncated:
                self._error = messages.write_partial(channel, result.written, len(data))
            else:
                self._error = None
        self._publish("on_stats")
        if result.truncated:
            self._log("warning", messages.write_partial(channel, result.written, len(data)))

    def _poll_if_due(self) -> None:
        now = self._clock.monotonic_ns()
        if now - self._last_poll_ns < self._poll_interval_ns:
            return
        self._last_poll_ns = now
        self._poll_once()
        self._maybe_publish_stats(now)

    def _poll_once(self) -> None:
        with self._lock:
            session = self._session
            control_block = self._control_block
            streaming = self._streaming
        if not streaming or session is None or control_block is None:
            return
        timestamp_ns = self._clock.now_ns()
        for channel in control_block.up:
            try:
                read = read_up_buffer(channel, session, max_bytes=self._read_chunk_bytes)
                if read.data:
                    write_rd_off(channel, session, read.rd_off)
            except Exception as exc:  # noqa: BLE001 - the stream is over; say why
                self._fail(messages.poll_failed(str(exc)))
                return
            if read.data:
                with self._lock:
                    self._rx_bytes += len(read.data)
                    self._stats_dirty = True
                self._emit_data(RttDataEvent(channel.index, timestamp_ns, read.data))
        with self._lock:
            self._polls += 1
            self._stats_dirty = True

    def _maybe_publish_stats(self, now_monotonic_ns: int) -> None:
        with self._lock:
            if not self._stats_dirty:
                return
            if now_monotonic_ns - self._last_stats_ns < self._stats_interval_ns:
                return
            self._last_stats_ns = now_monotonic_ns
            self._stats_dirty = False
        self._publish("on_stats")

    def _fail(self, message: str) -> None:
        """A request could not be completed: state ERROR, session closed, no retry."""
        with self._lock:
            self._state = RttState.ERROR
            self._error = message
            self._connected = False
            self._streaming = False
        self._close_session()
        self._publish()
        self._log("error", message)

    # ---- session ---------------------------------------------------------------------

    def _close_session(self) -> None:
        with self._lock:
            session = self._session
            self._session = None
        if session is None:
            return
        try:
            session.close()
        except Exception:  # noqa: BLE001 - closing must not raise into a slot/worker
            _LOG.exception("rtt: closing the GDB session failed")

    # ---- publishing ------------------------------------------------------------------

    def _streaming_locked(self) -> bool:
        with self._lock:
            return self._streaming

    def _snapshot_locked(self) -> RttSnapshot:
        control_block = self._control_block
        up = (
            tuple(
                RttChannelInfo(channel.index, channel.direction, channel.name, channel.size)
                for channel in control_block.up
            )
            if control_block is not None
            else ()
        )
        down = (
            tuple(
                RttChannelInfo(channel.index, channel.direction, channel.name, channel.size)
                for channel in control_block.down
            )
            if control_block is not None
            else ()
        )
        return RttSnapshot(
            revision=self._revision,
            state=self._state,
            host=self._host,
            port=self._port,
            connected=self._connected,
            control_block=control_block.address if control_block is not None else None,
            pointer_size=control_block.pointer_size if control_block is not None else None,
            up_channels=up,
            down_channels=down,
            streaming=self._streaming,
            rx_bytes=self._rx_bytes,
            tx_bytes=self._tx_bytes,
            polls=self._polls,
            error=self._error,
        )

    def _listeners_locked(self) -> tuple[RttListener, ...]:
        return tuple(self._listeners)

    def _publish(self, method: str = "on_snapshot") -> RttSnapshot:
        with self._lock:
            self._revision += 1
            snapshot = self._snapshot_locked()
            self._snapshot = snapshot
            listeners = self._listeners_locked()
        for listener in listeners:
            try:
                getattr(listener, method)(snapshot)
            except Exception:  # noqa: BLE001 - a listener must not stop the worker
                _LOG.exception("rtt: listener %s failed", method)
        return snapshot

    def _emit_data(self, event: RttDataEvent) -> None:
        with self._lock:
            listeners = self._listeners_locked()
        for listener in listeners:
            try:
                listener.on_data(event)
            except Exception:  # noqa: BLE001 - a listener must not stop the worker
                _LOG.exception("rtt: listener on_data failed")

    def _log(self, level: str, message: str) -> None:
        event = RttLogEvent(self._clock.now_ns(), level, message)
        with self._lock:
            listeners = self._listeners_locked()
        for listener in listeners:
            try:
                listener.on_log(event)
            except Exception:  # noqa: BLE001 - a listener must not stop the worker
                _LOG.exception("rtt: listener on_log failed")


__all__ = ["RttService"]
