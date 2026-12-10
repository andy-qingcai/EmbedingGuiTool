"""A visual editor for the JSON plan: a tree of steps and a property form.

The dialog never invents a second execution model: it edits the same JSON
objects the plan parser consumes. Nested blocks are shown as children, and
``accept`` validates the generated text with the real ``parse_plan`` before it
is handed back to the pane.
"""

from __future__ import annotations

import json
from typing import Any

from PyQt6.QtCore import Qt
from PyQt6.QtWidgets import (
    QCheckBox,
    QComboBox,
    QDialog,
    QDialogButtonBox,
    QFormLayout,
    QHBoxLayout,
    QLabel,
    QLineEdit,
    QMessageBox,
    QPushButton,
    QScrollArea,
    QSpinBox,
    QTreeWidget,
    QTreeWidgetItem,
    QVBoxLayout,
    QWidget,
)

from egt.tools.autotest.domain.errors import PlanError
from egt.tools.autotest.domain.plan import SAVE_INT_FORMATS, parse_plan

_ROLE_NODE = Qt.ItemDataRole.UserRole
_ROLE_CONTAINER = Qt.ItemDataRole.UserRole + 1
_CONTAINER_TITLES = {"then": "如果成立（then）", "else": "否则（else）", "steps": "循环体"}
_CONDITION_OPS = ("==", "!=", ">", "<", ">=", "<=", "exists", "not_exists")


def _kind(node: dict[str, Any]) -> str:
    return str(node.get("type", "action"))


def _label(node: dict[str, Any]) -> str:
    kind = _kind(node)
    name = str(node.get("name", ""))
    prefix = {"action": "动作", "if": "如果", "repeat": "循环"}.get(kind, kind)
    return f"{prefix} · {name}" if name else prefix


def _new_action() -> dict[str, Any]:
    return {"type": "action", "name": "新步骤", "send": "AT\r\n", "timeout_ms": 1000}


def _new_if() -> dict[str, Any]:
    return {
        "type": "if",
        "name": "新条件",
        "condition": {"var": "x", "op": "==", "value": 1},
        "then": [],
        "else": [],
    }


def _new_repeat() -> dict[str, Any]:
    return {"type": "repeat", "name": "新循环", "times": 1, "steps": []}


def _escape_text(value: str) -> str:
    return (
        value.replace("\\", "\\\\")
        .replace("\r", "\\r")
        .replace("\n", "\\n")
        .replace("\t", "\\t")
    )


def _unescape_text(value: str) -> str:
    result: list[str] = []
    index = 0
    while index < len(value):
        char = value[index]
        if char == "\\" and index + 1 < len(value):
            following = value[index + 1]
            mapping = {"r": "\r", "n": "\n", "t": "\t", "\\": "\\", "\"": "\""}
            if following in mapping:
                result.append(mapping[following])
                index += 2
                continue
        result.append(char)
        index += 1
    return "".join(result)


class FlowEditorDialog(QDialog):
    """Edit a plan as a tree; returns the serialized text in :attr:`plan_text`."""

    def __init__(self, plan_text: str, parent: QWidget | None = None) -> None:
        super().__init__(parent)
        self.setWindowTitle("可视化编辑产测流程")
        self.resize(1000, 700)
        try:
            raw = json.loads(plan_text)
            if not isinstance(raw, dict) or not isinstance(raw.get("steps"), list):
                raise ValueError("计划顶层必须是带 steps 数组的 JSON 对象")
        except Exception as exc:  # noqa: BLE001 - the caller turns this into a message
            raise ValueError(f"当前计划不是可编辑的 JSON：{exc}") from exc
        self._raw: dict[str, Any] = raw
        self._root_steps: list[dict[str, Any]] = raw["steps"]
        self._current_item: QTreeWidgetItem | None = None
        self._current_node: dict[str, Any] | None = None
        self._fields: dict[str, QWidget] = {}
        self._nodes: dict[int, dict[str, Any]] = {}
        self._form_host: QWidget | None = None
        self._plan_text = ""

        self.name_edit = QLineEdit(str(raw.get("name", "未命名产测")))
        self.encoding_edit = QLineEdit(str(raw.get("encoding", "utf-8")))
        top = QHBoxLayout()
        top.addWidget(QLabel("计划名"))
        top.addWidget(self.name_edit, 1)
        top.addWidget(QLabel("编码"))
        top.addWidget(self.encoding_edit, 1)

        self.tree = QTreeWidget()
        self.tree.setHeaderLabels(["流程"])
        self.tree.setMinimumWidth(360)
        self.tree.currentItemChanged.connect(self._on_selection_changed)

        self.add_action_button = QPushButton("＋ 动作")
        self.add_action_button.clicked.connect(lambda: self._add_node(_new_action()))
        self.add_if_button = QPushButton("＋ 如果")
        self.add_if_button.clicked.connect(lambda: self._add_node(_new_if()))
        self.add_repeat_button = QPushButton("＋ 循环")
        self.add_repeat_button.clicked.connect(lambda: self._add_node(_new_repeat()))
        self.delete_button = QPushButton("删除")
        self.delete_button.clicked.connect(self._delete_selected)
        self.up_button = QPushButton("上移")
        self.up_button.clicked.connect(lambda: self._move_selected(-1))
        self.down_button = QPushButton("下移")
        self.down_button.clicked.connect(lambda: self._move_selected(1))
        buttons = QVBoxLayout()
        for button in (
            self.add_action_button,
            self.add_if_button,
            self.add_repeat_button,
            self.delete_button,
            self.up_button,
            self.down_button,
        ):
            buttons.addWidget(button)
        buttons.addStretch(1)

        self.scroll = QScrollArea()
        self.scroll.setWidgetResizable(True)
        self.form_panel = QWidget()
        self.form_layout = QVBoxLayout(self.form_panel)
        self.scroll.setWidget(self.form_panel)

        left = QVBoxLayout()
        left.addWidget(self.tree, 1)
        left.addLayout(buttons)
        body = QHBoxLayout()
        body.addLayout(left, 1)
        body.addWidget(self.scroll, 1)

        self._buttons = QDialogButtonBox(
            QDialogButtonBox.StandardButton.Ok | QDialogButtonBox.StandardButton.Cancel
        )
        self._buttons.button(QDialogButtonBox.StandardButton.Ok).setText("保存到计划")
        self._buttons.button(QDialogButtonBox.StandardButton.Cancel).setText("取消")
        self._buttons.accepted.connect(self.accept)
        self._buttons.rejected.connect(self.reject)

        layout = QVBoxLayout(self)
        layout.addLayout(top)
        layout.addLayout(body, 1)
        layout.addWidget(self._buttons)

        self._rebuild()

    # ---- result -------------------------------------------------------------------

    @property
    def plan_text(self) -> str:
        return self._plan_text

    # ---- tree construction ----------------------------------------------------------

    def _rebuild(self, select: dict[str, Any] | None = None) -> None:
        self.tree.clear()
        self._nodes.clear()
        item_by_id: dict[int, QTreeWidgetItem] = {}
        for node in self._root_steps:
            item_by_id[id(node)] = self._add_item(None, node, item_by_id)
        self.tree.expandAll()
        target = item_by_id.get(id(select)) if select is not None else None
        if target is not None:
            self.tree.setCurrentItem(target)
        elif self.tree.topLevelItemCount() > 0:
            self.tree.setCurrentItem(self.tree.topLevelItem(0))
        else:
            self.tree.clearSelection()
            self._current_item = None
            self._current_node = None
            self._clear_form()

    def _add_item(
        self,
        parent: QTreeWidgetItem | None,
        node: dict[str, Any],
        item_by_id: dict[int, QTreeWidgetItem],
    ) -> QTreeWidgetItem:
        item = QTreeWidgetItem([_label(node)])
        uid = id(node)
        self._nodes[uid] = node
        item.setData(0, _ROLE_NODE, uid)
        if parent is None:
            self.tree.addTopLevelItem(item)
        else:
            parent.addChild(item)
        kind = _kind(node)
        if kind in ("if", "repeat"):
            titles = ("then", "else") if kind == "if" else ("steps",)
            for title in titles:
                container = QTreeWidgetItem([_CONTAINER_TITLES[title]])
                container.setData(0, _ROLE_CONTAINER, title)
                item.addChild(container)
                for child in node.get(title, []):
                    item_by_id[id(child)] = self._add_item(container, child, item_by_id)
        return item

    # ---- selection and form ---------------------------------------------------------

    def _on_selection_changed(self, current: QTreeWidgetItem | None, _previous) -> None:  # noqa: ANN001
        self._apply_current()
        self._current_item = current
        uid = current.data(0, _ROLE_NODE) if current is not None else None
        self._current_node = self._nodes.get(uid) if isinstance(uid, int) else None
        self._clear_form()
        if self._current_node is None:
            self._show_hint("选择一个步骤，或用左侧按钮新建/选择容器。")
            return
        self._build_form(self._current_node)

    def _clear_form(self) -> None:
        if self._form_host is not None:
            self._form_host.deleteLater()
            self._form_host = None
        self._fields.clear()
        while self.form_layout.count():
            item = self.form_layout.takeAt(0)
            widget = item.widget()
            if widget is not None:
                widget.deleteLater()

    def _show_hint(self, text: str) -> None:
        label = QLabel(text)
        label.setWordWrap(True)
        self.form_layout.addWidget(label)
        self.form_layout.addStretch(1)

    def _build_form(self, node: dict[str, Any]) -> None:
        kind = _kind(node)
        host = QWidget()
        form = QFormLayout(host)
        self._form_host = host
        self._add_line(form, "name", "名称", str(node.get("name", "")))
        if kind == "action":
            send = QLineEdit(_escape_text(str(node.get("send", ""))))
            send.setPlaceholderText("文本；\\r\\n 等转义会原样保留")
            form.addRow("send（文本）", send)
            self._fields["send"] = send
            self._add_line(form, "send_hex", "send_hex", str(node.get("send_hex", "")))
            self._add_line(form, "expect", "expect（正则）", str(node.get("expect", "")))
            self._add_line(form, "expect_hex", "expect_hex", str(node.get("expect_hex", "")))
            self._add_spin(
                form, "timeout_ms", "超时 ms", int(node.get("timeout_ms", 1000)), 1, 600000
            )
            self._add_spin(
                form, "delay_ms", "发送前等待 ms", int(node.get("delay_ms", 0)), 0, 600000
            )
            self._add_spin(form, "retries", "重试", int(node.get("retries", 0)), 0, 10)
            check = QCheckBox("失败也继续")
            check.setChecked(bool(node.get("continue_on_fail", False)))
            form.addRow(check)
            self._fields["continue_on_fail"] = check
            self._add_line(form, "save", "save（变量名）", str(node.get("save", "")))
            self._add_line(
                form, "save_regex", "save_regex（1 个捕获组）", str(node.get("save_regex", ""))
            )
            self._add_line(form, "save_hex", "save_hex（偏移:长度）", str(node.get("save_hex", "")))
            combo = QComboBox()
            combo.addItem("（不转数字）", None)
            for fmt in sorted(SAVE_INT_FORMATS):
                combo.addItem(fmt, fmt)
            current = node.get("save_int")
            index = combo.findData(current)
            combo.setCurrentIndex(max(0, index))
            form.addRow("save_int", combo)
            self._fields["save_int"] = combo
            self._add_line(form, "min", "min", "" if "min" not in node else str(node["min"]))
            self._add_line(form, "max", "max", "" if "max" not in node else str(node["max"]))
            self._add_line(
                form, "equals", "equals", "" if "equals" not in node else str(node["equals"])
            )
        elif kind == "if":
            self._add_condition(form, node.get("condition", {}), "condition")
        else:
            times = node.get("times")
            self._add_spin(form, "times", "times（固定次数）", int(times or 1), 1, 10000)
            self._add_spin(
                form,
                "max_iterations",
                "while 最大轮数",
                int(node.get("max_iterations", 1000)),
                1,
                10000,
            )
            self._add_spin(
                form, "interval_ms", "轮间隔 ms", int(node.get("interval_ms", 0)), 0, 600000
            )
            if "while" in node:
                self._add_condition(form, node.get("while", {}), "while")
            else:
                self._add_condition(form, {}, "while")
        apply_button = QPushButton("应用修改")
        apply_button.clicked.connect(self._apply_current)
        form.addRow(apply_button)
        self.form_layout.addWidget(host)
        self.form_layout.addStretch(1)

    def _add_line(self, form: QFormLayout, key: str, label: str, text: str) -> None:
        edit = QLineEdit(text)
        form.addRow(label, edit)
        self._fields[key] = edit

    def _add_spin(
        self, form: QFormLayout, key: str, label: str, value: int, low: int, high: int
    ) -> None:
        spin = QSpinBox()
        spin.setRange(low, high)
        spin.setValue(max(low, min(high, value)))
        form.addRow(label, spin)
        self._fields[key] = spin

    def _add_condition(self, form: QFormLayout, condition: dict[str, Any], key: str) -> None:
        self._add_line(form, f"{key}.var", "变量", str(condition.get("var", "")))
        op = QComboBox()
        op.addItems(list(_CONDITION_OPS))
        current = str(condition.get("op", "=="))
        op.setCurrentText(current if current in _CONDITION_OPS else "==")
        form.addRow("比较", op)
        self._fields[f"{key}.op"] = op
        value = condition.get("value", "")
        self._add_line(form, f"{key}.value", "值", "" if value is None else str(value))

    # ---- editing --------------------------------------------------------------------

    def _apply_current(self) -> None:
        node = self._current_node
        if node is None or not self._fields:
            return
        kind = _kind(node)
        node["name"] = self._text("name")
        if kind == "action":
            for key in ("send_hex", "expect", "expect_hex", "save", "save_regex", "save_hex"):
                self._set_optional(node, key, self._text(key))
            send = self._fields["send"]
            assert isinstance(send, QLineEdit)
            self._set_optional(node, "send", _unescape_text(send.text()))
            for key in ("timeout_ms", "delay_ms", "retries"):
                spin = self._fields[key]
                assert isinstance(spin, QSpinBox)
                node[key] = spin.value()
            check = self._fields["continue_on_fail"]
            assert isinstance(check, QCheckBox)
            if check.isChecked():
                node["continue_on_fail"] = True
            else:
                node.pop("continue_on_fail", None)
            combo = self._fields["save_int"]
            assert isinstance(combo, QComboBox)
            value = combo.currentData()
            if value:
                node["save_int"] = value
            else:
                node.pop("save_int", None)
            for key in ("min", "max", "equals"):
                text = self._text(key).strip()
                if not text:
                    node.pop(key, None)
                else:
                    try:
                        node[key] = int(text)
                    except ValueError:
                        try:
                            node[key] = float(text)
                        except ValueError:
                            node[key] = text  # validation reports it
        elif kind == "if":
            node["condition"] = self._condition("condition")
        else:
            times = self._fields["times"]
            assert isinstance(times, QSpinBox)
            node["times"] = times.value()
            spin = self._fields["max_iterations"]
            assert isinstance(spin, QSpinBox)
            node["max_iterations"] = spin.value()
            interval = self._fields["interval_ms"]
            assert isinstance(interval, QSpinBox)
            node["interval_ms"] = interval.value()
            condition = self._condition("while")
            if condition.get("var"):
                node["while"] = condition
                node.pop("times", None)
            else:
                node.pop("while", None)
        item = self._current_item
        if item is not None:
            item.setText(0, _label(node))

    def _text(self, key: str) -> str:
        widget = self._fields.get(key)
        return widget.text() if isinstance(widget, QLineEdit) else ""

    def _set_optional(self, node: dict[str, Any], key: str, value: str) -> None:
        if value.strip():
            node[key] = value
        else:
            node.pop(key, None)

    def _condition(self, key: str) -> dict[str, Any]:
        var = self._text(f"{key}.var").strip()
        combo = self._fields[f"{key}.op"]
        assert isinstance(combo, QComboBox)
        op = combo.currentText()
        raw = self._text(f"{key}.value").strip()
        value: Any = raw
        if raw.lower() in ("true", "false"):
            value = raw.lower() == "true"
        else:
            try:
                value = int(raw)
            except ValueError:
                try:
                    value = float(raw)
                except ValueError:
                    value = raw
        condition: dict[str, Any] = {"var": var, "op": op}
        if op not in ("exists", "not_exists"):
            condition["value"] = value
        return condition

    # ---- structure actions ----------------------------------------------------------

    def _parent_list_for(self, item: QTreeWidgetItem) -> list[dict[str, Any]]:
        parent = item.parent()
        if parent is None:
            return self._root_steps
        title = parent.data(0, _ROLE_CONTAINER)
        owner = parent.parent()
        uid = owner.data(0, _ROLE_NODE) if owner is not None else None
        node = self._nodes.get(uid) if isinstance(uid, int) else None
        if isinstance(node, dict) and isinstance(title, str):
            children = node.setdefault(title, [])
            if isinstance(children, list):
                return children
        return self._root_steps

    def _target_list(self) -> list[dict[str, Any]]:
        item = self.tree.currentItem()
        if item is None:
            return self._root_steps
        if item.data(0, _ROLE_CONTAINER) is not None:
            owner = item.parent()
            uid = owner.data(0, _ROLE_NODE) if owner is not None else None
            node = self._nodes.get(uid) if isinstance(uid, int) else None
            title = item.data(0, _ROLE_CONTAINER)
            if isinstance(node, dict) and isinstance(title, str):
                return node.setdefault(title, [])
        return self._parent_list_for(item)

    def _add_node(self, node: dict[str, Any]) -> None:
        self._apply_current()
        items = self._target_list()
        current = self.tree.currentItem()
        uid = current.data(0, _ROLE_NODE) if current is not None else None
        if current is not None and isinstance(uid, int):
            siblings = self._parent_list_for(current)
            index = siblings.index(self._nodes[uid]) + 1
            siblings.insert(index, node)
        else:
            items.append(node)
        self._rebuild(select=node)

    def _delete_selected(self) -> None:
        item = self.tree.currentItem()
        if item is None or item.data(0, _ROLE_NODE) is None:
            return
        node = self._nodes[item.data(0, _ROLE_NODE)]
        siblings = self._parent_list_for(item)
        siblings.remove(node)
        self._rebuild()

    def _move_selected(self, delta: int) -> None:
        item = self.tree.currentItem()
        if item is None or item.data(0, _ROLE_NODE) is None:
            return
        node = self._nodes[item.data(0, _ROLE_NODE)]
        siblings = self._parent_list_for(item)
        index = siblings.index(node)
        target = index + delta
        if not 0 <= target < len(siblings):
            return
        siblings[index], siblings[target] = siblings[target], siblings[index]
        self._rebuild(select=node)

    # ---- accept -----------------------------------------------------------------------

    def accept(self) -> None:  # noqa: N802 - Qt override
        self._apply_current()
        raw = {
            "name": self.name_edit.text().strip() or "未命名产测",
            "encoding": self.encoding_edit.text().strip() or "utf-8",
            "steps": self._root_steps,
        }
        text = json.dumps(raw, ensure_ascii=False, indent=2)
        try:
            parse_plan(text)
        except PlanError as exc:
            QMessageBox.warning(self, "计划无效", str(exc))
            return
        self._plan_text = text
        super().accept()
