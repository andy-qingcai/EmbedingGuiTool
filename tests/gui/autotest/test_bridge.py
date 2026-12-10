"""AutotestBridge: worker-thread events reach the GUI thread in order, bounded."""

from __future__ import annotations

import threading

import pytest

from egt.tools.autotest.application.dtos import (
    RunSnapshot,
    RunState,
    SerialDirection,
    StepResult,
    TranscriptEntry,
)
from egt.tools.autotest.domain.report import Verdict
from egt.tools.autotest.presentation.bridge import AutotestBridge

pytestmark = pytest.mark.gui


def test_events_are_flushed_on_the_gui_thread(qtbot) -> None:
    bridge = AutotestBridge()
    bridge.start()
    snapshots: list[RunSnapshot] = []
    results: list[StepResult] = []
    transcripts: list[TranscriptEntry] = []
    bridge.snapshot_changed.connect(snapshots.append)
    bridge.result_ready.connect(results.append)
    bridge.transcript_ready.connect(transcripts.append)

    def worker() -> None:
        bridge.on_snapshot(RunSnapshot(state=RunState.RUNNING))
        bridge.on_result(StepResult(1, 0, "s", Verdict.PASS, 1, 1, b"a", b"b"))
        bridge.on_transcript(TranscriptEntry(1, SerialDirection.TX, b"a"))

    thread = threading.Thread(target=worker)
    thread.start()
    thread.join()
    qtbot.waitUntil(lambda: bool(snapshots and results and transcripts), timeout=3000)
    assert snapshots[0].state is RunState.RUNNING
    assert results[0].verdict is Verdict.PASS
    assert transcripts[0].data == b"a"
    bridge.stop()


def test_overflow_drops_non_snapshots_first_and_reports_the_count(qtbot) -> None:
    bridge = AutotestBridge(queue_size=3)
    bridge.start()
    dropped: list[int] = []
    bridge.overflow_notice.connect(dropped.append)
    bridge.on_snapshot(RunSnapshot(state=RunState.RUNNING))
    for index in range(3):
        bridge.on_result(StepResult(1, index, "s", Verdict.PASS, 1, 1, b"", b""))
    qtbot.waitUntil(lambda: dropped == [1], timeout=3000)
    bridge.stop()
