"""CLI parsing tests: arguments, environment hooks and honest startup failure."""

from __future__ import annotations

import pytest

from egt.app import cli
from egt.app.bootstrap import ENV_EXIT_AFTER_MS


class TestParser:
    def test_defaults(self) -> None:
        args = cli.build_parser().parse_args([])
        assert (args.mock, args.demo, args.open, args.log_level) == (False, False, "", None)

    def test_flags_and_workspace(self, tmp_path) -> None:
        args = cli.build_parser().parse_args(
            ["--mock", "--open", "serial,crc", "--workspace", str(tmp_path), "--log-level", "debug"]
        )
        assert args.mock is True
        assert args.open == "serial,crc"
        assert args.workspace == tmp_path
        assert args.log_level == "debug"

    def test_version_prints_and_exits_zero(self, capsys) -> None:
        with pytest.raises(SystemExit) as excinfo:
            cli.build_parser().parse_args(["--version"])
        assert excinfo.value.code == 0
        assert "egt " in capsys.readouterr().out

    def test_unknown_log_level_is_rejected(self) -> None:
        with pytest.raises(SystemExit):
            cli.build_parser().parse_args(["--log-level", "loud"])


class TestHelpers:
    def test_split_tool_ids_tolerates_blanks(self) -> None:
        assert cli.split_tool_ids(" serial, crc ,,") == ("serial", "crc")
        assert cli.split_tool_ids("") == ()

    def test_exit_hook_reads_only_non_negative_integers(self) -> None:
        assert cli.exit_after_ms_from_environ({ENV_EXIT_AFTER_MS: "500"}) == 500
        assert cli.exit_after_ms_from_environ({ENV_EXIT_AFTER_MS: "abc"}) is None
        assert cli.exit_after_ms_from_environ({}) is None
        assert cli.exit_after_ms_from_environ({ENV_EXIT_AFTER_MS: "-5"}) is None


class TestStartupFailure:
    def test_a_broken_object_graph_is_reported_not_swallowed(
        self, monkeypatch: pytest.MonkeyPatch, capsys: pytest.CaptureFixture[str]
    ) -> None:
        def explode(**_kwargs: object) -> None:
            raise OSError("settings directory is read-only")

        monkeypatch.setattr(cli, "build_services", explode)
        assert cli.main(["--mock"]) == cli.EXIT_STARTUP_FAILED
        assert "EGT 启动失败" in capsys.readouterr().err

    def test_demo_implies_mock(self, monkeypatch: pytest.MonkeyPatch) -> None:
        seen: dict[str, object] = {}

        def record(**kwargs: object) -> None:
            seen.update(kwargs)
            raise RuntimeError("stop before Qt starts")

        monkeypatch.setenv("EGT_MOCK", "")
        monkeypatch.setattr(cli, "build_services", record)
        cli.main(["--demo"])
        assert seen["mock"] is True
