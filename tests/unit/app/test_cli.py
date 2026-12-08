"""CLI parsing tests: arguments, environment hooks and honest startup failure."""

from __future__ import annotations

import argparse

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

    @pytest.mark.parametrize(
        ("argv", "environ"),
        [
            (["--demo"], {}),
            ([], {"EGT_DEMO": "1"}),  # the environment form must mean what the flag means
            (["--mock"], {"EGT_DEMO": "1"}),
        ],
    )
    def test_a_demo_always_runs_on_the_mock_backends(
        self, monkeypatch: pytest.MonkeyPatch, argv: list[str], environ: dict[str, str]
    ) -> None:
        seen: dict[str, object] = {}

        def build(**kwargs: object) -> object:
            seen["build"] = kwargs
            return object()

        def run(services: object, **kwargs: object) -> int:
            seen["run"] = kwargs
            return 0

        for name in ("EGT_MOCK", "EGT_DEMO"):
            monkeypatch.delenv(name, raising=False)
        for name, value in environ.items():
            monkeypatch.setenv(name, value)
        monkeypatch.setattr(cli, "build_services", build)
        monkeypatch.setattr(cli, "run", run)
        assert cli.main(argv) == 0
        assert seen["build"] == {"mock": True, "workspace_dir": None}
        assert seen["run"]["demo"] is True


class TestModes:
    """Flags and environment variables are two spellings of the same switch."""

    @staticmethod
    def _parse(argv: list[str]) -> argparse.Namespace:
        return cli.build_parser().parse_args(argv)

    def test_nothing_asked_is_production(self) -> None:
        assert cli.resolve_modes(self._parse([]), {}) == (False, False)

    def test_mock_flag_and_variable_match(self) -> None:
        assert cli.resolve_modes(self._parse(["--mock"]), {}) == (True, False)
        assert cli.resolve_modes(self._parse([]), {"EGT_MOCK": "1"}) == (True, False)

    def test_demo_flag_and_variable_match(self) -> None:
        assert cli.resolve_modes(self._parse(["--demo"]), {}) == (True, True)
        assert cli.resolve_modes(self._parse([]), {"EGT_DEMO": "1"}) == (True, True)

    def test_mock_without_demo_stays_a_plain_mock(self) -> None:
        assert cli.resolve_modes(self._parse(["--mock"]), {"EGT_MOCK": "1"}) == (True, False)

    def test_only_a_literary_one_turns_a_mode_on(self) -> None:
        environ = {"EGT_MOCK": "true", "EGT_DEMO": "yes"}
        assert cli.resolve_modes(self._parse([]), environ) == (False, False)
        assert cli.resolve_modes(self._parse([]), {"EGT_MOCK": "0", "EGT_DEMO": "0"}) == (
            False,
            False,
        )
