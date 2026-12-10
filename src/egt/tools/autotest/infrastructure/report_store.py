"""On-disk report of one automation run: plan, verdicts, transcript, summary.

Every run gets its own directory under ``<workspace>/sessions/``. Files are
written incrementally and flushed per row, so a crash or a killed process still
leaves the verdicts that were reached. Only the automation worker thread calls
this object.
"""

from __future__ import annotations

import csv
from datetime import datetime
from pathlib import Path

from egt.shared.codecs import format_hex, safe_decode
from egt.tools.autotest.application.dtos import SerialDirection, TranscriptEntry
from egt.tools.autotest.domain.plan import TestPlan
from egt.tools.autotest.domain.report import RunSummary, StepResult

_TRANSCRIPT_DATA_LIMIT = 2048


class ReportWriter:
    """``ReportPort`` implementation: one directory per run, CSV + log."""

    def __init__(self, sessions_root: Path) -> None:
        self._root = Path(sessions_root)
        self._dir: Path | None = None
        self._csv = None
        self._csv_file = None
        self._transcript = None
        self._encoding = "utf-8"

    @property
    def directory(self) -> str:
        return str(self._dir) if self._dir is not None else ""

    def begin(self, plan: TestPlan, plan_text: str) -> None:
        self._dir = self._make_dir()
        self._encoding = plan.encoding
        (self._dir / "plan.json").write_text(plan_text, encoding="utf-8")
        self._csv_file = (self._dir / "report.csv").open(
            "w", encoding="utf-8-sig", newline=""
        )
        self._csv = csv.writer(self._csv_file)
        self._csv.writerow(
            [
                "轮次",
                "步骤序号",
                "步骤",
                "结果",
                "尝试",
                "耗时ms",
                "发送",
                "回复",
                "错误",
                "路径",
            ]
        )
        self._csv_file.flush()
        self._transcript = (self._dir / "transcript.log").open("w", encoding="utf-8")

    def _make_dir(self) -> Path:
        self._root.mkdir(parents=True, exist_ok=True)
        stamp = datetime.now().strftime("%Y%m%d_%H%M%S")
        candidate = self._root / f"autotest_{stamp}"
        suffix = 2
        while candidate.exists():
            candidate = self._root / f"autotest_{stamp}_{suffix}"
            suffix += 1
        candidate.mkdir()
        return candidate

    def append(self, result: StepResult) -> None:
        if self._csv is None or self._csv_file is None:
            return
        self._csv.writerow(
            [
                result.iteration,
                result.index + 1,
                result.name,
                result.verdict.value,
                result.attempts,
                result.elapsed_ms,
                self._payload(result.sent),
                self._payload(result.received),
                result.error or "",
                result.path,
            ]
        )
        self._csv_file.flush()

    def transcript(self, entry: TranscriptEntry) -> None:
        if self._transcript is None:
            return
        stamp = datetime.fromtimestamp(entry.wall_ns / 1_000_000_000).strftime(
            "%H:%M:%S.%f"
        )[:-3]
        if entry.direction is SerialDirection.SYS:
            detail = safe_decode(entry.data, "utf-8")
        else:
            data = entry.data
            truncated = len(data) > _TRANSCRIPT_DATA_LIMIT
            data = data[:_TRANSCRIPT_DATA_LIMIT]
            text = safe_decode(data, self._encoding)
            detail = f"{format_hex(data)} | {text!r}"
            if truncated:
                detail += f" …（共 {len(entry.data)} 字节）"
        self._transcript.write(f"[{stamp}] {entry.direction.value} {detail}\n")
        self._transcript.flush()

    def finish(self, summary: RunSummary) -> None:
        self._close()
        if self._dir is None:
            return
        seconds = max(0, summary.finished_ns - summary.started_ns) / 1_000_000_000
        overall = "PASS" if summary.failed == 0 and summary.skipped == 0 else "FAIL"
        (self._dir / "summary.txt").write_text(
            f"计划：{summary.plan_name}\n"
            f"结论：{overall}\n"
            f"通过：{summary.passed}\n"
            f"失败：{summary.failed}\n"
            f"跳过：{summary.skipped}\n"
            f"耗时：{seconds:.3f} s\n",
            encoding="utf-8",
        )

    def abort(self, reason: str) -> None:
        if self._dir is not None:
            (self._dir / "error.txt").write_text(reason + "\n", encoding="utf-8")

    def _payload(self, data: bytes) -> str:
        if not data:
            return ""
        truncated = len(data) > _TRANSCRIPT_DATA_LIMIT
        shown = data[:_TRANSCRIPT_DATA_LIMIT]
        text = format_hex(shown)
        if truncated:
            text += f" …（共 {len(data)} 字节）"
        return text

    def _close(self) -> None:
        if self._csv_file is not None:
            self._csv_file.close()
            self._csv_file = None
            self._csv = None
        if self._transcript is not None:
            self._transcript.close()
            self._transcript = None
