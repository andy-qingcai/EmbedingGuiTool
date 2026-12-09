"""The guide's rule "the code must run on Python 3.10" (``AGENTS.md``, 约定).

The development machines run 3.12 or 3.14, so nothing fails by itself when
syntax or names from a later version slip in. These are the two things a newer
interpreter can see: every module parses with the 3.10 grammar, and the names
the guide rules out (``StrEnum``, ``tomllib``, ``Self``) stay out of the code.
What they cannot see is the rest of the library surface: the 3.10 interpreter
itself has never been run (README, 已验证 / 未验证).

Scope is ``src/egt``, like :mod:`tests.architecture.test_layering`.
"""

from __future__ import annotations

import ast
import io
import tokenize
from pathlib import Path

import pytest

PACKAGE_ROOT = Path(__file__).resolve().parents[2] / "src" / "egt"

#: The oldest interpreter the code has to run on.
FEATURE_VERSION = (3, 10)

#: Names AGENTS.md lists as what came after 3.10. They appear in code only as
#: an import or an attribute of one, so any identifier of these names counts.
RULED_OUT_NAMES = ("StrEnum", "tomllib", "Self")


def _modules() -> list[Path]:
    modules = sorted(PACKAGE_ROOT.rglob("*.py"))
    assert modules, f"no modules found under {PACKAGE_ROOT}"
    return modules


def test_the_guard_itself_can_fail() -> None:
    """The grammar switch is honoured: later syntax is refused, 3.10's own accepted.

    Without this the check below would pass on an interpreter that ignores
    ``feature_version`` - a guard that cannot fail proves nothing.
    """
    later = (
        "type Alias = int\n",  # PEP 695 type statement, 3.12
        "def first[T](x: T) -> T: return x\n",  # PEP 695 type parameters, 3.12
        "try:\n    pass\nexcept* ValueError:\n    pass\n",  # exception groups, 3.11
    )
    for source in later:
        with pytest.raises(SyntaxError):
            ast.parse(source, feature_version=FEATURE_VERSION)
    own = (
        "x = (y := 1)\n",  # walrus, 3.8
        "match 1:\n    case 1:\n        pass\n",  # structural pattern matching, 3.10
    )
    for source in own:
        ast.parse(source, feature_version=FEATURE_VERSION)


def test_every_module_parses_with_the_python_310_grammar() -> None:
    violations = []
    for path in _modules():
        try:
            ast.parse(
                path.read_text(encoding="utf-8"),
                filename=str(path),
                feature_version=FEATURE_VERSION,
            )
        except SyntaxError as exc:
            violations.append(f"{path.relative_to(PACKAGE_ROOT.parent)}:{exc.lineno}: {exc.msg}")
    assert not violations, "syntax newer than Python 3.10:\n" + "\n".join(violations)


def test_the_names_the_guide_rules_out_stay_out_of_the_code() -> None:
    # Only identifiers are looked at, so a docstring or a comment may still
    # mention a name ("Self-drawn chart" is a docstring in two chart modules).
    violations = []
    for path in _modules():
        source = path.read_text(encoding="utf-8")
        try:
            tokens = list(tokenize.generate_tokens(io.StringIO(source).readline))
        except tokenize.TokenError as exc:
            where = f"{path.relative_to(PACKAGE_ROOT.parent)}"
            violations.append(f"{where}: cannot be tokenized: {exc}")
            continue
        for token in tokens:
            if token.type == tokenize.NAME and token.string in RULED_OUT_NAMES:
                where = f"{path.relative_to(PACKAGE_ROOT.parent)}:{token.start[0]}"
                violations.append(f"{where}: {token.string} arrived after Python 3.10")
    assert not violations, "\n".join(violations)
