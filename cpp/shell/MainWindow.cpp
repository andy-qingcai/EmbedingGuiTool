#include "shell/MainWindow.h"

#include "core/LogBus.h"

#include <QAction>
#include <QDateTime>
#include <QFontDatabase>
#include <QLabel>
#include <QPlainTextEdit>
#include <QSplitter>
#include <QStatusBar>
#include <QTabWidget>
#include <QToolBar>
#include <QVBoxLayout>

MainWindow::MainWindow(const QString &workspace, egt::ToolRegistry &tools, QWidget *parent)
    : QMainWindow(parent), m_workspace(workspace), m_tools(tools)
{
    setWindowTitle(QStringLiteral("EGT-CPP · 嵌入式工具箱（C++/Qt6）"));
    resize(1400, 900);

    m_tabs = new QTabWidget(this);
    m_tabs->setDocumentMode(true);

    m_log = new QPlainTextEdit(this);
    m_log->setReadOnly(true);
    m_log->setMaximumBlockCount(5000);
    m_log->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    m_log->setPlaceholderText(QStringLiteral("日志 / 状态"));

    auto *split = new QSplitter(Qt::Vertical, this);
    split->addWidget(m_tabs);
    split->addWidget(m_log);
    split->setStretchFactor(0, 1);
    split->setStretchFactor(1, 0);
    setCentralWidget(split);

    m_activity = new QToolBar(QStringLiteral("工具"), this);
    m_activity->setOrientation(Qt::Vertical);
    m_activity->setMovable(false);
    addToolBar(Qt::LeftToolBarArea, m_activity);

    m_status = new QLabel(QStringLiteral("工作区：%1").arg(workspace), this);
    statusBar()->addWidget(m_status, 1);
    connect(LogBus::instance(), &LogBus::message, this, &MainWindow::showLogMessage);

    for (int index = 0; index < m_tools.size(); ++index) {
        egt::IToolModule *module = m_tools.at(index);
        const QString label = module->glyph().isEmpty() ? module->title() : module->glyph();
        QAction *action = m_activity->addAction(label);
        action->setToolTip(module->title());
        action->setCheckable(true);
        m_activityByModule.insert(module->id(), action);
        connect(action, &QAction::triggered, this, [this, module, action]() {
            activateModule(module);
            const QString first = m_moduleFirstPane.value(module->id());
            if (!first.isEmpty()) {
                focusPane(first);
            }
            for (QAction *other : m_activity->actions()) {
                other->setChecked(other == action);
            }
        });
    }

    // Activate every built-in module now. Activation only builds widgets and
    // starts idle services; no tool may open a hardware port here.
    for (int index = 0; index < m_tools.size(); ++index) {
        activateModule(m_tools.at(index));
    }
    if (!m_tools.isEmpty() && m_tools.at(0) != nullptr) {
        checkActivity(m_tools.at(0));
        focusPane(m_moduleFirstPane.value(m_tools.at(0)->id()));
    }

    logMessage(QtInfoMsg, QStringLiteral("EGT-CPP 启动（Qt %1）").arg(qVersion()));
}

MainWindow::~MainWindow()
{
    shutdown();
}

void MainWindow::activateModule(egt::IToolModule *module)
{
    if (module == nullptr || m_activated.contains(module)) {
        return;
    }
    m_activated.append(module);
    module->activate(*this);
}

void MainWindow::addPane(const egt::PaneSpec &pane)
{
    if (pane.id.isEmpty() || pane.create == nullptr || m_paneIndex.contains(pane.id)) {
        return;
    }
    QWidget *widget = pane.create(m_tabs);
    if (widget == nullptr) {
        reportError(QStringLiteral("工具页 %1 创建失败").arg(pane.id));
        return;
    }
    const int index = m_tabs->addTab(widget, pane.title);
    m_paneIndex.insert(pane.id, index);
    const QString moduleId = pane.id.section(QLatin1Char('.'), 0, 0);
    if (!m_moduleFirstPane.contains(moduleId)) {
        m_moduleFirstPane.insert(moduleId, pane.id);
    }
    if (m_tabs->count() == 1) {
        m_tabs->setCurrentIndex(0);
    }
}

void MainWindow::removePane(const QString &id)
{
    const auto it = m_paneIndex.find(id);
    if (it == m_paneIndex.end()) {
        return;
    }
    QWidget *widget = m_tabs->widget(it.value());
    m_tabs->removeTab(it.value());
    m_paneIndex.erase(it);
    for (auto &entry : m_paneIndex) {
        if (entry > it.value()) {
            --entry;
        }
    }
    if (widget != nullptr) {
        widget->deleteLater();
    }
}

void MainWindow::setPaneTitle(const QString &id, const QString &title)
{
    const auto it = m_paneIndex.find(id);
    if (it != m_paneIndex.end()) {
        m_tabs->setTabText(it.value(), title);
    }
}

void MainWindow::focusPane(const QString &paneId)
{
    const auto it = m_paneIndex.find(paneId);
    if (it == m_paneIndex.end()) {
        return;
    }
    m_tabs->setCurrentIndex(it.value());
    const QString moduleId = paneId.section(QLatin1Char('.'), 0, 0);
    if (QAction *action = m_activityByModule.value(moduleId, nullptr)) {
        for (QAction *other : m_activity->actions()) {
            other->setChecked(other == action);
        }
    }
}

void MainWindow::checkActivity(egt::IToolModule *module)
{
    if (module == nullptr) {
        return;
    }
    if (QAction *action = m_activityByModule.value(module->id(), nullptr)) {
        for (QAction *other : m_activity->actions()) {
            other->setChecked(other == action);
        }
    }
}

void MainWindow::startDemo()
{
    for (egt::IToolModule *module : m_activated) {
        module->startDemo();
    }
}

void MainWindow::showTool(int index)
{
    egt::IToolModule *module = m_tools.at(index);
    if (module == nullptr) {
        return;
    }
    activateModule(module);
    focusPane(m_moduleFirstPane.value(module->id()));
    checkActivity(module);
}

void MainWindow::shutdown()
{
    if (m_shutdownDone) {
        return;
    }
    m_shutdownDone = true;
    for (int i = m_activated.size() - 1; i >= 0; --i) {
        m_activated.at(i)->deactivate();
    }
    m_services.clear();
}

void MainWindow::reportError(const QString &message)
{
    logMessage(QtCriticalMsg, message);
    m_status->setText(message);
}

void MainWindow::log(const QString &message)
{
    logMessage(QtInfoMsg, message);
}

QString MainWindow::workspace() const
{
    return m_workspace;
}

egt::ServiceRegistry &MainWindow::services()
{
    return m_services;
}

void MainWindow::showLogMessage(const QString &line)
{
    m_log->appendPlainText(line);
}
