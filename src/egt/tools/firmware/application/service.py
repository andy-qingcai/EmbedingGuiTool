"""The firmware service: one worker thread for reads and parses, snapshots out.

Implements :class:`~egt.tools.firmware.application.facade.FirmwareApi`.
Requests are checked on the caller's thread, posted to the worker, and the
outcome is published as an immutable :class:`FirmwareSnapshot`. Nothing in
here knows Qt.
"""

from __future__ import annotations

import logging
import queue
import threading
from dataclasses import replace
from typing import Any

from egt.tools.firmware.application import messages
from egt.tools.firmware.application.dtos import FirmwareSnapshot
from egt.tools.firmware.application.facade import FirmwareListener, Unsubscribe
from egt.tools.firmware.application.ports import (
    FileReaderPort,
    FileReadError,
    FirmwareRequestError,
)
from egt.tools.firmware.domain.diff import compare_elf, compare_map
from egt.tools.firmware.domain.elf import parse_elf
from egt.tools.firmware.domain.errors import ElfError, MapError
from egt.tools.firmware.domain.map import parse_map
from egt.tools.firmware.domain.report import ElfReport, MapReport

_LOG = logging.getLogger(__name__)

_KIND_ELF = "elf"
_KIND_MAP = "map"
_JOB_BASELINE = "baseline"
_JOB_CLEAR = "clear"


class FirmwareService:
    """Owns the worker thread, the published snapshot and the listener list."""

    def __init__(self, reader: FileReaderPort) -> None:
        if reader is None:
            raise ValueError("FirmwareService needs a file reader")
        self._reader = reader
        self._lock = threading.Lock()
        self._listeners: list[FirmwareListener] = []
        self._snapshot = FirmwareSnapshot()
        self._queue: queue.Queue[tuple[str, str] | None] = queue.Queue()
        self._closed = False
        self._thread = threading.Thread(
            target=self._run, name="firmware-worker", daemon=True
        )
        self._thread.start()

    # ---- requests ---------------------------------------------------------------------

    def load_elf(self, path: str) -> None:
        self._post(path, _KIND_ELF)

    def load_map(self, path: str) -> None:
        self._post(path, _KIND_MAP)

    def compare(self, path: str) -> None:
        self._require_running()
        if not isinstance(path, str):
            raise FirmwareRequestError(messages.path_not_text(path))
        if not path.strip():
            raise FirmwareRequestError(messages.baseline_path_required())
        snapshot = self.snapshot()
        if snapshot.elf is not None:
            kind = _KIND_ELF
        elif snapshot.map is not None:
            kind = _KIND_MAP
        else:
            raise FirmwareRequestError(messages.baseline_needs_current())
        self._publish(
            loading=True,
            pending_path=path,
            pending_kind=kind,
            pending_baseline=True,
            error=None,
        )
        self._queue.put((_JOB_BASELINE, path))

    def clear_baseline(self) -> None:
        self._require_running()
        # A queued job keeps the request order: a comparison posted earlier
        # finishes first, then its baseline is dropped.
        self._queue.put((_JOB_CLEAR, ""))

    def _post(self, path: str, kind: str) -> None:
        self._require_running()
        if not isinstance(path, str):
            raise FirmwareRequestError(messages.path_not_text(path))
        if not path.strip():
            raise FirmwareRequestError(messages.path_required())
        self._publish(
            loading=True,
            pending_path=path,
            pending_kind=kind,
            pending_baseline=False,
            error=None,
        )
        self._queue.put((kind, path))

    # ---- observation ------------------------------------------------------------------

    def snapshot(self) -> FirmwareSnapshot:
        with self._lock:
            return self._snapshot

    def subscribe(self, listener: FirmwareListener) -> Unsubscribe:
        if not callable(getattr(listener, "on_snapshot", None)):
            raise TypeError("listener must provide on_snapshot(snapshot)")
        with self._lock:
            if self._closed:
                return lambda: None
            self._listeners.append(listener)

        def unsubscribe() -> None:
            with self._lock:
                if listener in self._listeners:
                    self._listeners.remove(listener)

        return unsubscribe

    def shutdown(self, timeout_s: float = 3.0) -> None:
        """Stop the worker and drop every listener. Idempotent."""
        with self._lock:
            if self._closed:
                return
            self._closed = True
            self._listeners.clear()
        self._queue.put(None)
        if self._thread is threading.current_thread():
            return  # a listener shut the service down from the worker itself
        self._thread.join(timeout_s)
        if self._thread.is_alive():
            _LOG.warning(
                "firmware service: worker still alive %.1f s after shutdown", timeout_s
            )

    # ---- worker -----------------------------------------------------------------------

    def _run(self) -> None:
        while True:
            job = self._queue.get()
            if job is None:
                return
            with self._lock:
                if self._closed:
                    return
            kind, path = job
            if kind == _JOB_CLEAR:
                self._process_clear()
            elif kind == _JOB_BASELINE:
                self._process_baseline(path)
            else:
                self._process_load(kind, path)

    def _process_load(self, kind: str, path: str) -> None:
        try:
            data = self._reader.read(path)
            if kind == _KIND_ELF:
                report = parse_elf(data, path=path)
                self._publish(
                    loading=False,
                    pending_path=None,
                    pending_kind=None,
                    pending_baseline=False,
                    error=None,
                    source_path=path,
                    source_kind=_KIND_ELF,
                    elf=report,
                    map=None,
                    # The stored comparison describes the old image; a new
                    # current report invalidates it.
                    baseline_path=None,
                    baseline_kind=None,
                    baseline_elf=None,
                    baseline_map=None,
                    diff=None,
                )
            else:
                report = parse_map(data, path=path)
                self._publish(
                    loading=False,
                    pending_path=None,
                    pending_kind=None,
                    pending_baseline=False,
                    error=None,
                    source_path=path,
                    source_kind=_KIND_MAP,
                    elf=None,
                    map=report,
                    baseline_path=None,
                    baseline_kind=None,
                    baseline_elf=None,
                    baseline_map=None,
                    diff=None,
                )
        except FileReadError as exc:
            # The adapter's message already names the path and the reason.
            self._fail(str(exc))
        except Exception as exc:  # noqa: BLE001 - the worker must survive a bad file
            _LOG.exception("firmware service: reading %s failed", path)
            self._fail(messages.load_failed(path, str(exc)))

    def _process_baseline(self, path: str) -> None:
        try:
            current = self.snapshot()
            if current.elf is not None:
                data = self._reader.read(path)
                baseline = _parse_elf_baseline(data, path)
                diff = compare_elf(baseline, current.elf)
                changes: dict[str, Any] = {"baseline_elf": baseline, "baseline_map": None}
                kind = _KIND_ELF
            elif current.map is not None:
                data = self._reader.read(path)
                baseline = _parse_map_baseline(data, path)
                diff = compare_map(baseline, current.map)
                changes = {"baseline_map": baseline, "baseline_elf": None}
                kind = _KIND_MAP
            else:
                # The current report disappeared between the request and the
                # worker (only a successful load can clear it, and that also
                # clears a pending baseline; this is the defensive path).
                self._fail(messages.baseline_needs_current())
                return
            self._publish(
                loading=False,
                pending_path=None,
                pending_kind=None,
                pending_baseline=False,
                error=None,
                baseline_path=path,
                baseline_kind=kind,
                diff=diff,
                **changes,
            )
        except FileReadError as exc:
            self._fail(str(exc))
        except FirmwareRequestError as exc:
            # A type mismatch: the message already explains it in Chinese.
            self._fail(str(exc))
        except Exception as exc:  # noqa: BLE001 - the worker must survive a bad file
            _LOG.exception("firmware service: comparing with %s failed", path)
            self._fail(messages.compare_failed(path, str(exc)))

    def _process_clear(self) -> None:
        # Only the baseline fields: a load posted just after this request may
        # already have set ``loading`` and must keep it.
        self._publish(
            baseline_path=None,
            baseline_kind=None,
            baseline_elf=None,
            baseline_map=None,
            diff=None,
            error=None,
        )

    # ---- publication ------------------------------------------------------------------

    def _fail(self, message: str) -> None:
        self._publish(
            loading=False,
            pending_path=None,
            pending_kind=None,
            pending_baseline=False,
            error=message,
        )

    def _publish(self, **changes: Any) -> None:
        with self._lock:
            snapshot = replace(
                self._snapshot,
                revision=self._snapshot.revision + 1,
                **changes,
            )
            self._snapshot = snapshot
            listeners = tuple(self._listeners)
        for listener in listeners:
            try:
                listener.on_snapshot(snapshot)
            except Exception:  # noqa: BLE001 - one bad listener must not stop the rest
                _LOG.exception("firmware service: a listener failed on a snapshot")

    def _require_running(self) -> None:
        with self._lock:
            if self._closed:
                raise RuntimeError(messages.service_closed())


def _parse_elf_baseline(data: bytes, path: str) -> ElfReport:
    """Parse an ELF baseline, naming a map file as a type mismatch."""
    try:
        return parse_elf(data, path=path)
    except ElfError as first:
        try:
            parse_map(data, path=path)
        except MapError:
            raise first from None
        raise FirmwareRequestError(
            messages.baseline_kind_mismatch(path, "ELF", "MAP")
        ) from None


def _parse_map_baseline(data: bytes, path: str) -> MapReport:
    """Parse a map baseline, naming an ELF file as a type mismatch."""
    try:
        return parse_map(data, path=path)
    except MapError as first:
        try:
            parse_elf(data, path=path)
        except ElfError:
            raise first from None
        raise FirmwareRequestError(
            messages.baseline_kind_mismatch(path, "MAP", "ELF")
        ) from None
