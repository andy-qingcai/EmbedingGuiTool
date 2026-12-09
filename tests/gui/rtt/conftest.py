"""RTT GUI tests: take a module down where nothing is painted.

The same rule as the plot and heatmap packages: a tool module keeps its pane,
its bridge and itself in a reference cycle with the api; a collection may run
inside a paintEvent and destroy a widget under its painter. Activated modules
are registered with :func:`keep` and deactivated before any collection.
"""

from __future__ import annotations

import gc
from collections.abc import Iterator

import pytest
from PyQt6.QtCore import QCoreApplication, QEvent

_MODULES: list[object] = []


def keep(module: object) -> None:
    """Have ``module.deactivate()`` run when the test ends (whatever the test does itself)."""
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
