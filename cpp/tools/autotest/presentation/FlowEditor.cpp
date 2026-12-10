#include "tools/autotest/presentation/FlowEditor.h"

#include "tools/autotest/domain/Errors.h"
#include "tools/autotest/domain/Plan.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QScrollArea>
#include <QSpinBox>
#include <QTreeWidget>
#include <QTreeWidgetItem>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace egt::autotest {
namespace {

constexpr int NODE_ROLE = Qt::UserRole;
constexpr int CONTAINER_ROLE = Qt::UserRole + 1;

const QStringList kConditionOps = {
    QStringLiteral("=="), QStringLiteral("!="),  QStringLiteral(">"),
    QStringLiteral("<"),  QStringLiteral(">="),  QStringLiteral("<="),
    QStringLiteral("exists"), QStringLiteral("not_exists"),
};

const QHash<QString, QString> kContainerTitles = {
    {QStringLiteral("then"), QStringLiteral("如果成立（then）")},
    {QStringLiteral("else"), QStringLiteral("否则（else）")},
    {QStringLiteral("steps"), QStringLiteral("循环体")},
};

const QStringList kSaveIntFormats = {
    QStringLiteral("s16be"), QStringLiteral("s16le"), QStringLiteral("s32be"),
    QStringLiteral("s32le"), QStringLiteral("u16be"), QStringLiteral("u16le"),
    QStringLiteral("u32be"), QStringLiteral("u32le"), QStringLiteral("u8"),
};

QString jsonText(const QJsonValue &value)
{
    if (value.isString()) {
        return value.toString();
    }
    if (value.isDouble()) {
        const double number = value.toDouble();
        if (std::floor(number) == number && std::abs(number) < 1e15) {
            return QString::number(static_cast<qint64>(number));
        }
        return QString::number(number, 'g', 15);
    }
    if (value.isBool()) {
        return value.toBool() ? QStringLiteral("True") : QStringLiteral("False");
    }
    return {};
}

} // namespace

FlowEditorDialog::FlowEditorDialog(const QString &planText, QWidget *parent)
    : QDialog(parent)
{
    setWindowTitle(QStringLiteral("可视化编辑产测流程"));
    resize(1000, 700);
    m_warning = [this](const QString &message) {
        QMessageBox::warning(this, QStringLiteral("计划无效"), message);
    };

    QJsonParseError parseError{};
    const QJsonDocument document = QJsonDocument::fromJson(planText.toUtf8(), &parseError);
    if (parseError.error != QJsonParseError::NoError) {
        throw std::runtime_error(
            QStringLiteral("当前计划不是可编辑的 JSON：%1").arg(parseError.errorString()).toStdString());
    }
    if (!document.isObject() || !document.object().value(QStringLiteral("steps")).isArray()) {
        throw std::runtime_error(
            QStringLiteral("当前计划不是可编辑的 JSON：计划顶层必须是带 steps 数组的 JSON 对象")
                .toStdString());
    }
    const QJsonObject raw = document.object();
    nameEdit = new QLineEdit(raw.value(QStringLiteral("name")).toString(
                                 QStringLiteral("未命名产测")),
                             this);
    encodingEdit = new QLineEdit(
        raw.value(QStringLiteral("encoding")).toString(QStringLiteral("utf-8")), this);

    auto *top = new QHBoxLayout();
    top->addWidget(new QLabel(QStringLiteral("计划名"), this));
    top->addWidget(nameEdit, 1);
    top->addWidget(new QLabel(QStringLiteral("编码"), this));
    top->addWidget(encodingEdit, 1);

    tree = new QTreeWidget(this);
    tree->setHeaderLabels({QStringLiteral("流程")});
    tree->setMinimumWidth(360);
    connect(tree, &QTreeWidget::currentItemChanged, this,
            &FlowEditorDialog::onSelectionChanged);

    addActionButton = new QPushButton(QStringLiteral("＋ 动作"), this);
    addIfButton = new QPushButton(QStringLiteral("＋ 如果"), this);
    addRepeatButton = new QPushButton(QStringLiteral("＋ 循环"), this);
    deleteButton = new QPushButton(QStringLiteral("删除"), this);
    upButton = new QPushButton(QStringLiteral("上移"), this);
    downButton = new QPushButton(QStringLiteral("下移"), this);
    connect(addActionButton, &QPushButton::clicked, this, [this]() {
        addNode(newNode(QStringLiteral("action")));
    });
    connect(addIfButton, &QPushButton::clicked, this, [this]() {
        addNode(newNode(QStringLiteral("if")));
    });
    connect(addRepeatButton, &QPushButton::clicked, this, [this]() {
        addNode(newNode(QStringLiteral("repeat")));
    });
    connect(deleteButton, &QPushButton::clicked, this, &FlowEditorDialog::deleteSelected);
    connect(upButton, &QPushButton::clicked, this, [this]() { moveSelected(-1); });
    connect(downButton, &QPushButton::clicked, this, [this]() { moveSelected(1); });

    auto *buttons = new QVBoxLayout();
    for (QPushButton *button :
         {addActionButton, addIfButton, addRepeatButton, deleteButton, upButton, downButton}) {
        buttons->addWidget(button);
    }
    buttons->addStretch(1);

    auto *scroll = new QScrollArea(this);
    scroll->setWidgetResizable(true);
    auto *formPanel = new QWidget(scroll);
    m_formLayout = new QVBoxLayout(formPanel);
    scroll->setWidget(formPanel);

    auto *left = new QVBoxLayout();
    left->addWidget(tree, 1);
    left->addLayout(buttons);
    auto *body = new QHBoxLayout();
    body->addLayout(left, 1);
    body->addWidget(scroll, 1);

    auto *dialogButtons = new QDialogButtonBox(
        QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    dialogButtons->button(QDialogButtonBox::Ok)->setText(QStringLiteral("保存到计划"));
    dialogButtons->button(QDialogButtonBox::Cancel)->setText(QStringLiteral("取消"));
    connect(dialogButtons, &QDialogButtonBox::accepted, this, &FlowEditorDialog::accept);
    connect(dialogButtons, &QDialogButtonBox::rejected, this, &FlowEditorDialog::reject);

    auto *layout = new QVBoxLayout(this);
    layout->addLayout(top);
    layout->addLayout(body, 1);
    layout->addWidget(dialogButtons);

    const QJsonArray steps = raw.value(QStringLiteral("steps")).toArray();
    std::function<NodePtr(const QJsonObject &)> buildNode =
        [&](const QJsonObject &fields) -> NodePtr {
        auto node = std::make_unique<Node>();
        node->fields = fields;
        const QString kind = kindOf(*node);
        auto fill = [&](const QString &key, std::vector<NodePtr> *target) {
            const QJsonValue children = fields.value(key);
            if (children.isUndefined() || children.isNull()) {
                return;
            }
            if (!children.isArray()) {
                throw std::runtime_error(
                    QStringLiteral("当前计划不是可编辑的 JSON：%1 必须是数组")
                        .arg(key)
                        .toStdString());
            }
            for (const QJsonValue &childValue : children.toArray()) {
                if (!childValue.isObject()) {
                    throw std::runtime_error(
                        QStringLiteral("当前计划不是可编辑的 JSON：步骤必须是对象")
                            .toStdString());
                }
                target->push_back(buildNode(childValue.toObject()));
            }
        };
        if (kind == QStringLiteral("if")) {
            fill(QStringLiteral("then"), &node->thenSteps);
            fill(QStringLiteral("else"), &node->elseSteps);
        } else if (kind == QStringLiteral("repeat")) {
            fill(QStringLiteral("steps"), &node->bodySteps);
        }
        return node;
    };
    for (const QJsonValue &value : steps) {
        if (!value.isObject()) {
            throw std::runtime_error(QStringLiteral("当前计划不是可编辑的 JSON：步骤必须是对象")
                                         .toStdString());
        }
        m_rootSteps.push_back(buildNode(value.toObject()));
    }

    rebuild(m_rootSteps.empty() ? nullptr : m_rootSteps.front().get());
}

QWidget *FlowEditorDialog::field(const QString &key) const
{
    return m_fields.value(key, nullptr);
}

void FlowEditorDialog::setWarningHandler(std::function<void(const QString &)> handler)
{
    m_warning = std::move(handler);
}

QString FlowEditorDialog::kindOf(const Node &node)
{
    const QString kind = node.fields.value(QStringLiteral("type")).toString();
    return kind.isEmpty() ? QStringLiteral("action") : kind;
}

QString FlowEditorDialog::labelOf(const Node &node)
{
    const QString kind = kindOf(node);
    const QString name = node.fields.value(QStringLiteral("name")).toString();
    QString prefix = kind;
    if (kind == QStringLiteral("action")) {
        prefix = QStringLiteral("动作");
    } else if (kind == QStringLiteral("if")) {
        prefix = QStringLiteral("如果");
    } else if (kind == QStringLiteral("repeat")) {
        prefix = QStringLiteral("循环");
    }
    return name.isEmpty() ? prefix : QStringLiteral("%1 · %2").arg(prefix, name);
}

QString FlowEditorDialog::escapeText(const QString &value)
{
    QString text = value;
    text.replace(QStringLiteral("\\"), QStringLiteral("\\\\"));
    text.replace(QStringLiteral("\r"), QStringLiteral("\\r"));
    text.replace(QStringLiteral("\n"), QStringLiteral("\\n"));
    text.replace(QStringLiteral("\t"), QStringLiteral("\\t"));
    return text;
}

QString FlowEditorDialog::unescapeText(const QString &value)
{
    QString result;
    int index = 0;
    while (index < value.size()) {
        const QChar ch = value.at(index);
        if (ch == QLatin1Char('\\') && index + 1 < value.size()) {
            const QChar following = value.at(index + 1);
            if (following == QLatin1Char('r')) {
                result.append(QLatin1Char('\r'));
                index += 2;
                continue;
            }
            if (following == QLatin1Char('n')) {
                result.append(QLatin1Char('\n'));
                index += 2;
                continue;
            }
            if (following == QLatin1Char('t')) {
                result.append(QLatin1Char('\t'));
                index += 2;
                continue;
            }
            if (following == QLatin1Char('\\')) {
                result.append(QLatin1Char('\\'));
                index += 2;
                continue;
            }
            if (following == QLatin1Char('"')) {
                result.append(QLatin1Char('"'));
                index += 2;
                continue;
            }
        }
        result.append(ch);
        ++index;
    }
    return result;
}

QJsonObject FlowEditorDialog::newNode(const QString &kind)
{
    if (kind == QStringLiteral("if")) {
        return QJsonObject{
            {QStringLiteral("type"), QStringLiteral("if")},
            {QStringLiteral("name"), QStringLiteral("新条件")},
            {QStringLiteral("condition"),
             QJsonObject{{QStringLiteral("var"), QStringLiteral("x")},
                         {QStringLiteral("op"), QStringLiteral("==")},
                         {QStringLiteral("value"), 1}}},
            {QStringLiteral("then"), QJsonArray()},
            {QStringLiteral("else"), QJsonArray()},
        };
    }
    if (kind == QStringLiteral("repeat")) {
        return QJsonObject{
            {QStringLiteral("type"), QStringLiteral("repeat")},
            {QStringLiteral("name"), QStringLiteral("新循环")},
            {QStringLiteral("times"), 1},
            {QStringLiteral("steps"), QJsonArray()},
        };
    }
    return QJsonObject{
        {QStringLiteral("type"), QStringLiteral("action")},
        {QStringLiteral("name"), QStringLiteral("新步骤")},
        {QStringLiteral("send"), QStringLiteral("AT\r\n")},
        {QStringLiteral("timeout_ms"), 1000},
    };
}

void FlowEditorDialog::rebuild(Node *select)
{
    m_rebuilding = true;
    m_currentNode = nullptr;
    m_currentItem = nullptr;
    tree->clear();
    m_itemsByNode.clear();
    for (NodePtr &node : m_rootSteps) {
        addItem(nullptr, node.get());
    }
    tree->expandAll();
    m_rebuilding = false;
    QTreeWidgetItem *target = select != nullptr
        ? m_itemsByNode.value(reinterpret_cast<qulonglong>(select), nullptr)
        : nullptr;
    if (target != nullptr) {
        tree->setCurrentItem(target);
    } else if (tree->topLevelItemCount() > 0) {
        tree->setCurrentItem(tree->topLevelItem(0));
    } else {
        tree->clearSelection();
        m_currentNode = nullptr;
        m_currentItem = nullptr;
        clearForm();
        showHint(QStringLiteral("选择一个步骤，或用左侧按钮新建/选择容器。"));
    }
}

QTreeWidgetItem *FlowEditorDialog::addItem(QTreeWidgetItem *parent, Node *node)
{
    auto *item = new QTreeWidgetItem({labelOf(*node)});
    item->setData(0, NODE_ROLE, QVariant::fromValue<qulonglong>(
                                    reinterpret_cast<qulonglong>(node)));
    if (parent == nullptr) {
        tree->addTopLevelItem(item);
    } else {
        parent->addChild(item);
    }
    m_itemsByNode.insert(reinterpret_cast<qulonglong>(node), item);
    const QString kind = kindOf(*node);
    if (kind == QStringLiteral("if") || kind == QStringLiteral("repeat")) {
        const QStringList keys = kind == QStringLiteral("if")
            ? QStringList{QStringLiteral("then"), QStringLiteral("else")}
            : QStringList{QStringLiteral("steps")};
        for (const QString &key : keys) {
            auto *container = new QTreeWidgetItem({kContainerTitles.value(key)});
            container->setData(0, CONTAINER_ROLE, key);
            item->addChild(container);
            std::vector<NodePtr> *children = kind == QStringLiteral("if")
                ? (key == QStringLiteral("then") ? &node->thenSteps : &node->elseSteps)
                : &node->bodySteps;
            for (NodePtr &child : *children) {
                addItem(container, child.get());
            }
        }
    }
    return item;
}

FlowEditorDialog::Node *FlowEditorDialog::nodeOf(QTreeWidgetItem *item) const
{
    if (item == nullptr) {
        return nullptr;
    }
    const QVariant data = item->data(0, NODE_ROLE);
    if (!data.isValid()) {
        return nullptr;
    }
    return reinterpret_cast<Node *>(data.toULongLong());
}

std::vector<FlowEditorDialog::NodePtr> *FlowEditorDialog::containerList(
    Node *owner, const QString &title) const
{
    if (owner == nullptr) {
        return nullptr;
    }
    const QString kind = kindOf(*owner);
    if (kind == QStringLiteral("if")) {
        if (title == QStringLiteral("then")) {
            return const_cast<std::vector<NodePtr> *>(&owner->thenSteps);
        }
        if (title == QStringLiteral("else")) {
            return const_cast<std::vector<NodePtr> *>(&owner->elseSteps);
        }
    }
    if (kind == QStringLiteral("repeat") && title == QStringLiteral("steps")) {
        return const_cast<std::vector<NodePtr> *>(&owner->bodySteps);
    }
    return nullptr;
}

std::vector<FlowEditorDialog::NodePtr> *FlowEditorDialog::listForItem(
    QTreeWidgetItem *item, int *index) const
{
    if (index != nullptr) {
        *index = -1;
    }
    if (item == nullptr) {
        return const_cast<std::vector<NodePtr> *>(&m_rootSteps);
    }
    Node *node = nodeOf(item);
    QTreeWidgetItem *parent = item->parent();
    std::vector<NodePtr> *list = nullptr;
    if (parent == nullptr) {
        list = const_cast<std::vector<NodePtr> *>(&m_rootSteps);
    } else {
        const QString title = parent->data(0, CONTAINER_ROLE).toString();
        Node *owner = nodeOf(parent->parent());
        list = containerList(owner, title);
    }
    if (list == nullptr) {
        return const_cast<std::vector<NodePtr> *>(&m_rootSteps);
    }
    if (index != nullptr && node != nullptr) {
        for (size_t i = 0; i < list->size(); ++i) {
            if (list->at(i).get() == node) {
                *index = static_cast<int>(i);
                break;
            }
        }
    }
    return list;
}

void FlowEditorDialog::onSelectionChanged(QTreeWidgetItem *current,
                                          QTreeWidgetItem *previous)
{
    Q_UNUSED(previous);
    if (m_rebuilding) {
        return;
    }
    applyCurrent();
    m_currentItem = current;
    m_currentNode = nodeOf(current);
    clearForm();
    if (m_currentNode == nullptr) {
        showHint(QStringLiteral("选择一个步骤，或用左侧按钮新建/选择容器。"));
        return;
    }
    buildForm(m_currentNode);
}

void FlowEditorDialog::clearForm()
{
    m_fields.clear();
    m_formHost = nullptr;
    while (QLayoutItem *item = m_formLayout->takeAt(0)) {
        if (QWidget *widget = item->widget()) {
            delete widget;
        }
        delete item;
    }
}

void FlowEditorDialog::showHint(const QString &text)
{
    auto *label = new QLabel(text, this);
    label->setWordWrap(true);
    m_formLayout->addWidget(label);
    m_formLayout->addStretch(1);
}

void FlowEditorDialog::addLine(QFormLayout *form, const QString &key, const QString &label,
                               const QString &value)
{
    auto *edit = new QLineEdit(value);
    form->addRow(label, edit);
    m_fields.insert(key, edit);
}

void FlowEditorDialog::addSpin(QFormLayout *form, const QString &key, const QString &label,
                               int value, int low, int high)
{
    auto *spin = new QSpinBox();
    spin->setRange(low, high);
    spin->setValue(std::max(low, std::min(high, value)));
    form->addRow(label, spin);
    m_fields.insert(key, spin);
}

void FlowEditorDialog::addCondition(QFormLayout *form, const QJsonObject &condition,
                                    const QString &key)
{
    addLine(form, key + QStringLiteral(".var"), QStringLiteral("变量"),
            condition.value(QStringLiteral("var")).toString());
    auto *op = new QComboBox();
    op->addItems(kConditionOps);
    const QString current = condition.value(QStringLiteral("op")).toString(QStringLiteral("=="));
    op->setCurrentText(kConditionOps.contains(current) ? current : QStringLiteral("=="));
    form->addRow(QStringLiteral("比较"), op);
    m_fields.insert(key + QStringLiteral(".op"), op);
    addLine(form, key + QStringLiteral(".value"), QStringLiteral("值"),
            jsonText(condition.value(QStringLiteral("value"))));
}

void FlowEditorDialog::buildForm(Node *node)
{
    const QString kind = kindOf(*node);
    m_formHost = new QWidget(this);
    auto *form = new QFormLayout(m_formHost);
    addLine(form, QStringLiteral("name"), QStringLiteral("名称"),
            node->fields.value(QStringLiteral("name")).toString());
    if (kind == QStringLiteral("action")) {
        auto *send = new QLineEdit(escapeText(
            node->fields.value(QStringLiteral("send")).toString()));
        send->setPlaceholderText(QStringLiteral("文本；\\r\\n 等转义会原样保留"));
        form->addRow(QStringLiteral("send（文本）"), send);
        m_fields.insert(QStringLiteral("send"), send);
        addLine(form, QStringLiteral("send_hex"), QStringLiteral("send_hex"),
                node->fields.value(QStringLiteral("send_hex")).toString());
        addLine(form, QStringLiteral("expect"), QStringLiteral("expect（正则）"),
                node->fields.value(QStringLiteral("expect")).toString());
        addLine(form, QStringLiteral("expect_hex"), QStringLiteral("expect_hex"),
                node->fields.value(QStringLiteral("expect_hex")).toString());
        addSpin(form, QStringLiteral("timeout_ms"), QStringLiteral("超时 ms"),
                node->fields.value(QStringLiteral("timeout_ms")).toInt(1000), 1, 600000);
        addSpin(form, QStringLiteral("delay_ms"), QStringLiteral("发送前等待 ms"),
                node->fields.value(QStringLiteral("delay_ms")).toInt(0), 0, 600000);
        addSpin(form, QStringLiteral("retries"), QStringLiteral("重试"),
                node->fields.value(QStringLiteral("retries")).toInt(0), 0, 10);
        auto *check = new QCheckBox(QStringLiteral("失败也继续"));
        check->setChecked(node->fields.value(QStringLiteral("continue_on_fail")).toBool(false));
        form->addRow(check);
        m_fields.insert(QStringLiteral("continue_on_fail"), check);
        addLine(form, QStringLiteral("save"), QStringLiteral("save（变量名）"),
                node->fields.value(QStringLiteral("save")).toString());
        addLine(form, QStringLiteral("save_regex"), QStringLiteral("save_regex（1 个捕获组）"),
                node->fields.value(QStringLiteral("save_regex")).toString());
        addLine(form, QStringLiteral("save_hex"), QStringLiteral("save_hex（偏移:长度）"),
                node->fields.value(QStringLiteral("save_hex")).toString());
        auto *combo = new QComboBox();
        combo->addItem(QStringLiteral("（不转数字）"), QString());
        for (const QString &format : kSaveIntFormats) {
            combo->addItem(format, format);
        }
        const int index = combo->findData(
            node->fields.value(QStringLiteral("save_int")).toString());
        combo->setCurrentIndex(std::max(0, index));
        form->addRow(QStringLiteral("save_int"), combo);
        m_fields.insert(QStringLiteral("save_int"), combo);
        addLine(form, QStringLiteral("min"), QStringLiteral("min"),
                jsonText(node->fields.value(QStringLiteral("min"))));
        addLine(form, QStringLiteral("max"), QStringLiteral("max"),
                jsonText(node->fields.value(QStringLiteral("max"))));
        addLine(form, QStringLiteral("equals"), QStringLiteral("equals"),
                jsonText(node->fields.value(QStringLiteral("equals"))));
    } else if (kind == QStringLiteral("if")) {
        addCondition(form, node->fields.value(QStringLiteral("condition")).toObject(),
                     QStringLiteral("condition"));
    } else {
        addSpin(form, QStringLiteral("times"), QStringLiteral("times（固定次数）"),
                node->fields.value(QStringLiteral("times")).toInt(1), 1, 10000);
        addSpin(form, QStringLiteral("max_iterations"), QStringLiteral("while 最大轮数"),
                node->fields.value(QStringLiteral("max_iterations")).toInt(1000), 1, 10000);
        addSpin(form, QStringLiteral("interval_ms"), QStringLiteral("轮间隔 ms"),
                node->fields.value(QStringLiteral("interval_ms")).toInt(0), 0, 600000);
        addCondition(form, node->fields.value(QStringLiteral("while")).toObject(),
                     QStringLiteral("while"));
    }
    auto *apply = new QPushButton(QStringLiteral("应用修改"), m_formHost);
    connect(apply, &QPushButton::clicked, this, &FlowEditorDialog::applyCurrent);
    form->addRow(apply);
    m_formLayout->addWidget(m_formHost);
    m_formLayout->addStretch(1);
}

QString FlowEditorDialog::text(const QString &key) const
{
    if (auto *edit = qobject_cast<QLineEdit *>(m_fields.value(key, nullptr))) {
        return edit->text();
    }
    return {};
}

void FlowEditorDialog::setOptional(Node *node, const QString &key, const QString &value)
{
    if (value.trimmed().isEmpty()) {
        node->fields.remove(key);
    } else {
        node->fields.insert(key, value);
    }
}

QJsonObject FlowEditorDialog::conditionObject(const QString &key) const
{
    QJsonObject condition;
    const QString var = text(key + QStringLiteral(".var")).trimmed();
    auto *combo = qobject_cast<QComboBox *>(m_fields.value(key + QStringLiteral(".op"), nullptr));
    const QString op = combo != nullptr ? combo->currentText() : QStringLiteral("==");
    const QString raw = text(key + QStringLiteral(".value")).trimmed();
    condition.insert(QStringLiteral("var"), var);
    condition.insert(QStringLiteral("op"), op);
    if (op != QStringLiteral("exists") && op != QStringLiteral("not_exists")) {
        condition.insert(QStringLiteral("value"), parseNumberField(raw));
    }
    return condition;
}

QJsonValue FlowEditorDialog::parseNumberField(const QString &text)
{
    const QString trimmed = text.trimmed();
    if (trimmed.compare(QStringLiteral("true"), Qt::CaseInsensitive) == 0) {
        return QJsonValue(true);
    }
    if (trimmed.compare(QStringLiteral("false"), Qt::CaseInsensitive) == 0) {
        return QJsonValue(false);
    }
    bool ok = false;
    const qint64 integer = trimmed.toLongLong(&ok);
    if (ok) {
        return QJsonValue(static_cast<double>(integer));
    }
    const double number = trimmed.toDouble(&ok);
    if (ok) {
        return QJsonValue(number);
    }
    return QJsonValue(trimmed);
}

void FlowEditorDialog::applyCurrent()
{
    Node *node = m_currentNode;
    if (node == nullptr || m_fields.isEmpty()) {
        return;
    }
    const QString kind = kindOf(*node);
    node->fields.insert(QStringLiteral("name"), text(QStringLiteral("name")));
    if (kind == QStringLiteral("action")) {
        for (const QString &key : {QStringLiteral("send_hex"), QStringLiteral("expect"),
                                   QStringLiteral("expect_hex"), QStringLiteral("save"),
                                   QStringLiteral("save_regex"), QStringLiteral("save_hex")}) {
            setOptional(node, key, text(key));
        }
        setOptional(node, QStringLiteral("send"),
                    unescapeText(text(QStringLiteral("send"))));
        for (const QString &key :
             {QStringLiteral("timeout_ms"), QStringLiteral("delay_ms"),
              QStringLiteral("retries")}) {
            if (auto *spin = qobject_cast<QSpinBox *>(m_fields.value(key, nullptr))) {
                node->fields.insert(key, spin->value());
            }
        }
        if (auto *check =
                qobject_cast<QCheckBox *>(m_fields.value(QStringLiteral("continue_on_fail"),
                                                         nullptr))) {
            if (check->isChecked()) {
                node->fields.insert(QStringLiteral("continue_on_fail"), true);
            } else {
                node->fields.remove(QStringLiteral("continue_on_fail"));
            }
        }
        if (auto *combo =
                qobject_cast<QComboBox *>(m_fields.value(QStringLiteral("save_int"), nullptr))) {
            const QString format = combo->currentData().toString();
            if (format.isEmpty()) {
                node->fields.remove(QStringLiteral("save_int"));
            } else {
                node->fields.insert(QStringLiteral("save_int"), format);
            }
        }
        for (const QString &key :
             {QStringLiteral("min"), QStringLiteral("max"), QStringLiteral("equals")}) {
            const QString value = text(key).trimmed();
            if (value.isEmpty()) {
                node->fields.remove(key);
            } else {
                node->fields.insert(key, parseNumberField(value));
            }
        }
    } else if (kind == QStringLiteral("if")) {
        node->fields.insert(QStringLiteral("condition"),
                            conditionObject(QStringLiteral("condition")));
    } else {
        if (auto *spin = qobject_cast<QSpinBox *>(m_fields.value(QStringLiteral("times"), nullptr))) {
            node->fields.insert(QStringLiteral("times"), spin->value());
        }
        if (auto *spin = qobject_cast<QSpinBox *>(
                m_fields.value(QStringLiteral("max_iterations"), nullptr))) {
            node->fields.insert(QStringLiteral("max_iterations"), spin->value());
        }
        if (auto *spin = qobject_cast<QSpinBox *>(
                m_fields.value(QStringLiteral("interval_ms"), nullptr))) {
            node->fields.insert(QStringLiteral("interval_ms"), spin->value());
        }
        const QJsonObject condition = conditionObject(QStringLiteral("while"));
        if (!condition.value(QStringLiteral("var")).toString().isEmpty()) {
            node->fields.insert(QStringLiteral("while"), condition);
            node->fields.remove(QStringLiteral("times"));
        } else {
            node->fields.remove(QStringLiteral("while"));
        }
    }
    if (m_currentItem != nullptr) {
        m_currentItem->setText(0, labelOf(*node));
    }
}

void FlowEditorDialog::addNode(const QJsonObject &fields)
{
    applyCurrent();
    auto node = std::make_unique<Node>();
    node->fields = fields;
    Node *created = node.get();
    std::vector<NodePtr> *target = nullptr;
    int index = -1;
    QTreeWidgetItem *current = tree->currentItem();
    if (current == nullptr) {
        target = &m_rootSteps;
    } else if (current->data(0, CONTAINER_ROLE).isValid()) {
        Node *owner = nodeOf(current->parent());
        target = containerList(owner, current->data(0, CONTAINER_ROLE).toString());
    } else {
        target = listForItem(current, &index);
        if (index >= 0) {
            ++index;
        }
    }
    if (target == nullptr) {
        target = &m_rootSteps;
        index = -1;
    }
    if (index >= 0 && index <= static_cast<int>(target->size())) {
        target->insert(target->begin() + index, std::move(node));
    } else {
        target->push_back(std::move(node));
    }
    rebuild(created);
}

void FlowEditorDialog::deleteSelected()
{
    QTreeWidgetItem *item = tree->currentItem();
    if (item == nullptr || !item->data(0, NODE_ROLE).isValid()) {
        return;
    }
    int index = -1;
    std::vector<NodePtr> *siblings = listForItem(item, &index);
    if (siblings != nullptr && index >= 0) {
        siblings->erase(siblings->begin() + index);
    }
    m_currentNode = nullptr;
    m_currentItem = nullptr;
    rebuild(nullptr);
}

void FlowEditorDialog::moveSelected(int delta)
{
    QTreeWidgetItem *item = tree->currentItem();
    if (item == nullptr || !item->data(0, NODE_ROLE).isValid()) {
        return;
    }
    int index = -1;
    std::vector<NodePtr> *siblings = listForItem(item, &index);
    if (siblings == nullptr || index < 0) {
        return;
    }
    const int target = index + delta;
    if (target < 0 || target >= static_cast<int>(siblings->size())) {
        return;
    }
    std::swap(siblings->at(index), siblings->at(target));
    Node *node = siblings->at(target).get();
    rebuild(node);
}

QJsonObject FlowEditorDialog::serialize(const Node &node) const
{
    QJsonObject fields = node.fields;
    const QString kind = kindOf(node);
    if (kind == QStringLiteral("if")) {
        QJsonArray thenArray;
        for (const NodePtr &child : node.thenSteps) {
            thenArray.append(serialize(*child));
        }
        QJsonArray elseArray;
        for (const NodePtr &child : node.elseSteps) {
            elseArray.append(serialize(*child));
        }
        fields.insert(QStringLiteral("then"), thenArray);
        fields.insert(QStringLiteral("else"), elseArray);
    } else if (kind == QStringLiteral("repeat")) {
        QJsonArray array;
        for (const NodePtr &child : node.bodySteps) {
            array.append(serialize(*child));
        }
        fields.insert(QStringLiteral("steps"), array);
    }
    return fields;
}

QString FlowEditorDialog::serializePlan() const
{
    QJsonObject root;
    root.insert(QStringLiteral("name"),
                nameEdit->text().trimmed().isEmpty() ? QStringLiteral("未命名产测")
                                                     : nameEdit->text().trimmed());
    root.insert(QStringLiteral("encoding"),
                encodingEdit->text().trimmed().isEmpty() ? QStringLiteral("utf-8")
                                                         : encodingEdit->text().trimmed());
    QJsonArray steps;
    for (const NodePtr &node : m_rootSteps) {
        steps.append(serialize(*node));
    }
    root.insert(QStringLiteral("steps"), steps);
    return QString::fromUtf8(QJsonDocument(root).toJson(QJsonDocument::Indented));
}

void FlowEditorDialog::accept()
{
    applyCurrent();
    const QString text = serializePlan();
    try {
        parsePlan(text);
    } catch (const std::exception &error) {
        if (m_warning) {
            m_warning(QString::fromUtf8(error.what()));
        }
        return;
    }
    m_planText = text;
    QDialog::accept();
}

} // namespace egt::autotest
