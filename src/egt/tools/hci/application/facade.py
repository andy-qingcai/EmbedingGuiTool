"""The one application-layer facade the HCI-log display may talk to.

The pane depends on :class:`HciApi` (a protocol) and gets an implementation by
injection - in production :class:`~egt.tools.hci.application.service.HciService`,
in GUI tests a fake. The display therefore never touches threads or files.

Threading contract
------------------
* One ``hci-worker`` thread owns the parsed log and the current filter.
* :meth:`HciApi.load` and :meth:`HciApi.set_filter` are asynchronous: arguments
  are checked synchronously (raising) and the work happens on the worker; the
  outcome arrives through the listener and the snapshot. A load that is still
  running is abandoned when another one is requested.
* Every listener callback runs on the *hci worker thread*. Callbacks must
  return quickly and must not touch widgets.
* :meth:`HciApi.snapshot`, :meth:`HciApi.record` and :meth:`HciApi.shutdown`
  block briefly and are safe from any thread. ``snapshot`` keeps answering
  after shutdown; the requests raise ``RuntimeError`` then.

Rows
----
A snapshot carries the first :data:`~egt.tools.hci.application.dtos.MAX_ROWS`
rows of the current filter and the number of matching records. More matches
are counted, never sent: the display marks the table as truncated. The pane
asks for the selected record's fields with :meth:`HciApi.record`.
"""

from __future__ import annotations

from typing import Protocol, runtime_checkable

from egt.tools.hci.application.dtos import HciDetail, HciFilter, HciSnapshot
from egt.tools.hci.application.ports import Unsubscribe

#: Key under which the composition root may publish the api in ToolHost.get_service.
SERVICE_KEY = "egt.hci.api"


class HciListener(Protocol):
    """Observer of the log session. All methods are called on the hci worker thread."""

    def on_snapshot(self, snapshot: HciSnapshot) -> None:
        """State, counters, filter result or error changed."""

    def on_progress(self, snapshot: HciSnapshot) -> None:
        """A load is running; throttled to a few times per second."""


@runtime_checkable
class HciApi(Protocol):
    """Use cases of the HCI-log context, as seen by the display."""

    def load(self, path: str) -> None:
        """Read and parse ``path`` (asynchronously; ``loading`` says when done).

        Replaces the current log. A file that is missing, unreadable, empty or
        larger than the limit is reported through the snapshot's ``error``.
        Raises ``HciFileError`` synchronously for a path that is not text or
        empty.
        """

    def set_filter(self, filter: HciFilter) -> None:
        """Restrict the rows the next snapshots carry (asynchronously).

        Raises ``ValueError`` for an unknown kind/direction or a text that is
        not text or too long; the current filter stays then.
        """

    def snapshot(self) -> HciSnapshot: ...

    def record(self, index: int) -> HciDetail | None:
        """Record ``index`` of the current log, decoded.

        ``None`` when no log is loaded or the index is outside it. Raises
        ``ValueError`` for a negative index or one that is not an integer.
        Blocks briefly (one packet is decoded).
        """

    def subscribe(self, listener: HciListener) -> Unsubscribe: ...

    def shutdown(self, timeout_s: float = 3.0) -> None:
        """Stop the worker and drop every listener. Idempotent."""
