"""The HCI-log application facade: synchronous checks, command posting, shutdown.

Implements :class:`~egt.tools.hci.application.facade.HciApi`. Threading model
(same shape as the other tools):

* One ``hci-worker`` thread (inside :class:`~egt.tools.hci.application.runtime.HciRuntime`)
  owns the parsed log. The service checks arguments synchronously (raising),
  posts the work to the worker, and the outcome arrives through the listener
  and the snapshot.
* ``snapshot`` and ``record`` are safe from any thread; ``record`` decodes one
  packet and blocks only for that.
* ``shutdown`` stops the worker and drops every listener. It is idempotent;
  the service is not restartable afterwards.
"""

from __future__ import annotations

import logging
import threading

from egt.shared.clock import Clock
from egt.tools.hci.application import messages
from egt.tools.hci.application.dtos import MAX_ROWS, HciDetail, HciFilter, HciSnapshot
from egt.tools.hci.application.facade import HciListener, Unsubscribe
from egt.tools.hci.application.ports import HciFileError, HciFilePort
from egt.tools.hci.application.runtime import HciRuntime

_LOG = logging.getLogger(__name__)

#: Largest log the tool reads (64 MiB; a bug-report log is a few MB at most).
DEFAULT_MAX_FILE_BYTES = 64 << 20
#: Rows a snapshot carries (the table's cap).
DEFAULT_MAX_ROWS = MAX_ROWS


class HciService:
    """Owns the worker runtime, the synchronous checks and the shutdown path."""

    def __init__(
        self,
        *,
        file_port: HciFilePort,
        clock: Clock | None = None,
        max_file_bytes: int = DEFAULT_MAX_FILE_BYTES,
        max_rows: int = DEFAULT_MAX_ROWS,
        progress_interval_s: float = 0.25,
        progress_every: int = 2000,
    ) -> None:
        if file_port is None:
            raise ValueError("HciService needs a file port")
        self._lock = threading.Lock()
        self._shut_down = False
        self._runtime = HciRuntime(
            file_port=file_port,
            clock=clock,
            max_file_bytes=max_file_bytes,
            max_rows=max_rows,
            progress_interval_s=progress_interval_s,
            progress_every=progress_every,
        )

    # ---- reading ----------------------------------------------------------------------

    def load(self, path: str) -> None:
        """Read ``path`` (asynchronously); failures arrive through the snapshot."""
        self._require_running()
        if not isinstance(path, str):
            raise HciFileError(messages.file_path_not_text(path))
        if not path.strip():
            raise HciFileError(messages.file_path_required())
        self._runtime.post_load(path.strip())

    def set_filter(self, filter: HciFilter) -> None:
        """Apply ``filter`` (asynchronously); an unusable one raises ``ValueError``."""
        self._require_running()
        if not isinstance(filter, HciFilter):
            raise TypeError(f"filter must be an HciFilter, got {filter!r}")
        self._runtime.post_filter(filter.validated())

    # ---- observation ------------------------------------------------------------------

    def snapshot(self) -> HciSnapshot:
        """The latest state (works after shutdown as well)."""
        return self._runtime.snapshot()

    def record(self, index: int) -> HciDetail | None:
        """Record ``index`` of the current log, decoded; ``None`` when it holds none."""
        return self._runtime.record(index)

    def subscribe(self, listener: HciListener) -> Unsubscribe:
        """Deliver the worker's events to ``listener``; a no-op after shutdown."""
        unsubscribe = self._runtime.add_listener(listener)
        with self._lock:
            if not self._shut_down:
                return unsubscribe
        # shutdown won the race: undo the registration (it dropped every listener).
        unsubscribe()
        return lambda: None

    def shutdown(self, timeout_s: float = 3.0) -> None:
        """Stop the worker and drop every listener. Idempotent."""
        with self._lock:
            first_call = not self._shut_down
            self._shut_down = True
        if not first_call:
            return
        ended = self._runtime.stop(timeout_s)
        self._runtime.drop_listeners()
        if not ended:
            _LOG.warning(messages.worker_busy(timeout_s))

    # ---- guards -----------------------------------------------------------------------

    def _require_running(self) -> None:
        with self._lock:
            if self._shut_down:
                raise RuntimeError(messages.service_closed())
