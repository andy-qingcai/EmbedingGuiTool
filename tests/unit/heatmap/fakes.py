"""Test doubles for the heatmap application layer: fake sources and listeners.

Everything here is offline: no real port is opened or enumerated. The fakes
mirror the outbound ports of the heatmap context (``ports.py``); tests drive
the runtime's listener methods directly, the way the serial tool's worker
threads would.
"""

from __future__ import annotations

import threading
import time
from collections.abc import Callable, Iterator, Sequence
from dataclasses import replace
from pathlib import Path

from egt.tools.heatmap.application import messages
from egt.tools.heatmap.application.dtos import RawChunk, SourceInfo, SourceKind, SourcePort
from egt.tools.heatmap.application.ports import SourceError


def wait_until(
    predicate: Callable[[], bool], timeout_s: float = 3.0, interval_s: float = 0.005
) -> None:
    """Poll ``predicate`` on real time until it holds (bounded; no fixed sleeps)."""
    deadline = time.monotonic() + timeout_s
    while time.monotonic() < deadline:
        if predicate():
            return
        time.sleep(interval_s)
    raise AssertionError(f"condition not met within {timeout_s}s")


class FakeSerialSource:
    """``SerialSourcePort`` over an in-memory session table.

    ``subscribe`` hands the listener back to the test: call
    :meth:`deliver` / :meth:`emit_changed` to drive it from any thread, the
    way the serial tool's worker threads would.
    """

    def __init__(self) -> None:
        self._lock = threading.Lock()
        self._sessions: dict[str, SourceInfo] = {}
        self._listeners: list[object] = []
        self._counter = 0
        #: Source ids ``open`` was asked to open, in order.
        self.opened: list[str] = []
        #: Source ids ``close`` was asked to close, in order.
        self.closed: list[str] = []
        #: Raised by ``open`` when set (a port that refuses to open).
        self.open_error: Exception | None = None
        #: Endpoints ``open`` refuses because another session holds them.
        self.busy_endpoints: set[str] = set()
        #: Raised by ``close`` when set (a session that refuses to close).
        self.close_error: Exception | None = None
        #: Raised by ``list_ports`` when set (a port scan that failed).
        self.port_scan_error: Exception | None = None
        self.ports = [
            SourcePort(device="/dev/cu.fakeA", description="Fake A"),
            SourcePort("/dev/cu.fakeB"),
        ]

    # -- SerialSourcePort -----------------------------------------------------------

    def sessions(self) -> list[SourceInfo]:
        """The alive sessions - what the port promises, as the real adapter filters."""
        with self._lock:
            return [info for info in self._sessions.values() if info.is_open]

    def list_ports(self) -> list[SourcePort]:
        if self.port_scan_error is not None:
            raise SourceError(messages.port_scan_failed(str(self.port_scan_error)))
        return list(self.ports)

    def is_endpoint_busy(self, endpoint: str) -> bool:
        with self._lock:
            return endpoint in self.busy_endpoints

    def open(self, endpoint: str, *, baudrate: int = 115200, label: str | None = None) -> str:
        with self._lock:
            if self.open_error is not None:
                raise self.open_error
            if endpoint in self.busy_endpoints:
                raise SourceError(messages.serial_port_busy(endpoint))
            self._counter += 1
            source_id = f"serial-{self._counter}"
            self._sessions[source_id] = SourceInfo(
                source_id, SourceKind.SERIAL, label or endpoint, is_open=True
            )
            self.opened.append(endpoint)
        return source_id

    def close(self, source_id: str) -> None:
        with self._lock:
            self.closed.append(source_id)
            info = self._sessions.get(source_id)
            if info is not None:
                self._sessions[source_id] = replace(info, is_open=False)
        if self.close_error is not None:
            raise self.close_error

    def subscribe(self, listener: object) -> Callable[[], None]:
        with self._lock:
            self._listeners.append(listener)

        def _unsubscribe() -> None:
            with self._lock:
                try:
                    self._listeners.remove(listener)
                except ValueError:
                    pass

        return _unsubscribe

    # -- test-side triggers -----------------------------------------------------------

    def add_session(
        self,
        source_id: str,
        *,
        is_open: bool = True,
        display_name: str | None = None,
        error: str | None = None,
    ) -> SourceInfo:
        """Register a session without notifying any listener."""
        info = SourceInfo(
            source_id,
            SourceKind.SERIAL,
            display_name or source_id,
            is_open=is_open,
            error=error,
        )
        with self._lock:
            self._sessions[source_id] = info
        return info

    def emit_changed(self, info: SourceInfo) -> None:
        """Fire ``on_source_changed(info)`` on every subscriber."""
        with self._lock:
            self._sessions[info.source_id] = info
            listeners = tuple(self._listeners)
        for listener in listeners:
            listener.on_source_changed(info)

    def deliver(self, source_id: str, data: bytes, timestamp_ns: int | None = None) -> None:
        """Deliver one chunk of ``source_id`` through ``on_chunks``."""
        self.deliver_chunks(source_id, [data], timestamp_ns=timestamp_ns)

    def deliver_chunks(
        self, source_id: str, parts: Sequence[bytes], timestamp_ns: int | None = None
    ) -> None:
        """Deliver several chunks of ``source_id`` in one ``on_chunks`` call."""
        stamp = time.time_ns() if timestamp_ns is None else timestamp_ns
        chunks = [RawChunk(source_id, stamp, bytes(part)) for part in parts]
        with self._lock:
            listeners = tuple(self._listeners)
        for listener in listeners:
            listener.on_chunks(chunks)


class FakeFileSource:
    """``FileSourcePort`` over an in-memory ``{path: bytes}`` table."""

    def __init__(
        self,
        files: dict[str, bytes] | None = None,
        *,
        chunk_size: int = 4096,
        fail_size: bool = False,
        fail_read: bool = False,
        fail_os: bool = False,
        fail_after_chunks: int = 0,
        on_chunk: Callable[[int], None] | None = None,
    ) -> None:
        self._files = dict(files or {})
        self.chunk_size = max(int(chunk_size), 1)
        self.fail_size = fail_size
        self.fail_read = fail_read
        self.fail_os = fail_os
        self.fail_after_chunks = fail_after_chunks
        self.on_chunk = on_chunk
        self.yielded_chunks = 0

    def size(self, path: Path) -> int:
        name = str(path)
        if self.fail_os:
            raise OSError(f"disk error on {name}")
        if self.fail_size:
            raise SourceError(messages.file_unreadable(name, "size probe failed"))
        if name not in self._files:
            raise SourceError(messages.file_not_found(name))
        return len(self._files[name])

    def chunks(self, path: Path, *, max_bytes: int) -> Iterator[bytes]:
        name = str(path)
        if self.fail_read:
            raise SourceError(messages.file_unreadable(name, "read failed"))
        if name not in self._files:
            raise SourceError(messages.file_not_found(name))
        data = self._files[name]
        if len(data) > max_bytes:
            raise SourceError(messages.file_unreadable(name, "read limit exceeded"))
        delivered = 0
        for start in range(0, len(data), self.chunk_size):
            if self.fail_after_chunks and delivered >= self.fail_after_chunks:
                raise SourceError(messages.file_unreadable(name, "read failed mid-file"))
            if self.on_chunk is not None:
                self.on_chunk(delivered)
            self.yielded_chunks += 1
            delivered += 1
            yield data[start : start + self.chunk_size]


class RecordingListener:
    """Thread-safe event recorder with polling waits."""

    def __init__(self) -> None:
        self._lock = threading.Lock()
        self._events: list[tuple[str, object, int]] = []

    # -- HeatmapListener ----------------------------------------------------------------

    def on_frames(self, notice: object) -> None:
        self._record("frames", notice)

    def on_snapshot(self, snapshot: object) -> None:
        self._record("snapshot", snapshot)

    def on_stats(self, snapshot: object) -> None:
        self._record("stats", snapshot)

    # -- test-side surface ----------------------------------------------------------------

    def _record(self, kind: str, payload: object) -> None:
        with self._lock:
            self._events.append((kind, payload, time.monotonic_ns()))

    def events(self) -> list[tuple[str, object, int]]:
        with self._lock:
            return list(self._events)

    def of_kind(self, kind: str) -> list[object]:
        return [payload for event_kind, payload, _ in self.events() if event_kind == kind]

    def notices(self) -> list[object]:
        return self.of_kind("frames")

    def snapshots(self) -> list[object]:
        return self.of_kind("snapshot")

    def stats_events(self) -> list[object]:
        return self.of_kind("stats")

    def clear(self) -> None:
        with self._lock:
            self._events.clear()

    def wait_for(
        self, predicate: Callable[[RecordingListener], bool], timeout_s: float = 3.0
    ) -> None:
        """Poll until ``predicate(self)`` holds (bounded; no fixed sleeps)."""
        wait_until(lambda: predicate(self), timeout_s)


class FailingListener:
    """A listener whose every callback raises (the worker must skip and go on)."""

    def __init__(self, message: str = "listener bug") -> None:
        self._message = message
        self.calls = 0

    def on_frames(self, notice: object) -> None:
        self.calls += 1
        raise RuntimeError(self._message)

    def on_snapshot(self, snapshot: object) -> None:
        self.calls += 1
        raise RuntimeError(self._message)

    def on_stats(self, snapshot: object) -> None:
        self.calls += 1
        raise RuntimeError(self._message)
