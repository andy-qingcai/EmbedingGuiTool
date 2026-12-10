"""Report writer: one directory per run, verdicts and transcript on disk."""

from __future__ import annotations

import csv
from pathlib import Path

from egt.tools.autotest.application.dtos import SerialDirection, TranscriptEntry
from egt.tools.autotest.domain.plan import parse_plan
from egt.tools.autotest.domain.report import RunSummary, StepResult, Verdict
from egt.tools.autotest.infrastructure.report_store import ReportWriter


def _plan_text() -> str:
    return '{"name": "demo", "steps": [{"send": "AT", "expect": "OK"}]}'


def test_a_run_writes_plan_report_transcript_and_summary(tmp_path: Path) -> None:
    plan = parse_plan(_plan_text())
    writer = ReportWriter(tmp_path / "sessions")
    writer.begin(plan, _plan_text())
    writer.transcript(TranscriptEntry(1_700_000_000_000_000_000, SerialDirection.TX, b"AT"))
    writer.append(
        StepResult(1, 0, "s", Verdict.PASS, 1, 12, b"AT", b"OK")
    )
    writer.transcript(TranscriptEntry(1_700_000_000_100_000_000, SerialDirection.RX, b"OK"))
    writer.finish(
        RunSummary(
            "demo",
            1_700_000_000_000_000_000,
            1_700_000_001_000_000_000,
            1,
            0,
            0,
            writer.directory,
        )
    )

    report = Path(writer.directory)
    assert report.is_dir() and report.parent == tmp_path / "sessions"
    assert (report / "plan.json").read_text(encoding="utf-8") == _plan_text()
    rows = list(csv.reader((report / "report.csv").open(encoding="utf-8-sig")))
    assert rows[0][0] == "轮次"
    assert rows[1][3] == "PASS"
    assert rows[1][6] == "41 54"  # sent bytes as hex
    transcript = (report / "transcript.log").read_text(encoding="utf-8")
    assert "TX 41 54" in transcript and "RX 4F 4B" in transcript
    summary = (report / "summary.txt").read_text(encoding="utf-8")
    assert "结论：PASS" in summary and "通过：1" in summary


def test_two_runs_in_the_same_second_get_different_directories(tmp_path: Path) -> None:
    plan = parse_plan(_plan_text())
    first = ReportWriter(tmp_path / "sessions")
    first.begin(plan, _plan_text())
    second = ReportWriter(tmp_path / "sessions")
    second.begin(plan, _plan_text())
    assert first.directory != second.directory


def test_abort_records_the_reason(tmp_path: Path) -> None:
    plan = parse_plan(_plan_text())
    writer = ReportWriter(tmp_path / "sessions")
    writer.begin(plan, _plan_text())
    writer.abort("串口掉了")
    assert "串口掉了" in (Path(writer.directory) / "error.txt").read_text(encoding="utf-8")


def test_long_payloads_are_truncated_in_the_transcript(tmp_path: Path) -> None:
    plan = parse_plan(_plan_text())
    writer = ReportWriter(tmp_path / "sessions")
    writer.begin(plan, _plan_text())
    writer.transcript(TranscriptEntry(0, SerialDirection.RX, b"x" * 5000))
    text = (Path(writer.directory) / "transcript.log").read_text(encoding="utf-8")
    assert "共 5000 字节" in text
