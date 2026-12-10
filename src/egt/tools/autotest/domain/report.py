"""Result records of one automation run (pure data; the writer lives outside)."""

from __future__ import annotations

from dataclasses import dataclass
from enum import Enum


class Verdict(str, Enum):
    PASS = "PASS"
    FAIL = "FAIL"
    SKIP = "SKIP"


@dataclass(frozen=True, slots=True)
class StepResult:
    """One executed step, with the exact bytes sent and received for its verdict."""

    iteration: int  # 1-based
    index: int  # 0-based step index
    name: str
    verdict: Verdict
    attempts: int
    elapsed_ms: int
    sent: bytes
    received: bytes
    error: str | None = None
    path: str = ""


@dataclass(frozen=True, slots=True)
class RunSummary:
    """Final counters of a run; ``report_dir`` is ``None`` when nothing was written."""

    plan_name: str
    started_ns: int
    finished_ns: int
    passed: int
    failed: int
    skipped: int
    report_dir: str | None = None

    @property
    def total(self) -> int:
        return self.passed + self.failed + self.skipped
