"""The only application-layer facade the firmware display may talk to.

Widgets depend on :class:`FirmwareApi` (a protocol) and receive an
implementation by injection - in production ``FirmwareService``, in GUI tests a
fake. The display never opens or parses a file.

Threading contract
------------------
* One ``firmware-worker`` thread owns the file reads and the parsers. It is
  the only thread that publishes snapshots; listeners are called there, so a
  listener must return quickly and must not touch widgets (the module's bridge
  turns the event into a queued Qt signal).
* ``load_elf`` / ``load_map`` / ``compare`` check their argument synchronously
  and post the read; the outcome arrives through the listener and the snapshot.
  ``snapshot`` / ``subscribe`` / ``shutdown`` are safe from any thread.
* A request after ``shutdown`` raises ``RuntimeError``; ``snapshot`` keeps
  answering with the last state.
* The last successful report stays in the snapshot while a new file is read or
  after a failed read; ``error`` says what went wrong and ``pending_*`` says
  what is in flight.
* ``compare`` reads a baseline for the *current* report. The baseline report
  and the computed ``diff`` stay in the snapshot until ``clear_baseline`` or
  until a new current report loads successfully (the old comparison no longer
  describes the new image). A failed read leaves the previous baseline and
  diff in place, exactly like a failed current read leaves the old report.
"""

from __future__ import annotations

from collections.abc import Callable
from typing import Protocol, runtime_checkable

from egt.tools.firmware.application.dtos import FirmwareSnapshot

#: Key under which a composition root may publish the firmware api in ToolHost.get_service.
SERVICE_KEY = "egt.firmware.api"

Unsubscribe = Callable[[], None]


class FirmwareListener(Protocol):
    """Observer of the firmware session. ``on_snapshot`` runs on the worker thread."""

    def on_snapshot(self, snapshot: FirmwareSnapshot) -> None: ...


@runtime_checkable
class FirmwareApi(Protocol):
    """Use cases of the firmware analysis context, as seen by the display."""

    def load_elf(self, path: str) -> None:
        """Read and parse an ELF file asynchronously.

        Raises ``FirmwareRequestError`` synchronously for a path that is not
        text or is empty. A file that is missing, unreadable, too large or not
        a readable ELF arrives as ``snapshot().error``.
        """

    def load_map(self, path: str) -> None:
        """Read and parse a GNU ld map file asynchronously; same rules as ``load_elf``."""

    def compare(self, path: str) -> None:
        """Read ``path`` as the baseline of the current report and diff the two.

        Refused synchronously with ``FirmwareRequestError`` when no current
        report is loaded ("请先加载当前固件，再选择基线") or the path is not
        text / empty. A file of the other kind arrives as
        ``snapshot().error`` with a Chinese message; a failed read keeps the
        previous baseline and diff. The comparison itself runs on the worker.
        A successful ``load_elf`` / ``load_map`` drops the baseline and diff.
        """

    def clear_baseline(self) -> None:
        """Drop the baseline report and its diff asynchronously; same rules as ``compare``."""

    def snapshot(self) -> FirmwareSnapshot: ...

    def subscribe(self, listener: FirmwareListener) -> Unsubscribe:
        """Deliver every published snapshot to ``listener``; returns an unsubscribe call."""

    def shutdown(self, timeout_s: float = 3.0) -> None:
        """Stop the worker and drop every listener. Idempotent; not restartable."""
