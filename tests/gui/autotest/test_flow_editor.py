"""FlowEditorDialog: build nested plans through the tree, serialize valid JSON."""

from __future__ import annotations

import json

import pytest
from PyQt6.QtCore import Qt
from PyQt6.QtWidgets import QLineEdit, QMessageBox, QTreeWidgetItem

from egt.tools.autotest.domain.plan import parse_plan
from egt.tools.autotest.presentation.flow_editor import (
    _ROLE_CONTAINER,
    _ROLE_NODE,
    FlowEditorDialog,
)

pytestmark = pytest.mark.gui


def _text(steps: list[dict]) -> str:
    return json.dumps({"name": "demo", "steps": steps}, ensure_ascii=False)


def _find_item(dialog: FlowEditorDialog, predicate) -> QTreeWidgetItem:  # noqa: ANN001
    def walk(item: QTreeWidgetItem):
        if predicate(item):
            return item
        for index in range(item.childCount()):
            hit = walk(item.child(index))
            if hit is not None:
                return hit
        return None

    for index in range(dialog.tree.topLevelItemCount()):
        hit = walk(dialog.tree.topLevelItem(index))
        if hit is not None:
            return hit
    raise AssertionError("item not found")


def test_it_renders_nested_steps(qtbot) -> None:
    dialog = FlowEditorDialog(
        _text(
            [
                {"type": "if", "name": "判断", "condition": {"var": "x", "op": "==", "value": 1},
                 "then": [{"send": "A"}], "else": [{"send": "B"}]},
                {"type": "repeat", "name": "重复", "times": 2, "steps": [{"send": "C"}]},
            ]
        )
    )
    qtbot.addWidget(dialog)
    labels = [dialog.tree.topLevelItem(i).text(0) for i in range(dialog.tree.topLevelItemCount())]
    assert labels == ["如果 · 判断", "循环 · 重复"]
    if_item = dialog.tree.topLevelItem(0)
    assert if_item.childCount() == 2
    assert if_item.child(0).text(0).startswith("如果成立")
    assert if_item.child(0).childCount() == 1


def test_adding_an_action_and_renaming_it_roundtrips(qtbot, monkeypatch) -> None:
    dialog = FlowEditorDialog(_text([{"name": "旧", "send": "A"}]))
    qtbot.addWidget(dialog)
    dialog.add_action_button.click()
    name = dialog._fields["name"]  # noqa: SLF001
    assert isinstance(name, QLineEdit)
    name.setText("新步骤")
    dialog._apply_current()  # noqa: SLF001
    dialog.accept()
    assert dialog.result() == dialog.DialogCode.Accepted
    plan = parse_plan(dialog.plan_text)
    assert [step.name for step in plan.steps] == ["旧", "新步骤"]


def test_adding_an_if_with_children(qtbot) -> None:
    dialog = FlowEditorDialog(
        _text(
            [
                {"name": "读", "send": "R", "expect": r"\d+", "save": "x", "save_regex": r"(\d+)"}
            ]
        )
    )
    qtbot.addWidget(dialog)
    dialog.add_if_button.click()
    if_item = _find_item(dialog, lambda item: item.text(0).startswith("如果 ·"))
    dialog.tree.setCurrentItem(if_item)
    var_field = dialog._fields["condition.var"]  # noqa: SLF001
    assert isinstance(var_field, QLineEdit)
    var_field.setText("x")
    dialog._apply_current()  # noqa: SLF001
    container = if_item.child(0)
    dialog.tree.setCurrentItem(container)
    dialog.add_action_button.click()
    dialog.accept()
    raw = json.loads(dialog.plan_text)
    assert raw["steps"][1]["type"] == "if"
    assert len(raw["steps"][1]["then"]) == 1
    assert raw["steps"][1]["then"][0]["send"] == "AT\r\n"


def test_adding_a_repeat_with_a_body(qtbot) -> None:
    dialog = FlowEditorDialog(_text([{"name": "旧", "send": "A"}]))
    qtbot.addWidget(dialog)
    dialog.add_repeat_button.click()
    repeat_item = _find_item(dialog, lambda item: item.text(0).startswith("循环 ·"))
    body = repeat_item.child(0)
    assert body.data(0, _ROLE_CONTAINER) == "steps"
    dialog.tree.setCurrentItem(body)
    dialog.add_action_button.click()
    dialog.accept()
    raw = json.loads(dialog.plan_text)
    assert raw["steps"][1]["type"] == "repeat"
    assert raw["steps"][1]["times"] == 1
    assert len(raw["steps"][1]["steps"]) == 1


def test_dragging_a_step_up_and_down_reorders_the_list(qtbot) -> None:
    dialog = FlowEditorDialog(_text([{"name": "A", "send": "A"}, {"name": "B", "send": "B"}]))
    qtbot.addWidget(dialog)
    dialog.tree.setCurrentItem(dialog.tree.topLevelItem(1))
    dialog.up_button.click()
    dialog.accept()
    raw = json.loads(dialog.plan_text)
    assert [step["name"] for step in raw["steps"]] == ["B", "A"]


def test_an_invalid_plan_cannot_be_opened(qtbot) -> None:
    with pytest.raises(ValueError, match="不是可编辑的 JSON"):
        FlowEditorDialog("{not json")


def test_accept_refuses_invalid_edits(qtbot, monkeypatch) -> None:
    warnings: list[str] = []
    monkeypatch.setattr(QMessageBox, "warning", lambda *args: warnings.append(args[2]))
    dialog = FlowEditorDialog(_text([{"name": "旧", "send": "A"}]))
    qtbot.addWidget(dialog)
    dialog.add_if_button.click()  # condition references an undefined variable
    if_item = _find_item(dialog, lambda item: item.text(0).startswith("如果 ·"))
    dialog.tree.setCurrentItem(if_item.child(0))
    dialog.add_action_button.click()
    dialog.accept()
    assert warnings and "未定义" in warnings[0]
    assert dialog.result() != dialog.DialogCode.Accepted


def test_the_tree_marks_nodes_and_containers(qtbot) -> None:
    dialog = FlowEditorDialog(
        _text([{"type": "repeat", "times": 1, "steps": [{"send": "A"}]}])
    )
    qtbot.addWidget(dialog)
    repeat_item = dialog.tree.topLevelItem(0)
    assert isinstance(repeat_item.data(0, _ROLE_NODE), int)
    assert repeat_item.child(0).data(0, _ROLE_CONTAINER) == "steps"
    assert repeat_item.child(0).child(0).data(0, _ROLE_NODE) is not None
    assert repeat_item.data(0, Qt.ItemDataRole.UserRole) is not None
