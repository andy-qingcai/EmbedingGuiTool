"""POSIX PTY pair: bridge the tool to an external program.

``open_pty_pair()`` creates an OS pty pair. The master end is served as a
``pty-master://<id>`` transport (this module's factory); the slave end is a
plain device node (``/dev/ttysNNN``) that any serial tool - including our
:class:`PySerialTransportFactory` - opens normally. This is how a second real
program (miniterm, a firmware flashing tool, ...) talks to EGT without
hardware.

The pair object keeps the first slave fd open on purpose: without it the
master would report hangup/EOF before anyone opened the slave node. Closing
the master transport (or ``close_pty_pair``) tears down the whole pair; the
slave side then fails with a device-lost style error, which is the honest
semantics.

Non-POSIX platforms: ``PTY_AVAILABLE`` is False, ``supports()`` is False,
``create_pty_pair`` raises ``TransportError(UNSUPPORTED)``.
"""

from __future__ import annotations

import logging
import os
import select
import threading
import time
import uuid

from egt.tools.serial.application.ports import TransportError, TransportErrorKind
from egt.tools.serial.domain.config import SerialConfig
from egt.tools.serial.infrastructure.pyserial_transport import (
    _STAGE_READ,
    _STAGE_WRITE,
    _classify,
)

_LOG = logging.getLogger(__name__)

PTY_AVAILABLE = os.name == "posix" and hasattr(os, "openpty")

_SCHEME = "pty-master"

_MIN_WAIT_S = 0.005


class _PairEntry:
    """Registry slot for one open pair: the master fd plus the held slave fd."""

    __slots__ = ("master_fd", "slave_fd", "slave_device")

    def __init__(self, master_fd: int, slave_fd: int, slave_device: str) -> None:
        self.master_fd = master_fd
        self.slave_fd = slave_fd
        self.slave_device = slave_device


class _PtyRegistry:
    def __init__(self) -> None:
        self._lock = threading.Lock()
        self._entries: dict[str, _PairEntry] = {}

    def add(self, pair_id: str, entry: _PairEntry) -> None:
        with self._lock:
            self._entries[pair_id] = entry

    def fd_of(self, pair_id: str) -> int | None:
        with self._lock:
            entry = self._entries.get(pair_id)
            return entry.master_fd if entry else None

    def remove(self, pair_id: str) -> _PairEntry | None:
        with self._lock:
            return self._entries.pop(pair_id, None)


_REGISTRY = _PtyRegistry()


def master_endpoint(pair_id: str) -> str:
    """The transport endpoint string for a pair id."""
    return f"{_SCHEME}://{pair_id}"


def pair_id_of(endpoint: str) -> str | None:
    """``pty-master://<id>`` -> id, ``None`` for anything else."""
    head = f"{_SCHEME}://"
    if not endpoint.lower().startswith(head):
        return None
    rest = endpoint[len(head):].strip()
    return rest or None


def open_pty_pair(pair_id: str | None = None) -> PtyPair:
    """Create a fresh pty pair. Raises ``TransportError(UNSUPPORTED)`` off POSIX."""
    if not PTY_AVAILABLE:
        raise TransportError(
            TransportErrorKind.UNSUPPORTED,
            "当前平台不支持 PTY（仅 POSIX 提供 pty-master:// 端点）",
        )
    master_fd, slave_fd = os.openpty()
    slave_device = os.ttyname(slave_fd)
    resolved = pair_id or uuid.uuid4().hex[:8]
    # Keep the slave fd open so the master does not see a premature hangup
    # before the external program opens the slave node.
    _REGISTRY.add(resolved, _PairEntry(master_fd, slave_fd, slave_device))
    return PtyPair(resolved, master_endpoint(resolved), slave_device)


def close_pty_pair(pair_id: str) -> bool:
    """Close both ends and forget the pair. Idempotent; returns whether it existed."""
    entry = _REGISTRY.remove(pair_id)
    if entry is None:
        return False
    for fd in (entry.master_fd, entry.slave_fd):
        try:
            os.close(fd)
        except OSError as exc:
            _LOG.warning("关闭 PTY %s 的文件描述符失败（可能已失效），已忽略：%s", pair_id, exc)
    return True


class PtyPair:
    """Handle returned by :func:`open_pty_pair`."""

    __slots__ = ("pair_id", "master_endpoint", "slave_device")

    def __init__(self, pair_id: str, master_endpoint: str, slave_device: str) -> None:
        self.pair_id = pair_id
        self.master_endpoint = master_endpoint
        self.slave_device = slave_device

    def close(self) -> None:
        """Tear down the whole pair (idempotent)."""
        close_pty_pair(self.pair_id)


class PtyMasterTransport:
    """The master end of a pty pair as a :class:`Transport`.

    ``open()`` binds to the fd registered under the endpoint id; ``close()``
    tears down the whole pair (both fds leave the registry).
    """

    def __init__(self, endpoint: str, *, write_timeout: float = 5.0) -> None:
        self._endpoint = endpoint
        self._write_timeout = write_timeout
        self._pair_id = pair_id_of(endpoint) or ""
        self._fd: int | None = None
        self._opened = False

    @property
    def endpoint(self) -> str:
        return self._endpoint

    @property
    def is_open(self) -> bool:
        return self._opened

    def open(self) -> None:
        if self._opened:
            return
        fd = _REGISTRY.fd_of(self._pair_id)
        if fd is None:
            raise TransportError(
                TransportErrorKind.OPEN_FAILED,
                f"打开端点 {self._endpoint} 失败：PTY 对不存在或已被关闭",
            )
        self._fd = fd
        self._opened = True

    def read(self, timeout: float, max_bytes: int = 65536) -> bytes:
        fd = self._require(_STAGE_READ)
        remaining_s = timeout
        while remaining_s > 0:
            readable, _, _ = select.select([fd], [], [], remaining_s)
            if not readable:
                return b""
            try:
                data = os.read(fd, max_bytes)
            except InterruptedError:  # pragma: no cover - signal during read
                remaining_s = max(remaining_s - _MIN_WAIT_S, 0.0)
                continue
            except OSError as exc:
                raise _wrap_pty(self._endpoint, _STAGE_READ, exc) from exc
            if data:
                return data
            # b"" with the fd readable = hangup: every slave fd is closed.
            raise TransportError(
                TransportErrorKind.DEVICE_LOST,
                f"读取端点 {self._endpoint} 失败：PTY 对端已全部关闭（读到 EOF）",
            )
        return b""

    def write(self, data: bytes) -> int:
        fd = self._require(_STAGE_WRITE)
        view = memoryview(bytes(data))
        deadline_ns = _now_ns() + int(self._write_timeout * 1e9)
        try:
            while view:
                remaining = (deadline_ns - _now_ns()) / 1e9
                if remaining <= 0:
                    raise TransportError(
                        TransportErrorKind.TIMEOUT,
                        f"写入端点 {self._endpoint} 超时（{self._write_timeout} 秒内未能写完）",
                    )
                _, writable, _ = select.select([], [fd], [], remaining)
                if not writable:
                    continue
                try:
                    written = os.write(fd, view)
                except InterruptedError:  # pragma: no cover - signal during write
                    continue
                except OSError as exc:
                    raise _wrap_pty(self._endpoint, _STAGE_WRITE, exc) from exc
                view = view[written:]
        finally:
            view.release()
        return len(data)

    def close(self) -> None:
        """Tear down the pair. Idempotent; safe before ``open()``."""
        self._fd = None
        self._opened = False
        close_pty_pair(self._pair_id)

    def _require(self, stage: str) -> int:
        fd = self._fd
        action = "读取" if stage == _STAGE_READ else "写入"
        if fd is None or not self._opened:
            kind = (
                TransportErrorKind.READ_FAILED
                if stage == _STAGE_READ
                else TransportErrorKind.WRITE_FAILED
            )
            raise TransportError(kind, f"{action}失败：端点 {self._endpoint} 尚未打开")
        if _REGISTRY.fd_of(self._pair_id) is None:
            raise TransportError(
                TransportErrorKind.DEVICE_LOST,
                f"{action}端点 {self._endpoint} 失败：PTY 对已被关闭",
            )
        return fd


def _now_ns() -> int:
    return time.monotonic_ns()


def _wrap_pty(endpoint: str, stage: str, exc: OSError) -> TransportError:
    action = "读取" if stage == _STAGE_READ else "写入"
    return TransportError(_classify(stage, exc), f"{action}端点 {endpoint} 失败：{exc}", cause=exc)


class PtyMasterTransportFactory:
    """Serves ``pty-master://<id>`` endpoints created by :func:`open_pty_pair`.

    Non-POSIX: ``supports()`` is always False and ``create()`` raises
    ``TransportError(UNSUPPORTED)``.
    """

    def supports(self, endpoint: str) -> bool:
        return PTY_AVAILABLE and pair_id_of(endpoint) is not None

    def create(self, config: SerialConfig) -> PtyMasterTransport:
        if not PTY_AVAILABLE:
            raise TransportError(
                TransportErrorKind.UNSUPPORTED,
                "当前平台不支持 PTY（仅 POSIX 提供 pty-master:// 端点）",
            )
        if pair_id_of(config.endpoint) is None:
            raise TransportError(
                TransportErrorKind.UNSUPPORTED,
                f"pty 后端不支持端点 {config.endpoint}（需要 pty-master://<id>）",
            )
        return PtyMasterTransport(config.endpoint, write_timeout=config.write_timeout)
