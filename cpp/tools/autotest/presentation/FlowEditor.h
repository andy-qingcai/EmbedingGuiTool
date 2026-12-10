#pragma once

#include <QDialog>
#include <QHash>
#include <QJsonObject>
#include <QJsonValue>
#include <QString>

#include <functional>
#include <memory>
#include <vector>

class QCheckBox;
class QComboBox;
class QFormLayout;
class QLineEdit;
class QPushButton;
class QScrollArea;
class QSpinBox;
class QTreeWidget;
class QTreeWidgetItem;
class QVBoxLayout;
class QWidget;

namespace egt::autotest {

/// A visual editor for the JSON plan: a tree of steps and a property form.
/// The dialog never invents a second execution model: it edits JSON objects
/// and validates the generated text with the real plan parser before accepting.
class FlowEditorDialog final : public QDialog {
    Q_OBJECT
public:
    explicit FlowEditorDialog(const QString &planText, QWidget *parent = nullptr);

    QString planText() const { return m_planText; }
    QWidget *field(const QString &key) const;
    void setWarningHandler(std::function<void(const QString &)> handler);

    void accept() override;

    // Public for GUI tests.
    QLineEdit *nameEdit = nullptr;
    QLineEdit *encodingEdit = nullptr;
    QTreeWidget *tree = nullptr;
    QPushButton *addActionButton = nullptr;
    QPushButton *addIfButton = nullptr;
    QPushButton *addRepeatButton = nullptr;
    QPushButton *deleteButton = nullptr;
    QPushButton *upButton = nullptr;
    QPushButton *downButton = nullptr;

private:
    struct Node {
        QJsonObject fields;
        std::vector<std::unique_ptr<Node>> thenSteps;
        std::vector<std::unique_ptr<Node>> elseSteps;
        std::vector<std::unique_ptr<Node>> bodySteps;
    };
    using NodePtr = std::unique_ptr<Node>;

    void rebuild(Node *select);
    QTreeWidgetItem *addItem(QTreeWidgetItem *parent, Node *node);
    Node *nodeOf(QTreeWidgetItem *item) const;
    std::vector<NodePtr> *containerList(Node *owner, const QString &title) const;
    std::vector<NodePtr> *listForItem(QTreeWidgetItem *item, int *index) const;

    void onSelectionChanged(QTreeWidgetItem *current, QTreeWidgetItem *previous);
    void clearForm();
    void showHint(const QString &text);
    void buildForm(Node *node);
    void addLine(QFormLayout *form, const QString &key, const QString &label,
                 const QString &text);
    void addSpin(QFormLayout *form, const QString &key, const QString &label, int value,
                 int low, int high);
    void addCondition(QFormLayout *form, const QJsonObject &condition, const QString &key);
    QString text(const QString &key) const;
    void setOptional(Node *node, const QString &key, const QString &value);
    QJsonObject conditionObject(const QString &key) const;

    void applyCurrent();
    void addNode(const QJsonObject &fields);
    void deleteSelected();
    void moveSelected(int delta);
    QJsonObject serialize(const Node &node) const;
    QString serializePlan() const;
    static QString kindOf(const Node &node);
    static QString labelOf(const Node &node);
    static QString escapeText(const QString &value);
    static QString unescapeText(const QString &value);
    static QJsonObject newNode(const QString &kind);
    static QJsonValue parseNumberField(const QString &text);

    std::vector<NodePtr> m_rootSteps;
    QHash<QString, QWidget *> m_fields;
    QHash<qulonglong, QTreeWidgetItem *> m_itemsByNode;
    Node *m_currentNode = nullptr;
    QTreeWidgetItem *m_currentItem = nullptr;
    QVBoxLayout *m_formLayout = nullptr;
    QWidget *m_formHost = nullptr;
    bool m_rebuilding = false;
    QString m_planText;
    std::function<void(const QString &)> m_warning;
};

} // namespace egt::autotest
