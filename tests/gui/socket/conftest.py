"""Socket GUI tests: take a module down before any leftover cycle is collected.

A module keeps its pane, its bridge and (through the facade) itself in a
reference cycle. The tests that activate one register it here, and the conftest
deactivates it - bridge stopped, listener gone, pane scheduled for deletion -
before a garbage collection could run inside a paint event.
"""

from __future__ import annotations

import gc
from collections.abc import Iterator

import pytest
from PyQt6.QtCore import QCoreApplication, QEvent

_MODULES: list[object] = []


def keep(module: object) -> None:
    """Have ``module.deactivate()`` run when the test ends."""
    _MODULES.append(module)


@pytest.fixture(autouse=True)
def _take_down_what_the_test_left(qapp) -> Iterator[None]:
    yield
    gc.collect()
    while _MODULES:
        module = _MODULES.pop()
        deactivate = getattr(module, "deactivate", None)
        if deactivate is not None:
            deactivate()
    app = QCoreApplication.instance()
    if app is not None:
        QCoreApplication.sendPostedEvents(None, QEvent.Type.DeferredDelete)
    gc.collect()
