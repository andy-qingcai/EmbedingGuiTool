"""GUI test ordering: tests that run ``QApplication.exec()`` go last.

Observed with PyQt 6.12 / pytest-qt 4.5 on macOS: once ``app.exec()`` has
returned inside the test process, the event processing that ``qtbot.wait*``
relies on (``QApplication.processEvents()``) no longer dispatches timer or
posted events. Any event-driven test that runs after such a test times out,
and its teardown can block in ``processEvents()``. An ``exec()``-based test
that runs after another one is fine: it drives its own event loop.

So the default is to keep ``exec()`` out of the process (spawn ``python -m
egt`` instead); a test that really needs the in-process loop is marked
``app_exec`` and moved to the end by this hook.
"""

from __future__ import annotations

LAST = "app_exec"


def pytest_collection_modifyitems(session, config, items):  # noqa: ARG001 - pytest hook
    tail = [item for item in items if item.get_closest_marker(LAST) is not None]
    if tail:
        items[:] = [item for item in items if item.get_closest_marker(LAST) is None] + tail
