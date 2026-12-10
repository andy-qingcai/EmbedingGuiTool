"""Data transfer objects of the automation context, as the display sees them.

The display imports this module (and the facade), never the domain or the
runtime directly. Domain value types are re-exported here so the pane keeps one
import surface.
"""

from __future__ import annotations

from dataclasses import dataclass
from enum import Enum

from egt.tools.autotest.domain.plan import StepSpec, TestPlan
from egt.tools.autotest.domain.report import RunSummary, StepResult, Verdict


class RunState(str, Enum):
    IDLE = "idle"
    RUNNING = "running"
    STOPPING = "stopping"
    FINISHED = "finished"
    STOPPED = "stopped"
    ERROR = "error"

    @property
    def is_active(self) -> bool:
        return self in (RunState.RUNNING, RunState.STOPPING)


class SerialDirection(str, Enum):
    TX = "TX"
    RX = "RX"
    SYS = "SYS"


@dataclass(frozen=True, slots=True)
class SourceChoice:
    """One serial session the tool may attach to."""

    session_id: str
    label: str
    is_open: bool


@dataclass(frozen=True, slots=True)
class RunSnapshot:
    """Published state of the automation tool (replaced atomically on change)."""

    revision: int = 0
    state: RunState = RunState.IDLE
    plan_name: str = ""
    source_id: str | None = None
    source_label: str | None = None
    iteration: int = 0
    total_iterations: int = 0
    step_index: int = 0
    total_steps: int = 0
    current_step: str = ""
    passed: int = 0
    failed: int = 0
    skipped: int = 0
    error: str | None = None
    report_dir: str | None = None
    started_ns: int = 0
    finished_ns: int = 0
    dropped_results: int = 0
    dropped_events: int = 0


@dataclass(frozen=True, slots=True)
class TranscriptEntry:
    """One TX/RX line or a tool notice, for the live transcript."""

    wall_ns: int
    direction: SerialDirection
    data: bytes
    text: str = ""


__all__ = [
    "RunSnapshot",
    "RunState",
    "RunSummary",
    "SerialDirection",
    "SourceChoice",
    "StepResult",
    "StepSpec",
    "TestPlan",
    "TranscriptEntry",
    "Verdict",
]
