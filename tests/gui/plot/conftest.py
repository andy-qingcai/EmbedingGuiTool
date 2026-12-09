"""Plot GUI tests: what a test leaves behind is taken down where nothing is painted.

A tool module keeps its pane, its bridge and (through the bridge) itself in a
reference cycle with the api it was given (and the fake host keeps the
module's pane-closed callback). Once the test lets go, that cycle is garbage
waiting for a collection - and a collection may run right inside the pane's
own paintEvent, destroying the widget under its painter (a segfault in
``QPainter.fillRect`` that comes and goes). So the tests that activate a
module register it here, and it is deactivated before anything of it can be
painted again; what other cycles are left over is collected while no paint is
running. (Same fixture as the heatmap tests.)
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
    # ``qapp`` is asked for, not used: a QApplication must exist before any test
    # body - the first widget built without one aborts the process.
    yield
    # No paint is in progress here: collecting unreachable cycles now destroys
    # stale widgets at a safe point instead of inside someone's paintEvent.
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
