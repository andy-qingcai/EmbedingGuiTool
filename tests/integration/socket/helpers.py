"""Loopback helpers for the socket integration tests (no external network)."""

from __future__ import annotations

import socket
import threading
import time

from egt.tools.socket.application.dtos import NetMessage, NetSnapshot

TIMEOUT_S = 3.0
HOST = "127.0.0.1"


def wait_until(predicate, timeout_s: float = TIMEOUT_S) -> None:  # noqa: ANN001 - test helper
    """Poll ``predicate`` every 5 ms; fail loudly after ``timeout_s``."""
    deadline = time.monotonic() + timeout_s
    while time.monotonic() < deadline:
        if predicate():
            return
        time.sleep(0.005)
    raise AssertionError(f"condition not met within {timeout_s}s")


def free_port(host: str = HOST) -> int:
    """A port currently free on ``host`` (bound to 0, then released)."""
    probe = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    try:
        probe.bind((host, 0))
        return probe.getsockname()[1]
    finally:
        probe.close()


class Recorder:
    """Thread-safe listener for the tests."""

    def __init__(self) -> None:
        self._lock = threading.Lock()
        self.messages: list[NetMessage] = []
        self.snapshots: list[NetSnapshot] = []

    def on_message(self, message: NetMessage) -> None:
        with self._lock:
            self.messages.append(message)

    def on_snapshot(self, snapshot: NetSnapshot) -> None:
        with self._lock:
            self.snapshots.append(snapshot)

    def payloads(self, direction: str) -> list[bytes]:
        with self._lock:
            return [
                message.data
                for message in self.messages
                if message.direction.value == direction
            ]

    def has_text(self, fragment: str) -> bool:
        with self._lock:
            return any(fragment in message.text for message in self.messages)


class EchoServer:
    """A one-client-at-a-time TCP echo server on a loopback port chosen by the OS."""

    def __init__(self) -> None:
        self._stop = threading.Event()
        self._socket = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        self._socket.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self._socket.bind((HOST, 0))
        self._socket.listen(2)
        self._socket.settimeout(0.05)
        self.port = self._socket.getsockname()[1]
        self._thread = threading.Thread(target=self._run, name="echo-server", daemon=True)
        self._thread.start()

    def _run(self) -> None:
        while not self._stop.is_set():
            try:
                client, _address = self._socket.accept()
            except TimeoutError:
                continue
            except OSError:
                break
            with client:
                client.settimeout(0.05)
                while not self._stop.is_set():
                    try:
                        data = client.recv(65_536)
                    except TimeoutError:
                        continue
                    except OSError:
                        break
                    if not data:
                        break
                    try:
                        client.sendall(data)
                    except OSError:
                        break

    def close(self) -> None:
        self._stop.set()
        try:
            self._socket.close()
        except OSError:
            pass
        self._thread.join(2.0)
