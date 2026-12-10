"""Automation against a real (simulated) serial session: open -> run -> report."""

from __future__ import annotations

import json
import time
from pathlib import Path

from egt.app.bootstrap import build_services
from egt.tools.autotest.application.dtos import RunState


def _wait(predicate, timeout: float = 5.0) -> None:
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        if predicate():
            return
        time.sleep(0.01)
    raise AssertionError("condition not reached")


def test_a_plan_runs_against_the_echo_device_and_writes_a_report(tmp_path: Path) -> None:
    services = build_services(
        mock=True, workspace_dir=tmp_path, config_dir=tmp_path / "config"
    )
    api = services.autotest_api
    try:
        api.open_serial("sim://echo", label="回显")
        _wait(lambda: any(choice.is_open for choice in api.list_sessions()))
        plan = json.dumps(
            {
                "name": "回显产测",
                "steps": [
                    {"name": "回显", "send": "hello\n", "expect": "hello", "timeout_ms": 2000}
                ],
            }
        )
        api.start(plan, repeat=1, stop_on_fail=True)
        _wait(lambda: api.snapshot().state is RunState.FINISHED)
        snapshot = api.snapshot()
        assert (snapshot.passed, snapshot.failed) == (1, 0)
        report = Path(snapshot.report_dir)
        assert (report / "report.csv").is_file()
        assert "PASS" in (report / "report.csv").read_text(encoding="utf-8-sig")
        assert (report / "summary.txt").is_file()
        assert (report / "transcript.log").is_file()
    finally:
        services.shutdown()
    # The tool opened the session itself; shutdown closed it.
    assert api.list_sessions() == []
