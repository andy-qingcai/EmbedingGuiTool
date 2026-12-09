"""Test references written in the documents point at tests that exist.

The guide asks every rule in the docs to name the test that goes red when it
is broken. That is worth as much as the names are right: a class or a test
renamed later, or a name typed from memory, turns the pointer into decoration
(one did: a plot document named the class ``TestWiring`` for two tests that
live in ``TestSerialSource`` - same file - and several read-throughs did not
notice). This reads
the documents and resolves each reference of these forms against the real
test tree:

* ``tests/.../file.py::Class::test_name``, ``...::Class``, ``...::test_name``
* ``file.py::...`` - the file is looked up by name under ``tests/``
* ``Class::test_name`` - some class of that name has the test
* ``::test_name`` - the test exists somewhere
* ``TestSomething`` standing alone in prose - a class of that name exists

A bare ``test_something`` in prose is not resolved: it is too easily part of
an example or a wildcard (``test_*_display_depends_only_on_the_facade``).
"""

from __future__ import annotations

import ast
import re
from collections import defaultdict
from collections.abc import Iterator
from dataclasses import dataclass, field
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[2]
TESTS_ROOT = REPO_ROOT / "tests"

#: The documents that cite tests: these three at the root, and ``docs/`` recursively.
DOCUMENTS = ("README.md", "AGENTS.md", "CHANGELOG.md", "docs")

#: ASCII only: a path glued to Chinese text must not swallow the characters next to it.
REFERENCE = re.compile(
    r"(?P<path>(?:[\w./-]+/)?[\w.-]+\.py)::(?:(?P<cls>\w+)(?:::(?P<test>test_\w+))?)?"
    r"|(?<![\w.:])(?P<bare_cls>\w+)::(?P<bare_test>test_\w+)"
    r"|(?<![\w.:])::(?P<only_test>test_\w+)"
    r"|(?<![\w.])(?P<alone_cls>Test[A-Z]\w*)",
    re.ASCII,
)


@dataclass
class Tree:
    """``files``: path -> {class, or None for module level -> test names}."""

    files: dict[str, dict[str | None, set[str]]] = field(default_factory=dict)
    by_name: dict[str, list[str]] = field(default_factory=lambda: defaultdict(list))
    classes: dict[str, set[str]] = field(default_factory=lambda: defaultdict(set))
    tests: set[str] = field(default_factory=set)

    @classmethod
    def read(cls) -> Tree:
        tree = cls()
        for path in sorted(TESTS_ROOT.rglob("*.py")):
            relative = path.relative_to(REPO_ROOT).as_posix()
            tree.by_name[path.name].append(relative)
            entry: dict[str | None, set[str]] = {None: set()}
            tree.files[relative] = entry
            for node in ast.parse(path.read_text(encoding="utf-8")).body:
                if isinstance(node, ast.ClassDef):
                    entry[node.name] = {
                        item.name
                        for item in node.body
                        if isinstance(item, ast.FunctionDef) and item.name.startswith("test_")
                    }
                    tree.classes[node.name] |= entry[node.name]
                elif isinstance(node, ast.FunctionDef) and node.name.startswith("test_"):
                    entry[None].add(node.name)
                    tree.tests.add(node.name)
        return tree


def problems_in_text(text: str, origin: str, tree: Tree) -> list[str]:
    """Every reference in ``text`` that does not resolve, as ``origin:line: reference - why``."""
    problems = []
    for lineno, line in enumerate(text.splitlines(), start=1):
        for match in REFERENCE.finditer(line):
            # A prefix ("test_x_*") names several tests at once: not one reference to check.
            if line[match.end():match.end() + 1] != "*":
                wrong = _what_is_wrong(match, tree)
                if wrong:
                    problems.append(f"{origin}:{lineno}: {match.group(0)} - {wrong}")
    return problems


def _what_is_wrong(match: re.Match[str], tree: Tree) -> str | None:
    groups = match.groupdict()
    alone = groups["alone_cls"]
    if alone is not None:
        return None if alone in tree.classes else "no test class of that name"
    # The three "::" forms name the same things; put them in one place.
    path = groups["path"]
    cls = groups["cls"] or groups["bare_cls"]
    test = groups["test"] or groups["bare_test"] or groups["only_test"]
    if test is None and cls is not None and cls.startswith("test_"):
        cls, test = None, cls  # "file.py::test_name": the test sits at module level or in a class
    candidates: list[str] = []
    if path is not None:
        if "/" in path:
            if not (REPO_ROOT / path).is_relative_to(TESTS_ROOT):
                return None  # a reference into src/ or scripts/: not a test file
            candidates = [path] if path in tree.files else []
        else:
            candidates = tree.by_name.get(path, [])
        if not candidates:
            return f"no such file under tests/: {path}"
    if test is None:
        if path is None or cls is None:
            return None  # nothing precise enough to check
        if not any(cls in tree.files[c] for c in candidates):
            return "no such class in that file"
        return None
    if path is not None:
        if cls is None:
            found = any(test in names for c in candidates for names in tree.files[c].values())
            return None if found else "no such test in that file"
        found = any(test in tree.files[c].get(cls, set()) for c in candidates)
        return None if found else "that class has no such test there"
    if cls is not None:
        return None if test in tree.classes.get(cls, set()) else "no such class with that test"
    return None if test in tree.tests else "no such test"


def _documents() -> Iterator[Path]:
    for name in DOCUMENTS:
        target = REPO_ROOT / name
        if target.is_dir():
            yield from sorted(target.rglob("*.md"))
        elif target.is_file():
            yield target


def test_the_checker_sees_a_wrong_name_and_leaves_the_other_forms_alone() -> None:
    tree = Tree.read()
    good = "test_shutdown_is_idempotent_closes_the_owned_session_and_keeps_reading"
    fine = (
        f"see `tests/unit/plot/test_service.py::TestShutdown::{good}`",
        f"see `TestShutdown::{good}`",
        "see `test_service.py::TestShutdown` and `::test_rule_examples`",
        "in `TestSettings` the store may refuse",  # a class standing alone in prose
        "`TestIngest::test_the_dropped_chunk_count_starts_over_with_*`",  # several at once
        "`src/egt/app/cli.py::main`",  # not a test file
        "a bare test_name in prose is not checked",
    )
    for text in fine:
        assert problems_in_text(text, "doc", tree) == [], text

    service = "tests/unit/plot/test_service.py"
    missing = "tests/unit/plot/test_nothing.py::test_x"
    wrong = [
        (f"{service}::TestWiring::{good}", "that class has no such test there"),
        (missing, "no such file under tests/: tests/unit/plot/test_nothing.py"),
        ("TestWiring::test_rule_examples", "no such class with that test"),
        ("TestShutdown::test_nobody_wrote_this", "no such class with that test"),
        ("::test_nobody_wrote_this", "no such test"),
        ("test_layering.py::TestWiring", "no such class in that file"),
        ("TestNoSuchClass", "no test class of that name"),  # TestWiring does exist, elsewhere
    ]
    for reference, why in wrong:
        expected = [f"doc:1: {reference} - {why}"]
        for text in (f"`{reference}`", f"见 {reference}。", f"（{reference}）"):
            assert problems_in_text(text, "doc", tree) == expected, text
    # Right next to a class that exists, only the wrong one is reported.
    both = problems_in_text("见TestNoSuchClass与TestSettings", "doc", tree)
    assert both == ["doc:1: TestNoSuchClass - no test class of that name"]


def test_every_test_reference_in_the_documents_points_at_a_test() -> None:
    tree = Tree.read()
    documents = list(_documents())
    assert len(documents) >= 10, [str(path) for path in documents]
    problems = []
    for document in documents:
        origin = document.relative_to(REPO_ROOT).as_posix()
        problems.extend(problems_in_text(document.read_text(encoding="utf-8"), origin, tree))
    listed = "\n".join(problems)
    assert not problems, "test references in the documents that point at nothing:\n" + listed
