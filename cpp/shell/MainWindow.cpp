#include "shell/MainWindow.h"

#include "core/LogBus.h"
#include "core/Settings.h"

#include <QAction>
#include <QActionGroup>
#include <QApplication>
#include <QCloseEvent>
#include <QDateTime>
#include <QFontDatabase>
#include <QLabel>
#include <QMenu>
#include <QKeySequence>
#include <QMenu>
#include <QMenuBar>
#include <QPlainTextEdit>
#include <QSplitter>
#include <QStatusBar>
#include <QTabWidget>
#include <QStyleFactory>
#include <QToolBar>
#include <QVBoxLayout>

MainWindow::MainWindow(const QString &workspace, egt::ToolRegistry &tools, QWidget *parent)
    : QMainWindow(parent), m_workspace(workspace), m_tools(tools)
{
    setWindowTitle(QStringLiteral("EGT-CPP · 嵌入式工具箱（C++/Qt6）"));
    resize(1400, 900);
    m_systemPalette = QApplication::palette();
    m_settings = openSettings(workspace);
    m_services.add<Settings>(m_settings);

    m_tabs = new QTabWidget(this);
    m_tabs->setDocumentMode(true);

    m_log = new QPlainTextEdit(this);
    m_log->setReadOnly(true);
    m_log->setMaximumBlockCount(5000);
    m_log->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    m_log->setPlaceholderText(QStringLiteral("日志 / 状态"));

    m_editorSplit = new QSplitter(Qt::Horizontal, this);
    m_editorSplit->setChildrenCollapsible(false);
    m_editorSplit->addWidget(m_tabs);

    auto *split = new QSplitter(Qt::Vertical, this);
    split->addWidget(m_editorSplit);
    split->addWidget(m_log);
    split->setStretchFactor(0, 1);
    split->setStretchFactor(1, 0);
    setCentralWidget(split);

    m_activity = new QToolBar(QStringLiteral("工具"), this);
    m_activity->setObjectName(QStringLiteral("activityToolbar"));
    m_activity->setOrientation(Qt::Vertical);
    m_activity->setMovable(false);
    addToolBar(Qt::LeftToolBarArea, m_activity);

    m_status = new QLabel(QStringLiteral("工作区：%1").arg(workspace), this);
    statusBar()->addWidget(m_status, 1);
    buildMenus();
    const QByteArray geometry = m_settings->bytesValue(QStringLiteral("ui/geometry"));
    if (!geometry.isEmpty()) {
        restoreGeometry(geometry);
    }
    const QByteArray state = m_settings->bytesValue(QStringLiteral("ui/windowState"));
    if (!state.isEmpty()) {
        restoreState(state);
    }
    connect(LogBus::instance(), &LogBus::message, this, &MainWindow::showLogMessage);

    const QHash<QString, QString> shortcuts = {
        {QStringLiteral("autotest"), QStringLiteral("Ctrl+0")},
        {QStringLiteral("serial"), QStringLiteral("Ctrl+1")},
        {QStringLiteral("ppk2"), QStringLiteral("Ctrl+2")},
        {QStringLiteral("plot"), QStringLiteral("Ctrl+3")},
        {QStringLiteral("heatmap"), QStringLiteral("Ctrl+4")},
        {QStringLiteral("crc"), QStringLiteral("Ctrl+5")},
        {QStringLiteral("socket"), QStringLiteral("Ctrl+6")},
        {QStringLiteral("firmware"), QStringLiteral("Ctrl+7")},
        {QStringLiteral("rtt"), QStringLiteral("Ctrl+8")},
        {QStringLiteral("hci"), QStringLiteral("Ctrl+9")},
    };
    for (int index = 0; index < m_tools.size(); ++index) {
        egt::IToolModule *module = m_tools.at(index);
        const QString label = module->glyph().isEmpty() ? module->title() : module->glyph();
        QAction *action = m_activity->addAction(label);
        action->setToolTip(module->title());
        action->setCheckable(true);
        if (shortcuts.contains(module->id())) {
            action->setShortcut(QKeySequence(shortcuts.value(module->id())));
            action->setShortcutContext(Qt::WindowShortcut);
        }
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

    applyTheme(m_settings->stringValue(QStringLiteral("ui/theme"), QStringLiteral("system")));
    logMessage(QtInfoMsg, QStringLiteral("EGT-CPP 启动（Qt %1）").arg(qVersion()));
}

MainWindow::~MainWindow()
{
    shutdown();
}

namespace {
QPalette darkPalette()
{
    QPalette palette;
    palette.setColor(QPalette::Window, QColor(0x18, 0x18, 0x18));
    palette.setColor(QPalette::WindowText, QColor(0xE6, 0xE6, 0xE6));
    palette.setColor(QPalette::Base, QColor(0x0D, 0x11, 0x17));
    palette.setColor(QPalette::AlternateBase, QColor(0x21, 0x26, 0x2D));
    palette.setColor(QPalette::ToolTipBase, QColor(0x21, 0x26, 0x2D));
    palette.setColor(QPalette::ToolTipText, QColor(0xE6, 0xE6, 0xE6));
    palette.setColor(QPalette::Text, QColor(0xE6, 0xE6, 0xE6));
    palette.setColor(QPalette::Button, QColor(0x21, 0x26, 0x2D));
    palette.setColor(QPalette::ButtonText, QColor(0xE6, 0xE6, 0xE6));
    palette.setColor(QPalette::BrightText, Qt::red);
    palette.setColor(QPalette::Link, QColor(0x58, 0xA6, 0xFF));
    palette.setColor(QPalette::Highlight, QColor(0x2F, 0x81, 0xF7));
    palette.setColor(QPalette::HighlightedText, Qt::white);
    palette.setColor(QPalette::PlaceholderText, QColor(0x8B, 0x94, 0x9E));
    palette.setColor(QPalette::Disabled, QPalette::Text, QColor(0x6E, 0x76, 0x81));
    palette.setColor(QPalette::Disabled, QPalette::ButtonText, QColor(0x6E, 0x76, 0x81));
    return palette;
}

QPalette lightPalette()
{
    QPalette palette;
    palette.setColor(QPalette::Window, QColor(0xF6, 0xF8, 0xFA));
    palette.setColor(QPalette::WindowText, QColor(0x1F, 0x23, 0x28));
    palette.setColor(QPalette::Base, Qt::white);
    palette.setColor(QPalette::AlternateBase, QColor(0xF0, 0xF3, 0xF6));
    palette.setColor(QPalette::ToolTipBase, QColor(0xFF, 0xFF, 0xDC));
    palette.setColor(QPalette::ToolTipText, QColor(0x1F, 0x23, 0x28));
    palette.setColor(QPalette::Text, QColor(0x1F, 0x23, 0x28));
    palette.setColor(QPalette::Button, QColor(0xF6, 0xF8, 0xFA));
    palette.setColor(QPalette::ButtonText, QColor(0x1F, 0x23, 0x28));
    palette.setColor(QPalette::BrightText, Qt::red);
    palette.setColor(QPalette::Link, QColor(0x09, 0x69, 0xDA));
    palette.setColor(QPalette::Highlight, QColor(0x09, 0x69, 0xDA));
    palette.setColor(QPalette::HighlightedText, Qt::white);
    palette.setColor(QPalette::PlaceholderText, QColor(0x6E, 0x76, 0x81));
    return palette;
}
} // namespace

void MainWindow::buildMenus()
{
    m_viewMenu = menuBar()->addMenu(QStringLiteral("视图"));
    auto *themeMenu = m_viewMenu->addMenu(QStringLiteral("主题"));
    auto *group = new QActionGroup(this);
    group->setExclusive(true);
    const QList<QPair<QString, QString>> themes = {
        {QStringLiteral("system"), QStringLiteral("跟随系统")},
        {QStringLiteral("light"), QStringLiteral("浅色")},
        {QStringLiteral("dark"), QStringLiteral("深色")},
    };
    for (const auto &[id, label] : themes) {
        QAction *action = themeMenu->addAction(label);
        action->setCheckable(true);
        action->setData(id);
        action->setChecked(m_settings->stringValue(QStringLiteral("ui/theme"),
                                                  QStringLiteral("system")) == id);
        group->addAction(action);
        connect(action, &QAction::triggered, this, [this, id]() { applyTheme(id); });
    }
    m_viewMenu->addSeparator();
    QAction *logAction = m_viewMenu->addAction(QStringLiteral("显示日志面板"));
    logAction->setCheckable(true);
    logAction->setChecked(true);
    connect(logAction, &QAction::toggled, this, [this](bool visible) {
        m_log->setVisible(visible);
    });
}

void MainWindow::applyTheme(const QString &theme)
{
    m_theme = theme;
    m_settings->setValue(QStringLiteral("ui/theme"), theme);
    QApplication::setStyle(QStyleFactory::create(QStringLiteral("Fusion")));
    if (theme == QStringLiteral("dark")) {
        QApplication::setPalette(darkPalette());
    } else if (theme == QStringLiteral("light")) {
        QApplication::setPalette(lightPalette());
    } else {
        QApplication::setPalette(m_systemPalette);
    }
}

void MainWindow::setTheme(const QString &theme)
{
    applyTheme(theme);
}

void MainWindow::saveWindowState()
{
    if (m_settings == nullptr) {
        return;
    }
    m_settings->setValue(QStringLiteral("ui/geometry"), saveGeometry());
    m_settings->setValue(QStringLiteral("ui/windowState"), saveState());
    m_settings->sync();
}

void MainWindow::closeEvent(QCloseEvent *event)
{
    saveWindowState();
    QMainWindow::closeEvent(event);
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
    QTabWidget *column = m_tabs;
    if (pane.placement == egt::PaneSpec::Placement::Split) {
        column = new QTabWidget(m_editorSplit);
        column->setDocumentMode(true);
        m_editorSplit->addWidget(column);
        m_editorSplit->setStretchFactor(m_editorSplit->count() - 1, 1);
    }
    QWidget *widget = pane.create(column);
    if (widget == nullptr) {
        reportError(QStringLiteral("工具页 %1 创建失败").arg(pane.id));
        return;
    }
    const int index = column->addTab(widget, pane.title);
    m_paneIndex.insert(pane.id, index);
    m_paneColumn.insert(pane.id, column);
    if (column == m_tabs) {
        m_tabs->setVisible(true);
    } else if (m_tabs->count() == 0) {
        m_tabs->setVisible(false);
    }
    const QString moduleId = pane.id.section(QLatin1Char('.'), 0, 0);
    if (!m_moduleFirstPane.contains(moduleId)) {
        m_moduleFirstPane.insert(moduleId, pane.id);
    }
    column->setCurrentIndex(index);
}

void MainWindow::removePane(const QString &id)
{
    const auto it = m_paneIndex.find(id);
    if (it == m_paneIndex.end()) {
        return;
    }
    QTabWidget *column = m_paneColumn.take(id);
    if (column == nullptr) {
        m_paneIndex.erase(it);
        return;
    }
    QWidget *widget = column->widget(it.value());
    column->removeTab(it.value());
    const int removedIndex = it.value();
    m_paneIndex.erase(it);
    for (auto entry = m_paneIndex.begin(); entry != m_paneIndex.end(); ++entry) {
        if (m_paneColumn.value(entry.key()) == column && entry.value() > removedIndex) {
            --entry.value();
        }
    }
    if (widget != nullptr) {
        widget->deleteLater();
    }
    if (column != m_tabs && column->count() == 0) {
        column->setParent(nullptr);
        column->deleteLater();
    } else if (column == m_tabs && m_tabs->count() == 0 && m_editorSplit->count() > 1) {
        m_tabs->setVisible(false);
    }
}

void MainWindow::setPaneTitle(const QString &id, const QString &title)
{
    const auto it = m_paneIndex.find(id);
    if (it != m_paneIndex.end()) {
        if (QTabWidget *column = m_paneColumn.value(id, nullptr)) {
            column->setTabText(it.value(), title);
        }
    }
}

void MainWindow::focusPane(const QString &paneId)
{
    const auto it = m_paneIndex.find(paneId);
    if (it == m_paneIndex.end()) {
        return;
    }
    if (QTabWidget *column = m_paneColumn.value(paneId, nullptr)) {
        column->setCurrentIndex(it.value());
    }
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
    saveWindowState();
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
